// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the hook that serves CIA 1's USB host while PHI2 runs
// (firmware/cia/usb_host.cpp, #228), against a small model of TinyUSB's
// host stack: an attach raises an interrupt, and the enumeration then goes
// on in steps, some timed (no interrupt) and some that end in the
// controller's interrupt. The hook must take every step, wherever PHI2
// starts between them, and must stop asking when nothing goes on.

#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#include "sim.h"
#include "usb_host.h"
#include "cia_bus.h"

// ---- The model --------------------------------------------------------------

nvic_hw_t sim_nvic;
usb_hw_t sim_usb;
void (*volatile cia_bus_watch_hook)(void);
volatile uint32_t cia_bus_hook_us = 1000;

static uint32_t now_us;  // as the timer, wraps in the course of the test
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
} usb;

uint32_t time_us_32(void) { return now_us; }
void gpio_put(unsigned, bool) {}
void Print::printf(const char *, ...) {}
void Print::println(const char *) {}
bool tuh_hid_receive_report(uint8_t, uint8_t) { return true; }
uint8_t tuh_hid_interface_protocol(uint8_t, uint8_t) { return HID_ITF_PROTOCOL_KEYBOARD; }
uint8_t tuh_hid_get_protocol(uint8_t, uint8_t) { return HID_PROTOCOL_BOOT; }
// Weak in TinyUSB too.
__attribute__((weak)) void tuh_event_hook_cb(uint8_t, uint32_t, bool) {}

bool tusb_init(uint8_t, const tusb_rhport_init_t *) {
    usb.initialised = true;
    return true;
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
    if (sim_usb.ints) {
        sim_nvic.ispr[0] |= 1u << USBCTRL_IRQ;
    }
}

void hcd_int_handler(uint8_t, bool) {
    if (sim_usb.ints) {
        sim_usb.ints = 0;
        usb.event = true;
        tuh_event_hook_cb(0, 0, true);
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
    if (usb.timed && (int32_t)(now_us - usb.due) >= 0) {
        usb.timed = false;
        usb.step++;
        start_step();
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

// ---- Core 0 -------------------------------------------------------------------

static void attach(void) {
    usb.attached = true;
    sim_usb.ints |= 1;
}

// The bus stands still: the interrupt runs when it comes, and loop() calls
// usb_host_task() after each return of the watcher (at most 100 ms). The
// watcher calls the hook in between.
static void bus_idle(uint32_t us, bool loop_last) {
    const uint32_t end = now_us + us;
    while (now_us != end) {
        tick();
        controller();
        const bool irq = sim_nvic.ispr[0] != 0;
        if (irq) {
            hcd_int_handler(0, true);
            sim_nvic.ispr[0] = 0;
        }
        if (irq || ticks % 1000 == 0) {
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

int main(void) {
    // The cycle counter's registers (DEMCR, DWT), at their own addresses.
    void *const ppb = mmap((void *)0xE0000000u, 0x10000, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (ppb != (void *)0xE0000000u) {
        printf("usbhost: cannot map the core's registers at 0xE0000000\n");
        return 1;
    }

    usb_host_start();
    cia_bus_watch_hook = usb_host_hook;  // cia.ino calls it from its own hook
    check(usb.initialised && cia_bus_watch_hook, "the host starts", 0);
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

    printf("usbhost: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
