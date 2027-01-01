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
        if (on && stack_on && usb.attached) {
            sim_usb.ints |= 1;
        }
    }
}

static void controller(void) {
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
    if (sim_usb.ints & ~USB_INTF_ERROR_DATA_SEQ_BITS) {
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
    return usb.event || (usb.timed && (int32_t)(now_us - usb.due) >= 0);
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
void cia_bus_watch_ports(const cia_board_t *, uint32_t idle_us, uint32_t run_us) {
    const uint32_t us = phi2_rate ? (run_us ? run_us : 1000000) : idle_us;
    passes += (uint32_t)((uint64_t)us * phi2_rate / 1000);
    now_us += us + 3;
}

// loop() of the board build in cia.ino: the watcher with the gate's limits,
// then gate_poll(). The gate's state goes from one call to the next. gate_mode
// is cia_board's: 0 automatic, 1 open.
static cia_gate_t gate;
static const cia_gate_config_t gate_config = cia_gate_default_config();
static uint32_t gate_passes, gate_start;
static void board_loop(uint32_t gate_mode) {
    uint32_t idle_us, run_us;
    watch_limits(gate_mode, gate_mode == 1 || gate.open, 0, &idle_us, &run_us);
    board_watch(&board, idle_us, run_us);
    const uint32_t us = now_us - gate_start;
    if (us < CIA_GATE_WINDOW_US) {
        return;
    }
    cia_gate_step(&gate, &gate_config, passes - gate_passes, us);
    gate_passes = passes;
    gate_start = now_us;
}

// Runs loop() with PHI2 at `rate` until the gate is `open`; the time, at most 1 s.
static uint32_t gate_time(uint32_t rate, bool open) {
    phi2_rate = rate;
    const uint32_t t0 = now_us;
    while (now_us - t0 < 1000000 && gate.open != open) {
        board_loop(0);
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
    board_loop(0);
    check(now_us - t0 >= GATE_CHECK_US && !usb_en, "the watcher goes on", now_us - t0);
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

// ---- The start on the board -----------------------------------------------------

// The gate (#276) and the start of the host share the watcher: the gate opens
// only on windows of at most CIA_GATE_WINDOW_MAX_US, the start looks at PHI2
// for PHI2_LOOK_US.
static void test_start(void) {
    gate_passes = passes;
    gate_start = now_us;
    // Without PHI2 the 5 V rails may be off: no USB_EN. Nor with noise on it.
    // Neither with the gate forced open.
    static const uint32_t NOT_PHI2[] = {0, 3, 300, 5000, 100000};
    for (uint32_t mode = 0; mode < 2; mode++) {
        for (const uint32_t rate : NOT_PHI2) {
            phi2_rate = rate;
            for (const uint32_t t0 = now_us; now_us - t0 < 1000000;) {
                board_loop(mode);
                check(!usb_en && !usb_host_running() && !usb.initialised, "the host waits for PHI2", rate);
                check(!gate.open, "and so does the gate", rate);
            }
        }
    }
    const uint32_t opened = gate_time(985, true);
    check(gate.open && opened >= CIA_GATE_ON_MS * 1000 && opened < CIA_GATE_ON_MS * 1000 + 10000,
          "the gate opens after its time with PHI2", opened);
    const uint32_t t0 = now_us;
    while (now_us - t0 < 1000000 && !usb_host_running()) {
        board_loop(0);
    }
    // The window in which it looks at the rate may have begun without PHI2.
    check(opened + (now_us - t0) < 2 * PHI2_LOOK_US + 10000, "the host starts with PHI2", now_us - t0);
    check(usb_en && usb_host_running() && usb.initialised, "the port is on", 0);
    const uint32_t t1 = now_us;
    board_loop(0);
    check(now_us - t1 >= GATE_CHECK_US, "and the watcher returns only for the gate's check", now_us - t1);
    for (unsigned i = 0; i < 10; i++) {
        board_loop(0);
    }
    check(gate.open && gate.opens == 1 && !gate.closes, "the gate stays open", gate.closes);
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

    printf("usbhost: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
