// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the hook that serves CIA 1's USB host while PHI2 runs
// (firmware/cia/usb_host.cpp, #228), against a small model of TinyUSB's
// host stack: an attach raises an interrupt, and the enumeration then goes
// on in steps, some timed (no interrupt) and some that end in the
// controller's interrupt. The hook must take every step, wherever PHI2
// starts between them, and must stop asking when nothing goes on.
//
// After an error in the stack, a panic() or a failed assert() that would
// stop the firmware, the hook must release the keys and start the stack
// again. The linker's --wrap leads both to usb_host.cpp, as in the firmware.
//
// The same after two faults that raise no error: a keyboard that stops
// answering, and too much current at the port (USB_FLT).
//
// And RESTORE (#92): from a keyboard's reports to the pulse on ~NMI, in
// steps of 1 us, as the watcher calls the hook. The hook and the pulse are
// the firmware's own code (watch_hook.h, board_restore.c), with the pin in
// the model.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sim.h"
#include "usb_host.h"
#include "cia_bus.h"
#include "board.h"
#include "watch_hook.h"
#define BENCH 0  // the board build
static uint32_t millis(void);
#include "board_watch.h"

// ---- The model --------------------------------------------------------------

nvic_hw_t sim_nvic;
usb_hw_t sim_usb;
uint32_t (*volatile cia_bus_watch_hook)(void);
volatile uint32_t cia_bus_hook_us = 1000;

static uint32_t now_us;  // as the timer, wraps in the course of the test
static uint32_t flash_us;  // what the code between a look at the clock and pulling ~NMI low takes, from flash
static bool irqs_off;
static unsigned wrong_writes;
static uint32_t ticks;   // of 100 us

static void tick(void) {
    now_us += 100;
    ticks++;
}

// The enumeration as TinyUSB 0.20.1 does it (usbh.c): after the attach
// event come the debounce, the root port's reset and the wait after it,
// then control transfers, then the address recovery time, then more
// transfers. Timed steps in ms; 0 is a transfer, done XFER_US later.
static const uint16_t STEPS[] = {150, 50, 10, 0, 0, 2, 0, 0, 0, 0, 0, 0};
#define NSTEPS (sizeof(STEPS) / sizeof(STEPS[0]))
#define XFER_US 1500u

static struct {
    bool initialised, attached;
    bool event;           // in the stack's queue, not yet taken by its task
    bool enumerating;
    unsigned step;        // the step that goes on
    bool timed;           // it ends at `due`, without an interrupt
    bool transfer;        // it ends with an interrupt at `due`
    uint32_t due;
    unsigned mounts;
    unsigned ready_calls, task_calls;
    bool report;          // a report is in the controller
    uint8_t instance, keys[8];
    uint32_t work_us;     // what the task takes for a report
} usb;

// How the keyboard answers once it is mounted. Like TinyUSB's driver, the
// model says nothing about a poll of the keyboard's endpoint without an
// answer, other than the controller's timeout interrupt.
static enum {
    KB_WORKS,
    KB_STALLS,   // answers the request with a STALL
    KB_NAKS,     // its program hangs: its USB hardware goes on sending NAKs
    KB_DEAD,     // no answer to anything
} kb;
static bool poll_timeouts;  // the controller raises a timeout for a poll without an answer
static struct {
    bool active, done;    // a request goes on; it has ended
    uint32_t due;
    xfer_result_t result;
    tuh_xfer_t xfer;
    unsigned requests;
} ctl;

// The port's current: too much whenever the power is on.
static bool shorted, flt_stuck;
#define FLT_US 10000u  // U1502 reports it after this time

// What outlives a device, and what an error leaves behind.
static bool stack_on;         // between tusb_init() and tusb_deinit()
static bool usb_irq_on;       // the USB interrupt is on in the NVIC
static uint32_t t_power;      // when USB_EN last changed
static uint32_t power_off;    // the shortest time without power
static uint32_t claimed = 0x00FFFFFFu;  // the spin locks: eight are free
static spin_lock_t locks[NUM_SPIN_LOCKS];
static int own_locks[4];      // the queues' two, then usbh's and the controller's
static uint32_t core = 0, exception = 0;
static enum { FAIL_NOTHING, FAIL_TASK_PANIC, FAIL_TASK_ASSERT, FAIL_IRQ_PANIC, FAIL_INIT, FAIL_DEINIT } fail;

static bool nmi_low;
// A loop that waits with interrupts off sees the clock go on. The clock does
// not see the code between it and the release: sim_oe() has that.
uint32_t time_us_32(void) {
    const uint32_t t = now_us;
    now_us += irqs_off ? 1 : nmi_low ? 0 : flash_us;
    return t;
}
static uint32_t millis(void) { return now_us / 1000; }
uint32_t save_and_disable_interrupts(void) {
    const bool was = irqs_off;
    irqs_off = true;
    return was;
}
void restore_interrupts(uint32_t status) { irqs_off = status; }
static char line[1024];  // what the console gets
void Print::printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const size_t n = strlen(line);
    vsnprintf(line + n, sizeof(line) - n, format, args);
    va_end(args);
}
void Print::println(const char *) {}
bool tuh_hid_receive_report(uint8_t, uint8_t) { return true; }
static uint8_t itf_protocol = HID_ITF_PROTOCOL_KEYBOARD, protocol = HID_PROTOCOL_BOOT;
uint8_t tuh_hid_interface_protocol(uint8_t, uint8_t) { return itf_protocol; }
uint8_t tuh_hid_get_protocol(uint8_t, uint8_t) { return protocol; }
uint32_t get_core_num(void) { return core; }
uint32_t __get_current_exception(void) { return exception; }
void irq_set_enabled(unsigned num, bool enabled) {
    if (num == USBCTRL_IRQ) {
        usb_irq_on = enabled;
    }
}

spin_lock_t *spin_lock_instance(unsigned num) { return &locks[num]; }
void spin_unlock_unsafe(spin_lock_t *lock) { *lock = 0; }
bool spin_lock_is_claimed(unsigned num) { return claimed & (1u << num); }
void spin_lock_unclaim(unsigned num) {
    if (!spin_lock_is_claimed(num)) {
        wrong_writes++;
    }
    claimed &= ~(1u << num);
}
static int claim_lock(void) {
    for (unsigned i = 0; i < NUM_SPIN_LOCKS; i++) {
        if (!spin_lock_is_claimed(i)) {
            claimed |= 1u << i;
            return (int)i;
        }
    }
    panic("No spinlocks are available");
}
// critical_section_enter_blocking() and critical_section_exit().
static bool section_irqs;
static void enter(int lock) {
    if (locks[lock]) {
        printf("  FAIL waits forever for a spin lock\n");
        fflush(stdout);
        _exit(1);
    }
    section_irqs = save_and_disable_interrupts();
    locks[lock] = 1;
}
static void leave(int lock) {
    locks[lock] = 0;
    restore_interrupts(section_irqs);
}

// As TinyUSB 0.20.1: an init claims four spin locks, and a deinit gives only
// the two of its queues back. An init while the stack runs does nothing.
bool tusb_init(uint8_t, const tusb_rhport_init_t *) {
    if (stack_on) {
        return true;
    }
    for (int &lock : own_locks) {
        lock = claim_lock();
    }
    if (fail == FAIL_INIT) {
        panic("init");
    }
    stack_on = usb_irq_on = true;
    sim_usb = {};
    usb.initialised = true;
    ctl.active = ctl.done = false;
    usb.event = usb.enumerating = usb.timed = usb.transfer = usb.report = false;
    return true;
}

bool tusb_deinit(uint8_t) {
    usb_irq_on = false;
    sim_usb = {};
    stack_on = false;
    if (fail == FAIL_DEINIT) {
        panic("deinit");
    }
    if (usb.mounts) {
        enter(own_locks[3]);  // hcd_device_close()
        leave(own_locks[3]);
        tuh_hid_umount_cb(1, usb.instance);
    }
    spin_lock_unclaim((unsigned)own_locks[0]);
    spin_lock_unclaim((unsigned)own_locks[1]);
    return true;
}

// USB_EN. An attached keyboard starts anew when the power comes back.
static bool usb_en;
void gpio_put(unsigned gpio, bool on) {
    if (gpio != CIA1_GPIO_USB_EN) {
        wrong_writes++;
    } else if (on != usb_en) {
        if (on && now_us - t_power < power_off) {
            power_off = now_us - t_power;
        }
        usb_en = on;
        t_power = now_us;
        if (on) {
            kb = KB_WORKS;
        }
        if (on && stack_on && usb.attached) {
            sim_usb.ints |= 1;
        }
    }
}

uint32_t sim_in_hi(void) {
    const bool low = flt_stuck || (shorted && usb_en && now_us - t_power >= FLT_US);
    return low ? ~(1u << (CIA1_GPIO_USB_FLT - 32)) : ~0u;
}

#define INT_CONTROL 2u  // in ints: a request has ended

// TinyUSB takes one request at a time, none while it enumerates, and tries a
// failed one four times.
bool tuh_control_xfer(tuh_xfer_t *xfer) {
    if (xfer->setup->bmRequestType != 0x80 || xfer->setup->bRequest != TUSB_REQ_GET_STATUS ||
        xfer->setup->wLength != 2 || !xfer->buffer || !xfer->complete_cb) {
        wrong_writes++;
    }
    if (ctl.active || usb.enumerating || !usb.mounts) {
        return false;
    }
    ctl.requests++;
    ctl.active = true;
    ctl.xfer = *xfer;
    ctl.due = now_us + (kb == KB_DEAD ? 4 : 3) * 1000u;
    ctl.result = kb == KB_DEAD ? XFER_RESULT_FAILED : kb == KB_STALLS ? XFER_RESULT_STALLED : XFER_RESULT_SUCCESS;
    return true;
}
bool tuh_edpt_abort_xfer(uint8_t, uint8_t ep_addr) {
    if (ep_addr || !ctl.active) {
        wrong_writes++;
    }
    ctl.active = ctl.done = false;
    return true;
}

static void controller(void) {
    if (ctl.active && !ctl.done && kb != KB_NAKS && (int32_t)(now_us - ctl.due) >= 0) {
        ctl.done = true;
        sim_usb.ints |= INT_CONTROL;
    }
    static uint32_t t_poll;
    if (kb == KB_DEAD && poll_timeouts && usb_en && stack_on && now_us - t_poll >= 8000) {
        t_poll = now_us;
        sim_usb.ints |= USB_INTS_ERROR_RX_TIMEOUT_BITS;
    }
    if (usb.transfer && (int32_t)(now_us - usb.due) >= 0) {
        usb.transfer = false;
        sim_usb.ints |= 1;
    }
    // The NVIC's pending bit follows the controller's request line. The
    // hook clears it through icpr.
    sim_nvic.ispr[0] &= ~sim_nvic.icpr[0];
    sim_nvic.icpr[0] = 0;
    sim_usb.ints |= sim_usb.intf;
    if (sim_usb.ints) {
        sim_nvic.ispr[0] |= 1u << USBCTRL_IRQ;
    }
}

void hcd_int_handler(uint8_t, bool) {
    if (sim_usb.ints & ~(USB_INTF_ERROR_DATA_SEQ_BITS | USB_INTS_ERROR_RX_TIMEOUT_BITS | INT_CONTROL)) {
        usb.event = true;
    }
    if (fail == FAIL_IRQ_PANIC) {
        fail = FAIL_NOTHING;
        enter(own_locks[3]);
        panic("buf_ctrl @ 0x%lX already available", 0x50100080ul);
    }
    const uint32_t ints = sim_usb.ints;
    sim_usb.ints = 0;
    if (ints & USB_INTF_ERROR_DATA_SEQ_BITS) {
        panic("Data Seq Error \n");
    }
}

bool tuh_task_event_ready(void) {
    usb.ready_calls++;
    return usb.event || ctl.done || (usb.timed && (int32_t)(now_us - usb.due) >= 0);
}

static void start_step(void) {
    if (usb.step == NSTEPS) {
        usb.enumerating = false;
        usb.mounts++;
        tuh_hid_mount_cb(1, 0, nullptr, 0);
        return;
    }
    usb.timed = STEPS[usb.step] != 0;
    usb.transfer = !usb.timed;
    usb.due = now_us + (usb.timed ? STEPS[usb.step] * 1000u : XFER_US);
}

void tuh_task_ext(uint32_t, bool) {
    usb.task_calls++;
    if (fail == FAIL_TASK_PANIC || fail == FAIL_TASK_ASSERT) {
        const bool assertion = fail == FAIL_TASK_ASSERT;
        fail = FAIL_NOTHING;
        enter(own_locks[3]);
        if (assertion) {
            __assert_func("hcd_rp2040.c", 563, "hcd_edpt_open", "int_idx < USB_HOST_INTERRUPT_ENDPOINTS");
        }
        panic("buf_ctrl @ 0x%lX already available", 0x50100080ul);
    }
    if (ctl.done) {
        ctl.active = ctl.done = false;
        ctl.xfer.result = ctl.result;
        ctl.xfer.complete_cb(&ctl.xfer);
    }
    if (usb.timed && (int32_t)(now_us - usb.due) >= 0) {
        usb.timed = false;
        usb.step++;
        start_step();
    }
    if (usb.event && usb.report) {
        usb.event = usb.report = false;
        tuh_hid_report_received_cb(1, usb.instance, usb.keys, sizeof(usb.keys));
        now_us += usb.work_us;  // the task goes on after it
    }
    if (usb.event) {
        usb.event = false;
        if (!usb.enumerating) {
            usb.enumerating = true;
            usb.step = 0;
        } else {
            usb.step++;
        }
        start_step();
    }
}

// The matrix, always ready: keyboard.cpp tests it.
static uint64_t matrix_keys;
bool board_keys_ready(void) { return true; }
bool board_keys_begin(uint64_t keys) {
    matrix_keys = keys;
    return true;
}
bool board_keys_step(void) { return true; }
uint64_t board_keys(void) { return matrix_keys; }

// ---- RESTORE ------------------------------------------------------------------

// The pin that board_restore.c drives: ~NMI, low from us or from elsewhere.
sio_hw_t sim_sio;
static bool nmi_other;
static uint32_t nmi_since;
static unsigned nmi_pulses;
static uint32_t nmi_shortest, nmi_longest;

uint32_t sim_in(void) { return nmi_low || nmi_other ? ~(1u << CIA1_GPIO_NMI) : ~0u; }

// The code that releases ~NMI comes from flash, and takes flash_us, unless it
// ran a moment ago and is still in the cache (#329). A turn that releases no
// pin runs it too.
#define CACHED_US 100u
static uint32_t release_ran;

void sim_oe(uint32_t pins, bool on) {
    if (!on) {
        const bool cached = now_us - release_ran < CACHED_US;
        now_us += cached ? 0 : flash_us;
        release_ran = now_us;
        if (!pins) {
            return;
        }
    }
    if (pins != 1u << CIA1_GPIO_NMI || on == nmi_low) {
        wrong_writes++;
        return;
    }
    nmi_low = on;
    if (on) {
        nmi_since = now_us;
        return;
    }
    const uint32_t us = now_us - nmi_since;
    nmi_pulses++;
    nmi_shortest = us < nmi_shortest ? us : nmi_shortest;
    nmi_longest = us > nmi_longest ? us : nmi_longest;
}

// ---- Core 0 -------------------------------------------------------------------

static void attach(void) {
    usb.attached = true;
    sim_usb.ints |= 1;
}

// The bus stands still: loop() calls usb_host_task() after each return of the
// watcher (at most 100 ms). The watcher calls the hook in between. The USB
// interrupt must be off: a panic in it could not be caught.
static void bus_idle(uint32_t us, bool loop_last) {
    const uint32_t end = now_us + us;
    while (now_us != end) {
        tick();
        controller();
        if (usb_irq_on) {
            wrong_writes++;
        }
        if (ticks % 1000 == 0) {
            if (now_us != end || loop_last) {
                usb_host_task();
            }
        } else if (ticks % 10 == 0 && cia_bus_watch_hook) {
            cia_bus_watch_hook();
        }
    }
}

// PHI2 runs: interrupts wait, core 0 stays in the watcher, only the hook runs.
static void bus_runs(uint32_t us) {
    const uint32_t end = now_us + us;
    while (now_us != end) {
        tick();
        controller();
        if (ticks % (cia_bus_hook_us / 100) == 0) {
            cia_bus_watch_hook();
        }
    }
}

// The same in steps of 1 us, with the hook's own times (cia_bus.c).
static void bus_runs_fine(uint32_t us) {
    static uint32_t t_hook;
    const uint32_t end = now_us + us;
    while ((int32_t)(end - now_us) > 0) {
        now_us++;
        controller();
        const uint32_t now = now_us;
        if (now - t_hook >= cia_bus_hook_us) {
            t_hook = cia_bus_hook_from(now, cia_bus_watch_hook(), cia_bus_hook_us);
        }
    }
}

// A report with up to two keys, and `us` until the next one.
static void report(uint8_t instance, uint8_t key1, uint8_t key2, uint32_t us) {
    usb.instance = instance;
    memset(usb.keys, 0, sizeof(usb.keys));
    usb.keys[2] = key1;
    usb.keys[3] = key2;
    usb.report = true;
    sim_usb.ints |= 1;
    bus_runs_fine(us);
}

// ---- Checks -----------------------------------------------------------------

static int checks, failures;

static void check(bool ok, const char *what, uint32_t arg) {
    checks++;
    if (!ok) {
        failures++;
        if (failures <= 10) {
            printf("  FAIL %s (%lu us)\n", what, (unsigned long)arg);
        }
    }
}

static void reset(void) {
    // usb_host.cpp stays started: only the device and the stack start over.
    tuh_hid_umount_cb(1, 0);
    memset(&ctl, 0, sizeof(ctl));
    kb = KB_WORKS;
    memset(&usb, 0, sizeof(usb));
    memset(&sim_nvic, 0, sizeof(sim_nvic));
    memset(&sim_usb, 0, sizeof(sim_usb));
}

#define PAGE_UP 0x4B
#define KEY_A 0x04
#define ROLLOVER 0x01

static void nmi_clear(void) {
    nmi_pulses = 0;
    nmi_shortest = ~0u;
    nmi_longest = 0;
}

// `pulses` pulses since nmi_clear(), each of the right length, and none on.
static void nmi_check(unsigned pulses, const char *what) {
    check(nmi_pulses == pulses, what, nmi_pulses);
    check(!board_restore_data.low && !nmi_low, "~NMI is released", 0);
    check(!wrong_writes, "nothing else is written to the pins", wrong_writes);
    if (nmi_pulses) {
        check(nmi_shortest >= 20, "at least 20 us", nmi_shortest);
        check(nmi_longest <= 22, what, nmi_longest);
    }
    nmi_clear();
}

static void test_restore(void) {
    reset();
    tuh_hid_mount_cb(1, 0, nullptr, 0);
    bus_runs_fine(5000);
    usb.work_us = 60;  // longer than the pulse, and must not be in it
    nmi_clear();

    report(0, KEY_A, 0, 5000);
    report(0, 0, 0, 5000);
    nmi_check(0, "another key");

    // Held for two seconds, with a report every 8 ms (a keyboard that
    // ignores SET_IDLE), and another key pressed and released meanwhile.
    for (unsigned i = 0; i < 250; i++) {
        report(0, PAGE_UP, i >= 100 && i < 150 ? KEY_A : 0, 8000);
    }
    report(0, 0, 0, 8000);
    nmi_check(1, "a held key gives one pulse");

    // Too many keys at once: the report says nothing about the keys.
    report(0, PAGE_UP, 0, 8000);
    report(0, ROLLOVER, ROLLOVER, 8000);
    report(0, PAGE_UP, 0, 8000);
    report(0, 0, 0, 8000);
    nmi_check(1, "a phantom state does not press again");

    // Presses as fast as a full speed keyboard can report them, at every
    // phase of the hook: one pulse each.
    for (uint32_t us = 1000; us < 1100; us++) {
        report(0, PAGE_UP, 0, 1000 + us);
        report(0, 0, 0, us);
    }
    bus_runs_fine(3000);
    nmi_check(100, "repeated presses");

    // A key that bounces: each press that the keyboard reports is a press,
    // as with the one-shot. The pulses stay apart.
    for (unsigned i = 0; i < 5; i++) {
        report(0, PAGE_UP, 0, 2000);
        report(0, 0, 0, 2000);
    }
    report(0, PAGE_UP, 0, 50000);
    report(0, 0, 0, 5000);
    nmi_check(6, "a bouncing key");

    // Code that comes slowly from flash makes the pulse neither shorter nor
    // longer.
    flash_us = 4;
    for (unsigned i = 0; i < 10; i++) {
        report(0, PAGE_UP, 0, 2003);
        report(0, 0, 0, 2003);
    }
    nmi_check(10, "slow code");
    now_us += 1000;
    check(board_restore(), "restore", 0);
    nmi_check(1, "slow code, restore on the console");
    flash_us = 0;

    // The watcher returns in the middle of a pulse, after `us` of it: loop()
    // calls usb_host_task(), and ~NMI is high again before anything else.
    for (uint32_t us = 0; us < 20; us++) {
        board_restore_press();
        cia_bus_watch_hook();
        check(nmi_low, "the hook pulls ~NMI low", us);
        now_us += us;
        usb_host_task();
        nmi_check(1, "usb_host_task() ends the pulse");
    }
    // The console's `restore`: the whole pulse at once.
    check(board_restore(), "restore", 0);
    nmi_check(1, "restore on the console");
    nmi_other = true;
    check(!board_restore(), "restore with ~NMI low", 0);
    nmi_other = false;
    nmi_check(0, "restore with ~NMI low");

    // ~NMI held low by CIA 2 or a cartridge: nothing, then or later.
    const uint32_t blocked = board_restore_data.blocked;
    nmi_other = true;
    report(0, PAGE_UP, 0, 5000);
    nmi_other = false;
    bus_runs_fine(5000);
    report(0, 0, 0, 5000);
    nmi_check(0, "~NMI is low already");
    check(board_restore_data.blocked == blocked + 1, "and it is counted", board_restore_data.blocked);

    // Unplugged with the key down, and plugged in again.
    report(0, PAGE_UP, 0, 5000);
    tuh_hid_umount_cb(1, 0);
    bus_runs_fine(5000);
    nmi_check(1, "unplugged with the key down");
    tuh_hid_mount_cb(1, 0, nullptr, 0);
    report(0, PAGE_UP, 0, 5000);
    report(0, 0, 0, 5000);
    nmi_check(1, "the next keyboard's press");

    // Two keyboards: a report of one does not end the press on the other.
    tuh_hid_mount_cb(1, 1, nullptr, 0);
    report(0, PAGE_UP, 0, 5000);
    report(1, KEY_A, 0, 5000);
    report(0, PAGE_UP, 0, 50000);  // A reaches the matrix, and may go again
    nmi_check(1, "two keyboards");
    report(1, PAGE_UP, 0, 5000);
    nmi_check(1, "the key on the other keyboard");
    report(0, 0, 0, 5000);
    report(1, 0, 0, 5000);

    // Not a keyboard, or not the boot protocol's layout: ignored.
    itf_protocol = 2;
    report(2, PAGE_UP, 0, 5000);
    itf_protocol = HID_ITF_PROTOCOL_KEYBOARD;
    protocol = 1;
    report(2, PAGE_UP, 0, 5000);
    protocol = HID_PROTOCOL_BOOT;
    report(CFG_TUH_HID, PAGE_UP, 0, 5000);
    nmi_check(0, "not a boot keyboard");
}

// ---- The board's watcher ---------------------------------------------------------

// The watcher returns after idle_us without PHI2, and after run_us with it.
const cia_board_t board = {};
static uint32_t phi2_rate, passes;  // cycles per ms
uint32_t cia_bus_passes(void) { return passes; }
// With PHI2 it goes on for as long as cia_bus_watch_stay says so (#385);
// on_stay then gets the number of times so far and may change the model.
bool (*volatile cia_bus_watch_stay)(void);
static void (*on_stay)(unsigned n);
void cia_bus_watch_ports(const cia_board_t *, uint32_t idle_us, uint32_t run_us) {
    for (unsigned n = 1;; n++) {
        const uint32_t us = phi2_rate ? (run_us ? run_us : 1000000) : idle_us;
        passes += (uint32_t)((uint64_t)us * phi2_rate / 1000);
        now_us += us + 3;
        if (!phi2_rate || !run_us || !cia_bus_watch_stay) {
            return;
        }
        irqs_off = true;
        const bool stay = cia_bus_watch_stay();
        irqs_off = false;
        if (!stay) {
            return;
        }
        if (on_stay) {
            on_stay(n);
        }
    }
}
uint32_t cia_bus_hold_lo, cia_bus_hold_hi;
const uint32_t board_gate_lo = 1, board_gate_hi = 0;
static bool held = true;
void cia_bus_hold(bool on) { held = on; }

// loop() of the board build in cia.ino: the watcher with the gate's limits,
// then gate_poll(). The gate's state goes from one call to the next.
static void board_loop(void) {
    uint32_t idle_us, run_us;
    watch_limits(0, false, &idle_us, &run_us);
    board_watch(&board, idle_us, run_us);
    gate_poll();
    check(held == !cia_board.gate_open, "the pins follow the gate", 0);
}

// Runs loop() with PHI2 at `rate` until the gate is `open`; the time, at most 1 s.
static uint32_t gate_time(uint32_t rate, bool open) {
    phi2_rate = rate;
    const uint32_t t0 = now_us;
    while (now_us - t0 < 1000000 && gate.open != open) {
        board_loop();
    }
    return now_us - t0;
}

// ---- Errors of the host stack -------------------------------------------------

static unsigned long stat(const char *name) {
    Print out;
    line[0] = '\0';
    usb_host_report(out);
    char key[32];
    snprintf(key, sizeof(key), " %s=", name);
    const char *const p = strstr(line, key);
    return p ? strtoul(p + strlen(key), nullptr, 10) : ~0ul;
}

// The stack is back, with everything in its place.
static void check_back(unsigned long restarts, const char *what) {
    check(stat("restarts") == restarts, what, stat("restarts"));
    check(strstr(line, "usb host=on "), "the host runs again", 0);
    check(stack_on && usb_en && !usb_irq_on, "the stack, the power, and no interrupt", 0);
    check(!irqs_off, "the interrupts are as before", 0);
    check(__builtin_popcount(claimed) == 24 + 4, "no spin lock is lost", claimed);
    for (unsigned i = 0; i < NUM_SPIN_LOCKS; i++) {
        check(!locks[i], "no spin lock is taken", i);
    }
    check(!wrong_writes, "nothing else is written", wrong_writes);
}

static void test_error(int kind, bool phi2) {
    static const char *const NAMES[] = {"Data_Seq_Error", "buf_ctrl_@_0x%lX_already", "hcd_edpt_open"};
    const unsigned long errors = stat("errors"), restarts = stat("restarts");
    const unsigned mounts = usb.mounts;
    void (*const run)(uint32_t) = phi2 ? bus_runs_fine : [](uint32_t us) { bus_idle(us, true); };

    // Longer than a key has to stay up after the last time (#400).
    report(0, KEY_A, 0, 30000);
    check(matrix_keys != 0, "a key is down", 0);
    power_off = ~0u;
    if (kind == 0) {
        usb_host_error();
    } else {
        fail = kind == 1 ? FAIL_TASK_PANIC : kind == 2 ? FAIL_TASK_ASSERT : FAIL_IRQ_PANIC;
        sim_usb.ints |= 1;
    }
    // Every call of the hook comes back; the keys go once they were down for
    // as long as a short tap.
    run(30000);
    check(stat("errors") == errors + 1, "the error is counted", stat("errors"));
    check(strstr(line, NAMES[kind == 3 ? 1 : kind]), "and named", (uint32_t)kind);
    check(matrix_keys == 0, "the keys are released", 0);
    check(!usb_en && !stack_on, "the port is off", 0);
    check(!irqs_off, "the interrupts are as before the call", 0);
    run(450000);
    check(!usb_en, "for long enough", 0);
    usb_host_error();  // nothing to do now
    run(1000000);
    check(power_off >= 500000 && power_off < 510000, "the port was off for 0.5 s", power_off);
    check(usb.mounts == mounts + 1, "the keyboard enumerates again", usb.mounts);
    check_back(restarts + 1, "one restart");
    check(stat("errors") == errors + 1, "one error", stat("errors"));
    report(0, KEY_A, 0, 30000);
    check(matrix_keys != 0, "and its keys work", 0);
    report(0, 0, 0, 5000);
    check(matrix_keys == 0, "up again", 0);
}

// In a process of its own: exit code 42 is the real panic().
static int in_child(int (*run)(void)) {
    fflush(stdout);
    const pid_t pid = fork();
    if (!pid) {
        alarm(10);  // not inherited
        const int code = run();
        fflush(stdout);
        _exit(code);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// The restart fails: the port stays off, and the hook goes on without it.
static int restart_fails(void) {
    const int before = failures;
    report(0, KEY_A, 0, 5000);
    usb_host_error();
    bus_runs_fine(1000000);
    usb_host_start();
    bus_idle(1000000, true);
    check(matrix_keys == 0, "the keys are released", 0);
    check(!usb_en && !usb_host_running() && usb_host_failed() && !irqs_off, "the host stays off", 0);
    stat("errors");
    check(strstr(line, "usb host=failed "), "and says so", 0);
    // The board's watcher does not come back for it again.
    gate_time(0, false);
    gate_time(985, true);
    check(gate.open, "the driver gate opens", 0);
    const uint32_t t0 = now_us;
    on_stay = [](unsigned n) { phi2_rate = n < 5 ? 985 : 0; };
    board_loop();
    on_stay = nullptr;
    check(now_us - t0 >= 5 * GATE_CHECK_US && !usb_en, "the watcher goes on", now_us - t0);
    return failures != before;
}

static void test_errors(void) {
    reset();
    bus_runs(2000000);
    attach();
    bus_runs(1000000);
    check(usb.mounts == 1, "a keyboard is attached", usb.mounts);
    // More often than there are spare spin locks.
    for (unsigned round = 0; round < 12; round++) {
        for (int kind = 0; kind < 4; kind++) {
            test_error(kind, round % 3 != 2);
        }
    }

    // At any time in the enumeration that follows an error.
    for (uint32_t us = 0; us < 300000; us += 700) {
        const unsigned long restarts = stat("restarts");
        usb_host_error();
        bus_runs(501000 + us / 100 * 100);
        const unsigned mounts = usb.mounts;
        if (us / 700 % 2 && stack_on) {
            fail = FAIL_TASK_PANIC;
            sim_usb.ints |= 1;
        } else {
            usb_host_error();
        }
        bus_runs(2500000);
        check(usb.mounts > mounts, "an error in the enumeration", us);
        // The first ones come before the stack is up again: no second error.
        check_back(restarts + (us < 4000 ? stat("restarts") - restarts : 2), "two restarts");
    }

    // RESTORE goes on through a restart.
    nmi_clear();
    report(0, PAGE_UP, 0, 1500);
    usb_host_error();
    bus_runs_fine(1000000);
    nmi_check(1, "RESTORE and then an error");

    // Not TinyUSB's: a panic outside its calls, and one of core 1 or of an
    // interrupt while core 0 is in one. These stop the program as before.
    check(in_child([] { panic("elsewhere, as expected"); return 0; }) == 42, "a panic elsewhere", 0);
    check(in_child([] { __assert_func("a.c", 1, "elsewhere", "as expected"); return 0; }) == 42, "an assert elsewhere", 0);
    check(in_child([] { core = 1; usb_host_error(); bus_runs(5000); return 0; }) == 42, "a panic on core 1", 0);
    check(in_child([] { exception = 16; usb_host_error(); bus_runs(5000); return 0; }) == 42, "a panic in an interrupt", 0);

    // Also after an error of the stack that was caught: at any time in the
    // restart, and when it has failed for good.
    static uint32_t after;
    for (after = 0; after < 600000; after += after < 3000 ? 100 : 50000) {
        check(in_child([] {
                  usb_host_error();
                  if (after) {
                      bus_runs_fine(after);
                  }
                  panic("elsewhere after an error, as expected");
                  return 0;
              }) == 42, "a panic elsewhere after an error", after);
    }
    check(in_child([] { fail = FAIL_INIT; restart_fails(); panic("elsewhere, as expected"); return 0; }) == 42,
          "a panic elsewhere after a failed restart", 0);

    check(in_child([] { fail = FAIL_DEINIT; return restart_fails(); }) == 0, "the stack does not come down", 0);
    check(in_child([] { fail = FAIL_INIT; return restart_fails(); }) == 0, "the stack does not come up", 0);
}

// ---- Faults that raise no error -----------------------------------------------

// Core 0 stays with the port pins, or PHI2 stands still.
static void run_for(bool phi2, uint32_t us) { phi2 ? bus_runs(us) : bus_idle(us, true); }

// Until `done`, at most `most` us: the time.
static uint32_t until(bool phi2, bool (*done)(void), uint32_t most) {
    const uint32_t t0 = now_us;
    while (!done() && now_us - t0 < most) {
        run_for(phi2, 1000);
    }
    return now_us - t0;
}

static void plug_in(void) {
    reset();
    shorted = flt_stuck = false;
    run_for(true, 2000000);
    attach();
    run_for(true, 2000000);
    check(usb.mounts == 1 && usb_en, "a keyboard is attached", usb.mounts);
}

// The keyboard is unplugged.
static void unplug(void) {
    usb.attached = usb.enumerating = usb.timed = usb.transfer = false;
    ctl.active = ctl.done = false;
    if (stack_on && usb.mounts) {
        tuh_hid_umount_cb(1, usb.instance);
    }
    usb.mounts = 0;
}

static bool port_is_off(void) { return !usb_en; }
static bool port_is_on(void) { return usb_en; }

static void test_silent(int how, bool timeouts, bool held, bool phi2) {
    plug_in();
    const unsigned long silences = stat("silent"), restarts = stat("restarts"), errors = stat("errors");
    report(0, KEY_A, 0, 30000);
    if (!held) {
        report(0, 0, 0, 30000);
    }
    run_for(phi2, 5000000);
    check(usb_en && (matrix_keys != 0) == held, "a held key stays", 0);
    kb = how == 0 ? KB_DEAD : KB_NAKS;
    poll_timeouts = timeouts;
    power_off = ~0u;
    const uint32_t most = timeouts && how == 0 ? 800000 : how == 0 ? 1200000 : 2100000;
    const uint32_t us = until(phi2, port_is_off, 20000000);
    check(us <= (held || (timeouts && how == 0) ? most : most + 9000000), "a silent keyboard is noticed", us);
    run_for(phi2, 30000);
    check(!matrix_keys, "its keys are released", 0);
    check(stat("silent") == silences + 1 && stat("errors") == errors, "and counted", stat("silent"));
    const unsigned mounts = usb.mounts;
    run_for(phi2, 2000000);
    check(power_off >= 500000 && power_off < 520000, "the port was off for 0.5 s", power_off);
    check(usb.mounts == mounts + 1, "the keyboard enumerates again", usb.mounts);
    check_back(restarts + 1, "one restart");
    report(0, KEY_A, 0, 30000);
    check(matrix_keys != 0, "and its keys work", 0);
    run_for(phi2, 30000000);
    check(stat("silent") == silences + 1 && matrix_keys, "and stay", 0);
    report(0, 0, 0, 30000);
    poll_timeouts = false;
}

static void test_silences(void) {
    for (int i = 0; i < 16; i++) {
        test_silent(i & 1, i & 2, i & 4, i & 8);
    }

    // Idle for two hours, or a key held for ten minutes: no report, only NAKs,
    // and the requests are few.
    static const auto quiet = [](uint32_t s, const char *what) {
        const unsigned long silences = stat("silent"), restarts = stat("restarts");
        const unsigned asked = ctl.requests;
        const uint64_t keys = matrix_keys;
        for (uint32_t i = 0; i < s; i++) {
            bus_runs(1000000);
        }
        check(usb_en && stat("silent") == silences && stat("restarts") == restarts, what, stat("silent"));
        check(matrix_keys == keys, "the keys stay as they are", 0);
        return ctl.requests - asked;
    };
    for (int stalls = 0; stalls < 2; stalls++) {
        plug_in();
        kb = stalls ? KB_STALLS : KB_WORKS;
        report(0, KEY_A, 0, 5000);
        report(0, 0, 0, 30000);
        unsigned asked = quiet(7200, "idle for two hours");
        check(asked >= 700 && asked <= 730, "a request each 10 s", asked);
        report(0, KEY_A, 0, 30000);
        asked = quiet(600, "a key held for ten minutes");
        check(asked >= 550 && asked <= 601, "a request each second", asked);
        report(0, 0, 0, 30000);
    }
    // Reports are answers: typing asks for nothing.
    unsigned asked = ctl.requests;
    for (unsigned i = 0; i < 300; i++) {
        report(0, i & 1 ? 0 : KEY_A, 0, 100000);
    }
    check(ctl.requests == asked, "no requests while somebody types", ctl.requests - asked);

    // Every other request fails: nothing happens.
    const unsigned long silences = stat("silent");
    report(0, KEY_A, 0, 30000);
    for (unsigned i = 0; i < 100; i++) {
        const unsigned before = ctl.requests;
        const uint32_t us = until(true, [] { return ctl.active; }, 2000000);
        check(ctl.requests == before + 1, "it is asked", us);
        if (!(i & 1)) {
            ctl.result = XFER_RESULT_FAILED;  // and the next one succeeds
        }
        until(true, [] { return !ctl.active; }, 20000);
    }
    check(stat("silent") == silences && usb_en && matrix_keys, "single failures", 0);
    report(0, 0, 0, 30000);

    // Core 0 was away for longer than an answer may take.
    report(0, KEY_A, 0, 30000);
    until(true, [] { return ctl.active; }, 2000000);
    check(ctl.active, "asked before core 0 leaves", 0);
    now_us += 5000000;
    bus_runs(1000000);
    check(stat("silent") == silences && usb_en && matrix_keys, "core 0 was away", 0);
    report(0, 0, 0, 30000);

    // A keyboard that never answers this request is left alone, and the
    // request does not stay in TinyUSB's way. Its reports go on.
    reset();
    run_for(true, 2000000);
    attach();
    until(true, [] { return usb.mounts != 0; }, 1000000);
    kb = KB_NAKS;
    report(0, KEY_A, 0, 30000);
    check(quiet(60, "never answers the request") == 1, "asked once", ctl.requests);
    check(!ctl.active, "and the request ended", 0);
    report(0, 0, 0, 30000);
    check(!matrix_keys, "its keys work", 0);

    // Unplugged at any time around a request, or while the port is off.
    for (uint32_t us = 0; us < 12000000; us += us < 2000000 ? 50000 : 1000000) {
        plug_in();
        report(0, KEY_A, 0, 30000);
        const unsigned long before = stat("silent");
        kb = us / 50000 % 2 ? KB_DEAD : KB_NAKS;
        if (us) {
            bus_runs(us);
        }
        const bool found = stat("silent") != before;
        unplug();
        bus_runs(3000000);
        check(!matrix_keys && usb_en, "unplugged: no keys, and the port is on", us);
        check(stat("silent") == before + found, "and no fault after it", us);
        asked = ctl.requests;
        bus_runs(20000000);
        check(ctl.requests == asked, "nobody is asked", us);
        attach();
        bus_runs(1000000);
        check(usb.mounts == 1, "the next keyboard", us);
        report(0, KEY_A, 0, 30000);
        check(matrix_keys != 0, "and its key", us);
        report(0, 0, 0, 30000);
    }

    // Silent again and again: about once in a second or more.
    plug_in();
    const unsigned long before = stat("silent");
    for (unsigned i = 0; i < 30; i++) {
        bus_runs(700000);  // it answers once
        report(0, KEY_A, 0, 1000);
        kb = KB_DEAD;
        check(until(true, port_is_off, 3000000) < 1300000, "silent again", i);
        bus_runs(30000);
        check(!matrix_keys, "its keys are released again", i);
        until(true, port_is_on, 1000000);
        bus_runs(1000000);
    }
    check(stat("silent") == before + 30, "each time once", stat("silent") - before);
}

// How long the port was off, and on before that.
static void tries(bool phi2, unsigned n, uint32_t first) {
    uint32_t wait = first;
    for (unsigned i = 0; i < n; i++) {
        const uint32_t on = until(phi2, port_is_off, 1000000);
        check(on <= 30000, "off soon after an overcurrent", on);
        run_for(phi2, 30000);
        check(!matrix_keys && !stack_on, "no keys, and the stack is down", 0);
        stat("fault");
        check(strstr(line, "usb host=overcurrent "), "the usb line says so", 0);
        check(stat("wait_ms") == wait / 1000, "and for how long", stat("wait_ms"));
        const uint32_t off = 30000 + until(phi2, port_is_on, 100000000);
        check(off >= wait - 2000 && off < wait + 150000, "the port stays off", off);
        wait = wait < 64000000 ? 2 * wait : wait;
    }
}

static void test_overcurrent(void) {
    for (int phi2 = 0; phi2 < 2; phi2++) {
        // While a keyboard works, with a key down.
        plug_in();
        unsigned long count = stat("overcurrents"), restarts = stat("restarts");
        const unsigned long errors = stat("errors");
        run_for(phi2, 70000000);  // the last fault is forgotten
        report(0, KEY_A, 0, 30000);
        check(matrix_keys != 0, "a key is down", 0);
        shorted = true;
        t_power = now_us;  // the fault begins
        tries(phi2, 8, 2000000);
        check(stat("overcurrents") == count + 8 && stat("errors") == errors, "counted", stat("overcurrents"));

        // The short goes away: the next try works, and the next fault soon
        // after it still waits for longest.
        shorted = false;
        run_for(phi2, 1000000);
        check(usb.enumerating || usb.mounts, "the keyboard is back", 0);
        check_back(restarts + 8, "restarts");
        report(0, KEY_A, 0, 30000);
        check(matrix_keys != 0, "and its key", 0);
        run_for(phi2, 50000000);
        shorted = true;
        t_power = now_us;
        tries(phi2, 1, 64000000);
        shorted = false;
        run_for(phi2, 80000000);
        shorted = true;
        t_power = now_us;
        tries(phi2, 1, 2000000);

        // Unplugged while the port is off.
        until(phi2, port_is_off, 1000000);
        shorted = false;
        unplug();
        run_for(phi2, 10000000);
        check(usb_en && !usb.mounts, "the port is on without a keyboard", 0);
        attach();
        run_for(phi2, 1000000);
        check(usb.mounts == 1, "and takes the next one", usb.mounts);

        // A pin that stays low: off nearly all the time, and nothing worse.
        flt_stuck = true;
        restarts = stat("restarts");
        for (unsigned i = 0; i < 600; i++) {
            run_for(phi2, 1000000);
        }
        count = stat("restarts") - restarts;
        check(count >= 9 && count <= 14, "a flag that stays low", count);
        flt_stuck = false;
        run_for(phi2, 70000000);
        check(usb_en, "and high again", 0);
    }
}

// In a process of its own: the short is there when the host starts first.
static int overcurrent_at_start(void) {
    const int before = failures;
    gate_config = cia_gate_default_config();
    gate_passes = passes;
    gate_start_us = now_us;
    shorted = true;
    gate_time(985, true);
    while (!usb_host_running()) {
        board_loop();
    }
    check(usb_en, "the port is tried", 0);
    tries(true, 3, 2000000);
    shorted = false;
    attach();
    bus_runs(17000000);
    check(usb_en && usb.mounts == 1, "the keyboard works without the short", usb.mounts);
    return failures != before;
}

// The bench build does not read the flag, whatever GPIO47 does.
static int bench_board(void) {
    flt_stuck = true;
    usb_host_start();
    attach();
    for (unsigned i = 0; i < 100; i++) {
        bus_runs(1000000);
        flt_stuck = i & 1;
    }
    check(usb.mounts == 1 && usb_en, "the port stays on", usb.mounts);
    check(stat("overcurrents") == 0 && stat("fault") == 0 && stat("restarts") == 0, "no fault", stat("fault"));
    report(0, KEY_A, 0, 30000);
    kb = KB_DEAD;
    check(until(true, port_is_off, 3000000) < 1300000, "a silent keyboard is noticed", 0);
    printf("usbhost, bench board: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

// ---- The start on the board -----------------------------------------------------

// The gate (#276) and the start of the host share the watcher: the gate opens
// only on windows of at most CIA_GATE_WINDOW_MAX_US, the start looks at PHI2
// for PHI2_LOOK_US.
static void test_start(void) {
    gate_config = cia_gate_default_config();
    gate_passes = passes;
    gate_start_us = now_us;
    // Without PHI2 the 5 V rails may be off: no USB_EN. Nor with noise on it.
    // Neither with the gate forced open.
    static const uint32_t NOT_PHI2[] = {0, 3, 300, 5000, 100000};
    for (uint32_t mode = 0; mode < 2; mode++) {
        cia_board.gate_mode = mode;
        for (const uint32_t rate : NOT_PHI2) {
            phi2_rate = rate;
            for (const uint32_t t0 = now_us; now_us - t0 < 1000000;) {
                board_loop();
                check(!usb_en && !usb_host_running() && !usb.initialised, "the host waits for PHI2", rate);
                check(!gate.open, "and so does the gate", rate);
            }
        }
    }
    cia_board.gate_mode = 0;
    phi2_rate = 0;
    board_loop();
    check(!cia_board.gate_open, "no longer forced open", 0);
    const uint32_t opened = gate_time(985, true);
    check(gate.open && opened >= CIA_GATE_ON_MS * 1000 && opened < CIA_GATE_ON_MS * 1000 + 10000,
          "the gate opens after its time with PHI2", opened);
    const uint32_t t0 = now_us;
    while (now_us - t0 < 1000000 && !usb_host_running()) {
        board_loop();
    }
    // The window in which it looks at the rate may have begun without PHI2.
    check(opened + (now_us - t0) < 2 * PHI2_LOOK_US + 10000, "the host starts with PHI2", now_us - t0);
    check(usb_en && usb_host_running() && usb.initialised, "the port is on", 0);
    // While PHI2 runs, core 0 does not come back (#385): two and a half hours,
    // in which the timer and the count of the cycles wrap.
    static uint32_t passes0, now0, hours_rate;
    passes0 = passes;
    now0 = now_us;
    static uint32_t uptime;
    uptime = cia_board.uptime_ms;
    on_stay = [](unsigned n) {
        static uint32_t now_wraps, passes_wraps;
        now_wraps += now_us < now0;
        passes_wraps += passes < passes0;
        now0 = now_us;
        passes0 = passes;
        check(!irqs_off && gate.open && cia_board.gate_open, "the gate stays open", n);
        check(cia_board.phi2_per_ms == phi2_rate, "the probe sees the rate", cia_board.phi2_per_ms);
        // The limits, too.
        static const uint16_t rates[] = {985, 1023, 1084, 801, 1400};
        phi2_rate = n < 9000 ? rates[n / 1000 % 5] : 0;
        hours_rate = n;
        if (n == 9000) {
            check(now_wraps >= 2 && passes_wraps >= 2, "both counters wrapped", now_wraps + passes_wraps);
            const uint32_t up = cia_board.uptime_ms - uptime;
            check(up >= 9000000 && up <= 9001000, "the uptime goes on", up);
        }
    };
    const uint32_t t1 = now_us;
    board_loop();
    check(hours_rate == 9000, "the watcher does not return while PHI2 runs", hours_rate);
    check(gate.open && gate.opens == 1 && !gate.closes, "the gate stays open", gate.closes);
    check(now_us - t1 - (uint32_t)(9000 * 1000004ull) < CIA_GATE_WINDOW_US + 100, "by the timer", now_us - t1);

    // PHI2 goes on at a wrong rate: the gate closes at the first check.
    static uint32_t wrong, t_wrong;
    static const uint32_t WRONG[] = {30, 790, 1410, 2000, 100000};
    for (const uint32_t rate : WRONG) {
        gate_time(985, true);
        wrong = rate;
        on_stay = [](unsigned n) {
            if (n == 3) {
                phi2_rate = wrong;
                t_wrong = now_us;
            }
            check(n <= 3, "a wrong rate ends the stay", wrong);
        };
        board_loop();
        check(phi2_rate == wrong && !gate.open && !cia_board.gate_open, "a wrong rate closes the gate", rate);
        check(now_us - t_wrong < GATE_CHECK_US + 100, "within a second", now_us - t_wrong);
    }

    // A debug probe writes gate_mode: taken at the next check.
    gate_time(985, true);
    static uint32_t probe;
    for (probe = 2; probe != ~0u; probe--) {
        on_stay = [](unsigned n) {
            if (n == 2) {
                cia_board.gate_mode = probe;
            }
            check(n <= 2, "a new mode ends the stay", probe);
        };
        // From automatic, and back to it.
        for (unsigned i = 0; cia_board.gate_mode != probe && i < 5; i++) {
            board_loop();
        }
        check(cia_board.gate_open == (probe != 2), "the gate does what the probe says", probe);
        // Written between gate_poll() and the watcher: also taken.
        const uint32_t t = now_us;
        cia_board.gate_mode = probe == 2 ? 1 : 2;
        on_stay = [](unsigned) { check(false, "a mode not taken yet ends the stay", probe); };
        board_loop();
        check(cia_board.gate_open == (probe == 2) && now_us - t < GATE_CHECK_US + 100, "and then, too", probe);
        cia_board.gate_mode = probe;
        board_loop();
        check(cia_board.gate_open == (probe != 2), "and back", probe);
    }
    check(cia_board.gate_mode == 0 && gate.open, "automatic again", 0);

    // The console's `watch` and `rekey`, and the bench: leaves after run_us.
    uint32_t idle_us, run_us;
    watch_limits(5000, false, &idle_us, &run_us);
    check(run_us == 5000 && !cia_bus_watch_stay, "`watch 5000` leaves", run_us);
    watch_limits(5000, true, &idle_us, &run_us);
    check(run_us == 5000 && cia_bus_watch_stay == gate_stay, "`watch 5000 1000000 stay` stays", run_us);
    on_stay = nullptr;
    gate_time(985, true);
    // The rails go down and come up again, with the host on.
    const uint32_t closed = gate_time(0, false);
    check(!gate.open && closed < 5000, "the gate closes when PHI2 stops", closed);
    const uint32_t again = gate_time(985, true);
    check(gate.open && again < CIA_GATE_ON_MS * 1000 + 10000, "and opens again", again);
    phi2_rate = 0;
}

int main(void) {
    alarm(300);  // an error that is not caught right may end in a loop
    // The cycle counter's registers (DEMCR, DWT), at their own addresses.
    void *const ppb = mmap((void *)0xE0000000u, 0x10000, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (ppb != (void *)0xE0000000u) {
        printf("usbhost: cannot map the core's registers at 0xE0000000\n");
        return 1;
    }

    cia_bus_watch_hook = watch_hook;
#if defined(USB_FLT_WIRED) && !USB_FLT_WIRED
    return bench_board();
#endif
    (void)bench_board;
    check(in_child(overcurrent_at_start) == 0, "overcurrent when the host starts", 0);
    test_start();
    bus_idle(3000000, true);

    // Attached while PHI2 runs: every step comes through the hook.
    attach();
    bus_runs(1000000);
    check(usb.mounts == 1, "attach while PHI2 runs", 0);

    // Attached while the bus stands still, and PHI2 starts at any time
    // after that: in the debounce, in another timed step, in a transfer.
    // Without and with loop() between the interrupt and the first cycle.
    for (int loop_last = 0; loop_last < 2; loop_last++) {
        for (uint32_t us = 100; us <= 260000; us += 100) {
            reset();
            bus_idle(2000000, true);  // longer than the hook's second
            attach();
            bus_idle(us, loop_last);
            bus_runs(1000000);
            check(usb.mounts == 1, "attach before PHI2 starts", us);
        }
    }

    // Core 0 was away in loop() (a long command) while a timed step came due.
    reset();
    bus_idle(2000000, true);
    attach();
    bus_idle(20000, true);
    for (unsigned i = 0; i < 30000; i++) {
        tick();
    }
    bus_runs(1000000);
    check(usb.mounts == 1, "PHI2 starts after a long absence", 3000000);

    // Nothing attached: the hook asks for a second, then only looks.
    reset();
    bus_runs(1100000);
    unsigned asked = usb.ready_calls;
    bus_runs(5000000);
    check(usb.ready_calls == asked, "the hook stops asking", usb.ready_calls - asked);
    // Nor does loop() alone make it ask again (the bench's watcher returns
    // once a second while PHI2 runs).
    bus_idle(100000, true);
    asked = usb.ready_calls;
    bus_runs(1000000);
    check(usb.ready_calls == asked, "the hook does not ask after an idle bus", usb.ready_calls - asked);

    test_restore();
    test_errors();
    test_silences();
    test_overcurrent();

    printf("usbhost: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
