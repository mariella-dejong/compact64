// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1's USB host (#228), see usb_host.h.
//
// Core 1 runs the bus loop and never stops; core 0 watches the port pins
// for as long as PHI2 runs, with interrupts held (cia_bus_watch_ports()).
// So the host stack is not run from its interrupt: the watcher calls the
// sketch's hook every cia_bus_hook_us (1 ms by default), which calls
// usb_host_hook(), and that calls
// the controller's interrupt handler itself when the controller has
// something (usb_hw->ints), then TinyUSB's task while it has work. The
// controller does most of the work in hardware: it sends the frames and
// polls a keyboard's interrupt endpoint, and retries a NAK, by itself, so
// the CPU only sees attach and detach, the enumeration's transfers and
// each report.
//
// The hook's quick path (nothing to do) runs from SCRATCH_Y, with the
// watcher. The rest, and TinyUSB itself, runs from flash.
//
// TinyUSB answers some USB errors with panic() or a failed assert(), which
// never return: the port pins, so the joysticks and the C64's keyboard,
// would stop too. The build (build.sh) links both through
// __wrap_panic() and __wrap___assert_func() below. When one comes from a call
// of TinyUSB that guarded() made, the call ends there, and the host starts
// again from a reset controller, with the keyboard port's power off in
// between. For that, all of TinyUSB runs in calls from this file, on core 0
// and never from the USB interrupt, which stays off in the NVIC: only its
// pending bit is used.
//
// Two faults raise no error there, so every 16th call of the hook looks for
// them (look()): the keyboard port's overcurrent flag, and a keyboard that
// does not answer any more, whose last keys would stay down. No reports is
// no fault: an idle keyboard answers each poll with a NAK, and the controller
// tells nobody. If there is no answer at all, the controller raises
// RX_TIMEOUT, but TinyUSB's driver drops that for a keyboard's interrupt
// endpoint, and a keyboard whose program hangs may go on sending NAKs. So the
// firmware asks: a GET_STATUS request, which every USB device has to answer.

#include "usb_host.h"

#if CIA_USB_HOST

#include "tinyusb.h"  // Adafruit_TinyUSB.h without its header warnings
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "c64cia_pins.h"
#include "cia_bus.h"
#include "launch_hotkey.h"
#include "usb_keys.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/usb.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#if CIA_LINK
#include <c64link.h>
#endif

#define DEMCR (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)

// After the controller had something, the hook asks TinyUSB for work for
// this long: an enumeration goes on with timed steps (150 ms at most
// between them) that raise no interrupt.
#define BUSY_US 1000000u

// After an error the keyboard port has no power for this long. A keyboard
// has to see its supply go, or it keeps its address and does not answer the
// new enumeration. C1520 (150 uF) holds VBUS up until the keyboard and
// U1502's output discharge have emptied it.
#define POWER_OFF_US 500000u

// After an overcurrent the port stays off for longer, twice as long each
// time: 2, 4, 8 ... 64 s, and from then on every 64 s, so that a keyboard
// without the short works again without a reset of the C64. U1502 limits the
// current (1 A at most) and reports it after about 10 ms, and the hook looks
// every 16 ms: a short gets current for well under 0.1 s of each try. Only
// after OC_FORGET_US without a fault is the next one a first one again. That
// is as long as the longest wait, so a fault that comes back later than that
// cannot come more often either.
#define OC_FIRST_US 2000000u
#define OC_MOST_US 64000000u
#define OC_FORGET_US 64000000u

// USB_FLT is read only on the board: on the bench's WeAct board, U1502 does
// not exist and the exerciser drives GPIO47.
#ifndef USB_FLT_WIRED
#if defined(ARDUINO_WEACT_RP2350B)
#define USB_FLT_WIRED 0
#else
#define USB_FLT_WIRED 1
#endif
#endif

// How long after a device's last report or answer it is asked for its status:
// while one of its keys is down; otherwise; and after a timeout on the bus,
// which may be another device's. A report counts as an answer, so typing
// asks for nothing.
#define ASK_HELD_US 1000000u
#define ASK_IDLE_US 10000000u
#define ASK_TIMEOUT_US 500000u
// The second time after a request that failed (TinyUSB has then tried it four
// times), or when TinyUSB's one control transfer is in use.
#define ASK_AGAIN_US 100000u
#define ASK_BUSY_US 1000000u
// The answer may take this long. USB 2.0 (9.2.6.4) allows 0.5 s.
#define ANSWER_US 1000000u
#define FAILS 2u  // requests in a row that failed: the keyboard is silent

typedef struct {
    uint32_t calls;      // hook calls, never cleared: the clock of look()
    uint32_t look_at;    // the call from which look() has something to do
    uint32_t ints;       // ... that found the controller's interrupt set
    uint32_t tasks;      // ... that ran TinyUSB's task
    uint32_t work;       // ... that did either
    uint32_t work_max;   // the longest of those, in clocks
    uint32_t work_sum;   // all of them, in clocks
    uint32_t loads;      // stand-in loads (usb_host_load())
    uint32_t mounts, umounts, reports;
    uint32_t errors;     // panics and failed asserts of the host stack
    uint32_t restarts;   // ... after which it started again
    uint32_t hotkeys;    // presses of the hotkeys (launch_hotkey.h)
    uint8_t last[8];     // the last report
    uint8_t last_len;
} usb_stats_t;

static usb_stats_t __scratch_y("usb_host_data") st;
static volatile bool __scratch_y("usb_host_data") running;
static bool __scratch_y("usb_host_data") busy;  // the stack may have work without an interrupt
static uint32_t __scratch_y("usb_host_data") busy_until;
static uint32_t __scratch_y("usb_host_data") load_clocks, load_every, load_n;
static uint32_t calls_from;  // st.calls at the last usb_host_clear()
static launch_hotkeys_t hotkeys;  // one state for each HID instance
static_assert(CFG_TUH_HID <= LAUNCH_HOTKEY_INSTANCES, "launch_hotkey.h has too few instances");
static_assert(CFG_TUH_HID <= USB_KEYS_INSTANCES, "usb_keys.h has too few instances");

// The quick path looks only at the NVIC's pending bit of the controller's
// interrupt, which is set while PRIMASK holds it off too, and is in the
// core: a read of usb_hw->ints, across to the USB clock, and of the timer
// made the watcher's longest absence 135 clocks instead of 72.
#define USB_IRQ_BIT (1u << (USBCTRL_IRQ % 32))

// ---- Errors of the host stack ------------------------------------------------

enum phase_t : uint8_t {
    PHASE_UP,    // the stack runs
    PHASE_STOP,  // after an error: the next call takes the stack down
    PHASE_OFF,   // the port has no power until off_us after t_off
};
static phase_t phase;
static bool failed;           // the stack could not be taken down or started again
static uint32_t t_off, off_us;
static uint32_t t_on;         // the port's power came on
static uint32_t oc_wait_us;   // how long the last overcurrent kept the port off; 0: none lately
static uint32_t overcurrents, silences, timeouts;  // for usb_host_report()
static char error_text[32];   // the last error's message
static uint32_t stack_locks;  // the spin locks that TinyUSB claimed

static jmp_buf guard_buf;
static volatile bool guard_on;
static uint32_t guard_irqs;

// Calls TinyUSB. False if it ended in a panic or a failed assert: TinyUSB
// then stopped halfway, and may hold its spin locks.
static bool __attribute__((noinline)) guarded(void (*call)(void)) {
    guard_irqs = save_and_disable_interrupts();
    restore_interrupts(guard_irqs);
    if (setjmp(guard_buf)) {
        // From caught(). A critical section leaves its lock taken and
        // interrupts off. Core 1 uses none of these locks.
        for (uint32_t left = stack_locks; left; left &= left - 1u) {
            spin_unlock_unsafe(spin_lock_instance((unsigned)__builtin_ctz(left)));
        }
        restore_interrupts(guard_irqs);
        return false;
    }
    guard_on = true;
    call();
    guard_on = false;
    return true;
}

// Does not return if the error comes from a call by guarded(). One of core 1
// or of an interrupt that came in between is not TinyUSB's.
static void caught(const char *text) {
    if (guard_on && get_core_num() == 0 && !__get_current_exception()) {
        guard_on = false;
        strncpy(error_text, text ? text : "", sizeof(error_text) - 1);
        longjmp(guard_buf, 1);
    }
}

// The linker sends every call of panic() and __assert_func() here
// (--wrap in build.sh; without it the build does not link).
extern "C" {
void __real_panic(const char *format, ...) __attribute__((noreturn));
void __real___assert_func(const char *file, int line, const char *func, const char *expr) __attribute__((noreturn));
void __wrap_panic(const char *format, ...) __attribute__((noreturn));
void __wrap___assert_func(const char *file, int line, const char *func, const char *expr) __attribute__((noreturn));

void __wrap_panic(const char *format, ...) {
    caught(format);
    char text[96];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format ? format : "", args);
    va_end(args);
    __real_panic("%s", text);
}

void __wrap___assert_func(const char *file, int line, const char *func, const char *expr) {
    caught(func ? func : expr);
    __real___assert_func(file, line, func, expr);
}
}

static uint32_t claimed_locks(void) {
    uint32_t locks = 0;
    for (unsigned i = 0; i < NUM_SPIN_LOCKS; i++) {
        if (spin_lock_is_claimed(i)) {
            locks |= 1u << i;
        }
    }
    return locks;
}

static volatile bool init_ok;
static void stack_init(void) {
    const tusb_rhport_init_t rh_init = {.role = TUSB_ROLE_HOST, .speed = TUSB_SPEED_FULL};
    init_ok = tusb_init(0, &rh_init);
}
static void stack_deinit(void) { init_ok = tusb_deinit(0); }

// The stack from a reset controller, then the port's power.
static bool stack_up(void) {
    const uint32_t irqs = save_and_disable_interrupts();
    const uint32_t before = claimed_locks();
    init_ok = false;
    const bool ok = guarded(stack_init) && init_ok;
    irq_set_enabled(USBCTRL_IRQ, false);  // TinyUSB turned it on
    stack_locks = claimed_locks() & ~before;
    restore_interrupts(irqs);
    if (ok) {
        gpio_put(CIA1_GPIO_USB_EN, true);  // keyboard port power on (U1502)
        t_on = time_us_32();
    }
    return ok;
}

// Also resets the controller, and unplugs all devices (tuh_hid_umount_cb()).
static bool stack_down(void) {
    init_ok = false;
    const bool ok = guarded(stack_deinit) && init_ok;
    // TinyUSB gives back the locks of its queues but not the other two that
    // each start claims. There are only eight for everybody.
    for (uint32_t left = stack_locks & claimed_locks(); left; left &= left - 1u) {
        spin_lock_unclaim((unsigned)__builtin_ctz(left));
    }
    stack_locks = 0;
    return ok;
}

// ---- When look() is due ----------------------------------------------------

// The devices by address: a keyboard, or anything else with a HID interface.
#define DEVICES 8u
static_assert(CFG_TUH_DEVICE_MAX + CFG_TUH_HUB < DEVICES, "TinyUSB has more device addresses");
static struct {
    uint8_t present;   // mounted; these are bit masks of addresses
    uint8_t answered;  // ... and answered a request since then
    uint8_t mute;      // ... or let one pass, but never answered any: not asked again
    uint8_t suspect;   // a timeout since the last answer
    uint8_t asking;    // the address that has a request, 0: none
    uint8_t fails[DEVICES];
    uint32_t heard[DEVICES];  // st.calls at the last report, answer or failed request
    uint32_t ask_until;  // the call by which it should have an answer
    uint8_t address[CFG_TUH_HID];  // of each HID instance
    uint16_t held;     // instances with a key down in the last report
} dev;
static_assert(CFG_TUH_HID <= 16, "dev.held is too small");

// Times in calls of the hook, not of the timer: while core 0 is busy
// elsewhere, no call comes, and no keyboard's answer is late.
static uint32_t calls_in(uint32_t us) {
    const uint32_t each = cia_bus_hook_us;
    return each > 1 ? us / each : us;
}
static bool due(uint32_t call) { return (int32_t)(st.calls - call) >= 0; }
// No later than in `us`.
static void look_in(uint32_t us) {
    const uint32_t at = st.calls + calls_in(us);
    if ((int32_t)(st.look_at - at) > 0) {
        st.look_at = at;
    }
}

// Releases all keys and turns the port off, for `us`.
static void port_off(uint32_t us) {
    gpio_put(CIA1_GPIO_USB_EN, false);
    for (unsigned i = 0; i < CFG_TUH_HID; i++) {
        launch_hotkeys_unplug(&hotkeys, i);
        usb_keys_unplug(i);
    }
    memset(&dev, 0, sizeof(dev));
    phase = PHASE_STOP;
    t_off = time_us_32();
    off_us = us;
    busy = true;  // the hook goes on with restart()
}

static void stack_failed(void) {
    st.errors++;
    port_off(POWER_OFF_US);
}

// A step of the way back to PHASE_UP. True if it did something.
static bool restart(uint32_t now) {
    bool ok;
    if (phase == PHASE_STOP) {
        ok = stack_down();
        phase = PHASE_OFF;
    } else if (now - t_off < off_us) {
        const uint32_t left = off_us - (now - t_off);
        if (left > POWER_OFF_US) {  // the hook need not ask every time
            busy = false;
            st.look_at = st.calls + calls_in(left);
        }
        return false;
    } else {
        ok = stack_up();
        phase = PHASE_UP;
        busy_until = now + BUSY_US;
        st.look_at = st.calls + calls_in(ASK_IDLE_US);
        st.restarts += ok;
    }
    if (!ok) {
        // Nothing left to try: no USB keyboard until the controller is
        // reset, but the pins go on.
        gpio_put(CIA1_GPIO_USB_EN, false);
        phase = PHASE_UP;
        failed = true;
        running = false;
        busy = false;
    }
    return true;
}

// ---- Serving the stack ---------------------------------------------------------

static void stack_irq(void) { hcd_int_handler(0, true); }
static void stack_task(void) { tuh_task_ext(0, false); }

// ---- Faults that raise no error ----------------------------------------------

static inline __attribute__((always_inline)) bool overcurrent(void) {
    return USB_FLT_WIRED && !(sio_hw->gpio_hi_in & (1u << (CIA1_GPIO_USB_FLT - 32)));
}

static bool known(uint8_t address) { return address < DEVICES && (dev.present & (1u << address)); }

static void heard(uint8_t address) {
    if (known(address)) {
        dev.heard[address] = st.calls;
        dev.fails[address] = 0;
        dev.suspect &= (uint8_t)~(1u << address);
    }
}

// From TinyUSB's task, at the end of the request. A STALL is an answer too.
// It does not come if the device was unplugged.
static void answer(tuh_xfer_t *xfer) {
    const uint8_t address = xfer->daddr;
    if (dev.asking == address) {
        dev.asking = 0;
    }
    if (!known(address)) {
        return;
    }
    if (xfer->result == XFER_RESULT_SUCCESS || xfer->result == XFER_RESULT_STALLED) {
        dev.answered |= (uint8_t)(1u << address);
        dev.mute &= (uint8_t)~(1u << address);
        heard(address);
    } else {
        dev.fails[address]++;
        dev.heard[address] = st.calls;  // for ASK_AGAIN_US
    }
    st.look_at = st.calls;  // to work out when to ask next
}

static uint8_t ask_address;
static bool ask_ok;
static void ask(void) {
    static uint8_t status[4];
    tusb_control_request_t request = {};
    request.bmRequestType = 0x80;  // from a device, standard
    request.bRequest = TUSB_REQ_GET_STATUS;
    request.wLength = 2;
    tuh_xfer_t xfer = {};
    xfer.daddr = ask_address;
    xfer.setup = &request;  // TinyUSB copies it
    xfer.buffer = status;
    xfer.complete_cb = answer;
    ask_ok = tuh_control_xfer(&xfer);
}
static void ask_end(void) { tuh_edpt_abort_xfer(ask_address, 0); }

// The device did not answer. False if that is no reason to turn the port off:
// it was enumerated and may work, but perhaps it never answers this request.
static bool silent(uint8_t address) {
    if (!(dev.answered & (1u << address))) {
        dev.mute |= (uint8_t)(1u << address);
        return false;
    }
    silences++;
    port_off(POWER_OFF_US);
    return true;
}

// Asks the next device that is due, one at a time, and turns the port off if
// one is silent.
static void look_devices(void) {
    if (dev.asking) {
        if (!due(dev.ask_until)) {
            st.look_at = dev.ask_until;
            return;
        }
        ask_address = dev.asking;
        dev.asking = 0;
        if (silent(ask_address)) {
            return;
        }
        if (!guarded(ask_end)) {  // or TinyUSB could enumerate no other device
            stack_failed();
            return;
        }
    }
    for (uint32_t left = dev.present & ~dev.mute; left; left &= left - 1u) {
        const uint8_t address = (uint8_t)__builtin_ctz(left);
        if (dev.fails[address] >= FAILS) {
            if (silent(address)) {
                return;
            }
            continue;
        }
        uint32_t wait = dev.suspect & (1u << address) ? ASK_TIMEOUT_US : ASK_IDLE_US;
        for (unsigned i = 0; i < CFG_TUH_HID; i++) {
            if ((dev.held & (1u << i)) && dev.address[i] == address && wait > ASK_HELD_US) {
                wait = ASK_HELD_US;
            }
        }
        wait = dev.fails[address] ? ASK_AGAIN_US : wait;
        const uint32_t at = dev.heard[address] + calls_in(wait);
        if (!due(at)) {
            if ((int32_t)(st.look_at - at) > 0) {
                st.look_at = at;
            }
            continue;
        }
        ask_address = address;
        if (!guarded(ask)) {
            stack_failed();
            return;
        }
        if (!ask_ok) {
            look_in(ASK_BUSY_US);  // an enumeration goes on
            return;
        }
        dev.asking = address;
        dev.ask_until = st.calls + calls_in(ANSWER_US);
        st.look_at = dev.ask_until;
        return;
    }
}

static void work_done(uint32_t c0) {
    const uint32_t c = DWT_CYCCNT - c0;
    st.work++;
    st.work_sum += c;
    if (c > st.work_max) {
        st.work_max = c;
    }
}

// From the hook, when the port has too much current or st.look_at has come.
static void __attribute__((noinline)) look(void) {
    const uint32_t c0 = DWT_CYCCNT;
    const uint32_t now = time_us_32();
    st.look_at = st.calls + calls_in(ASK_IDLE_US);
    if (phase != PHASE_UP) {
        busy = true;  // restart() knows how long
    } else if (overcurrent()) {
        overcurrents++;
        oc_wait_us = !oc_wait_us ? OC_FIRST_US : oc_wait_us < OC_MOST_US / 2u ? 2u * oc_wait_us : OC_MOST_US;
        port_off(oc_wait_us);
    } else {
        if (now - t_on >= OC_FORGET_US) {
            oc_wait_us = 0;
        }
        look_devices();
    }
    work_done(c0);
}

static inline __attribute__((always_inline)) bool usb_irq_pending(void) {
    return nvic_hw->ispr[USBCTRL_IRQ / 32] & USB_IRQ_BIT;
}

// The controller's interrupt handler and the stack's task, if they have work.
// Core 0, from the hook and from loop().
static void __attribute__((noinline)) serve(void) {
    const uint32_t c0 = DWT_CYCCNT;
    const uint32_t now = time_us_32();
    bool work = false;
    if (phase != PHASE_UP) {
        work = restart(now);
    } else {
        bool ok = true;
        if (usb_irq_pending()) {
            if (usb_hw->ints) {
                st.ints++;
                if (usb_hw->ints & USB_INTS_ERROR_RX_TIMEOUT_BITS) {
                    // TinyUSB says nothing about it if a keyboard's poll had
                    // no answer. It does not matter whose it was.
                    timeouts++;
                    dev.suspect = dev.present;
                    look_in(ASK_TIMEOUT_US);
                }
                ok = guarded(stack_irq);
                work = true;
            }
            nvic_hw->icpr[USBCTRL_IRQ / 32] = USB_IRQ_BIT;  // set again if the controller still has more
            busy = true;
            busy_until = now + BUSY_US;
        }
        if (ok) {
            if (tuh_task_event_ready()) {
                st.tasks++;
                ok = guarded(stack_task);
                busy = true;
                busy_until = now + BUSY_US;
                work = true;
            } else if ((int32_t)(busy_until - now) <= 0) {
                busy = false;  // only with nothing due, however late this call is
            }
        }
        if (!ok) {
            stack_failed();
        }
    }
    if (work) {
        work_done(c0);
    }
}

void __attribute__((noinline, section(".scratch_y.usb_hook"))) usb_host_hook(void) {
    st.calls++;
    if (running) {
        if (usb_irq_pending() || busy) {
            serve();
        }
        // After it, not in its place: a report must not wait for the next
        // call, nor an endless row of timeouts keep look() from its turn.
        if (!(st.calls & 15u) && (overcurrent() || (int32_t)(st.calls - st.look_at) >= 0)) {
            look();
        }
    }
    if (load_clocks && ++load_n >= load_every) {
        load_n = 0;
        st.loads++;
        const uint32_t c1 = DWT_CYCCNT;
        while (DWT_CYCCNT - c1 < load_clocks) {
        }
    }
}

static void hook_on(void) {
    DEMCR |= 1u << 24;  // TRCENA: core 0's cycle counter
    DWT_CTRL |= 1u;     // CYCCNTENA
}

void usb_host_start(void) {
    if (running || failed) {
        return;
    }
    // Without --wrap nothing refers to it, and the link would not fail.
    __asm volatile("" : : "r"(__wrap_panic), "r"(__wrap___assert_func));
    hook_on();
    busy = true;
    busy_until = time_us_32() + BUSY_US;
    st.look_at = st.calls + calls_in(ASK_IDLE_US);
    failed = !stack_up();
    running = !failed;
}

bool usb_host_running(void) {
    return running;
}

bool usb_host_failed(void) {
    return failed;
}

void usb_host_error(void) {
    // Forces the interrupt that the controller raises for a data sequence
    // error. The reset of the controller ends it.
    if (running && phase == PHASE_UP) {
        usb_hw->intf = USB_INTF_ERROR_DATA_SEQ_BITS;
    }
}

void usb_host_task(void) {
    // The watcher has returned, perhaps in the middle of RESTORE's pulse
    // (#92). What follows, here and in loop(), can take long.
    board_restore_finish();
    if (running) {
        serve();
    }
}

void usb_host_load(uint32_t clocks, uint32_t every) {
    const uint32_t irqs = save_and_disable_interrupts();
    load_clocks = clocks;
    load_every = every ? every : 1;
    load_n = 0;
    restore_interrupts(irqs);
    hook_on();
}

uint32_t usb_host_time(uint32_t *max_out) {
    DEMCR |= 1u << 24;
    DWT_CTRL |= 1u;
    uint32_t lo = ~0u, hi = 0;
    const uint32_t irqs = save_and_disable_interrupts();
    for (unsigned i = 0; i < 100; i++) {
        const uint32_t c0 = DWT_CYCCNT;
        usb_host_hook();
        const uint32_t c = DWT_CYCCNT - c0;
        lo = c < lo ? c : lo;
        hi = c > hi ? c : hi;
    }
    restore_interrupts(irqs);
    *max_out = hi;
    return lo;
}

static uint32_t times[6];
static void time_stack(void) {
    // Each twice: the first call after the console's code may miss in the
    // flash cache, the second runs from it. The interrupt handler finds
    // nothing to do here.
    for (unsigned i = 0; i < 2; i++) {
        uint32_t c0 = DWT_CYCCNT;
        (void)tuh_task_event_ready();
        times[i] = DWT_CYCCNT - c0;
        c0 = DWT_CYCCNT;
        tuh_task_ext(0, false);
        times[2 + i] = DWT_CYCCNT - c0;
        c0 = DWT_CYCCNT;
        hcd_int_handler(0, true);
        times[4 + i] = DWT_CYCCNT - c0;
    }
}

void usb_host_time_stack(uint32_t out[6]) {
    DEMCR |= 1u << 24;
    DWT_CTRL |= 1u;
    memset(times, 0, sizeof(times));
    if (running && phase == PHASE_UP) {
        const uint32_t irqs = save_and_disable_interrupts();
        if (!guarded(time_stack)) {
            stack_failed();
        }
        restore_interrupts(irqs);
    }
    memcpy(out, times, sizeof(times));
}

void usb_host_report(Print &out) {
    const uint32_t irqs = save_and_disable_interrupts();
    const usb_stats_t s = st;
    restore_interrupts(irqs);
    out.printf("usb host=%s poll_us=%lu calls=%lu ints=%lu tasks=%lu work=%lu work_max=%lu work_sum=%lu "
               "load=%lu every=%lu loads=%lu connected=%u mounts=%lu umounts=%lu reports=%lu hotkeys=%lu "
               "keys=%lu restores=%lu restore_blocked=%lu restore_max_us=%lu "
               "timeouts=%lu silent=%lu fault=%u overcurrents=%lu wait_ms=%lu errors=%lu restarts=%lu error=",
               failed ? "failed" : !running ? "off" : phase == PHASE_UP ? "on" : off_us == POWER_OFF_US ? "restart" : "overcurrent", (unsigned long)cia_bus_hook_us, (unsigned long)(s.calls - calls_from),
               (unsigned long)s.ints, (unsigned long)s.tasks, (unsigned long)s.work, (unsigned long)s.work_max,
               (unsigned long)s.work_sum, (unsigned long)load_clocks, (unsigned long)load_every,
               (unsigned long)s.loads, running && (usb_hw->sie_status & USB_SIE_STATUS_SPEED_BITS) ? 1u : 0u,
               (unsigned long)s.mounts, (unsigned long)s.umounts, (unsigned long)s.reports,
               (unsigned long)s.hotkeys, (unsigned long)usb_keys_changes, (unsigned long)board_restore_data.pulses,
               (unsigned long)board_restore_data.blocked, (unsigned long)board_restore_data.longest,
               (unsigned long)timeouts, (unsigned long)silences, overcurrent() ? 1u : 0u, (unsigned long)overcurrents,
               (unsigned long)(oc_wait_us / 1000u), (unsigned long)s.errors, (unsigned long)s.restarts);
    char error[sizeof(error_text)];  // as one word
    size_t n = 0;
    for (const char *p = error_text; *p; p++) {
        if (*p > ' ') {
            error[n++] = *p;
        } else if (n && p[1] > ' ') {
            error[n++] = '_';
        }
    }
    error[n] = '\0';
    out.printf("%s last=", n ? error : "-");
    for (unsigned i = 0; i < s.last_len; i++) {
        out.printf("%02x", s.last[i]);
    }
    out.println(s.last_len ? "" : "-");
}

void usb_host_clear(void) {
    const uint32_t irqs = save_and_disable_interrupts();
    const usb_stats_t keep = st;
    memset(&st, 0, sizeof(st));
    st.calls = keep.calls;
    st.look_at = keep.look_at;
    calls_from = keep.calls;
    timeouts = silences = overcurrents = 0;
    st.mounts = keep.mounts;  // what is attached stays known
    st.umounts = keep.umounts;
    st.hotkeys = keep.hotkeys;
    restore_interrupts(irqs);
}

// TinyUSB's HID host callbacks, from its task: count the reports, keep the
// last one, and watch a keyboard's reports for the hotkeys, which
// go to the supervisor through the link's EVENTS register. The same reports
// give the C64's keys and RESTORE (usb_keys.c, #12, #92). TinyUSB asks for
// the boot protocol (its default), so a keyboard's reports have the boot
// layout.
void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *desc_report, uint16_t desc_len) {
    (void)desc_report;
    (void)desc_len;
    st.mounts++;
    usb_keys_plug(instance);
    if (dev_addr < DEVICES && instance < CFG_TUH_HID) {
        const uint8_t bit = (uint8_t)(1u << dev_addr);
        dev.address[instance] = dev_addr;
        dev.present |= bit;
        dev.answered &= (uint8_t)~bit;
        dev.mute &= (uint8_t)~bit;
        heard(dev_addr);
        dev.suspect |= bit;  // asked soon: does it answer at all?
        look_in(ASK_TIMEOUT_US);
    }
    tuh_hid_receive_report(dev_addr, instance);
}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
    if (dev_addr < DEVICES && instance < CFG_TUH_HID) {
        dev.present &= (uint8_t)~(1u << dev_addr);
        dev.held &= (uint16_t)~(1u << instance);
        if (dev.asking == dev_addr) {
            dev.asking = 0;  // TinyUSB drops the request
        }
    }
    launch_hotkeys_unplug(&hotkeys, instance);
    usb_keys_unplug(instance);
    st.umounts++;
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report, uint16_t len) {
    st.reports++;
    st.last_len = (uint8_t)(len < sizeof(st.last) ? len : sizeof(st.last));
    memcpy(st.last, report, st.last_len);
    heard(dev_addr);
    if (tuh_hid_interface_protocol(dev_addr, instance) == HID_ITF_PROTOCOL_KEYBOARD &&
        tuh_hid_get_protocol(dev_addr, instance) == HID_PROTOCOL_BOOT) {
        const uint8_t fired = launch_hotkeys_report(&hotkeys, instance, report, len);
        if (fired) {
            st.hotkeys++;
#if CIA_LINK
            static_assert(LAUNCH_HOTKEY_LAUNCHER == LINK_EVENT_HOTKEY && LAUNCH_HOTKEY_SWAP == LINK_EVENT_SWAP,
                          "launch_hotkey.h and c64link.h agree");
            link_set_event(fired);
#endif
        }
        if (len >= 8) {
            usb_keys_report(instance, report);
            uint32_t word[2];
            memcpy(word, report, sizeof(word));
            if (word[0] | word[1]) {
                dev.held |= (uint16_t)(1u << instance);
                look_in(ASK_HELD_US);
            } else {
                dev.held &= (uint16_t)~(1u << instance);
            }
        }
    }
    tuh_hid_receive_report(dev_addr, instance);
}

#endif
