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

typedef struct {
    uint32_t calls;      // hook calls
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
    PHASE_OFF,   // the port has no power until POWER_OFF_US after t_off
};
static phase_t phase;
static bool failed;           // the stack could not be taken down or started again
static uint32_t t_off;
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

static void stack_failed(void) {
    st.errors++;
    gpio_put(CIA1_GPIO_USB_EN, false);
    for (unsigned i = 0; i < CFG_TUH_HID; i++) {
        launch_hotkeys_unplug(&hotkeys, i);
        usb_keys_unplug(i);
    }
    phase = PHASE_STOP;
    t_off = time_us_32();
    busy = true;  // the hook goes on with restart()
}

// A step of the way back to PHASE_UP. True if it did something.
static bool restart(uint32_t now) {
    bool ok;
    if (phase == PHASE_STOP) {
        ok = stack_down();
        phase = PHASE_OFF;
    } else if (now - t_off < POWER_OFF_US) {
        return false;
    } else {
        ok = stack_up();
        phase = PHASE_UP;
        busy_until = now + BUSY_US;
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
        const uint32_t c = DWT_CYCCNT - c0;
        st.work++;
        st.work_sum += c;
        if (c > st.work_max) {
            st.work_max = c;
        }
    }
}

void __attribute__((noinline, section(".scratch_y.usb_hook"))) usb_host_hook(void) {
    st.calls++;
    if (running && (usb_irq_pending() || busy)) {
        serve();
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
               "errors=%lu restarts=%lu error=",
               failed ? "failed" : !running ? "off" : phase == PHASE_UP ? "on" : "restart", (unsigned long)cia_bus_hook_us, (unsigned long)s.calls,
               (unsigned long)s.ints, (unsigned long)s.tasks, (unsigned long)s.work, (unsigned long)s.work_max,
               (unsigned long)s.work_sum, (unsigned long)load_clocks, (unsigned long)load_every,
               (unsigned long)s.loads, running && (usb_hw->sie_status & USB_SIE_STATUS_SPEED_BITS) ? 1u : 0u,
               (unsigned long)s.mounts, (unsigned long)s.umounts, (unsigned long)s.reports,
               (unsigned long)s.hotkeys, (unsigned long)usb_keys_changes, (unsigned long)board_restore_data.pulses,
               (unsigned long)board_restore_data.blocked, (unsigned long)board_restore_data.longest,
               (unsigned long)s.errors, (unsigned long)s.restarts);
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
    tuh_hid_receive_report(dev_addr, instance);
}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
    (void)dev_addr;
    launch_hotkeys_unplug(&hotkeys, instance);
    usb_keys_unplug(instance);
    st.umounts++;
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report, uint16_t len) {
    st.reports++;
    st.last_len = (uint8_t)(len < sizeof(st.last) ? len : sizeof(st.last));
    memcpy(st.last, report, st.last_len);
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
        }
    }
    tuh_hid_receive_report(dev_addr, instance);
}

#endif
