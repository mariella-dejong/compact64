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
// watcher. TinyUSB itself runs from flash.

#include "usb_host.h"

#if CIA_USB_HOST

#include "tinyusb.h"  // Adafruit_TinyUSB.h without its header warnings
#include <string.h>

#include <Compact64Keys.h>

#include "board.h"
#include "c64cia_pins.h"
#include "cia_bus.h"
#include "launch_hotkey.h"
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
// between them) that raise no interrupt. The same goes for work that began
// while the bus stood still, when the interrupt and usb_host_task() run on
// their own: PHI2 may start before a timed step is due, or before the task
// took an event. So every event the stack queues, and every run of its task,
// asks for the hook too (handed_over).
#define BUSY_US 1000000u

typedef struct {
    uint32_t calls;      // hook calls
    uint32_t ints;       // ... that found the controller's interrupt set
    uint32_t tasks;      // ... that ran TinyUSB's task
    uint32_t work;       // ... that did either
    uint32_t work_max;   // the longest of those, in clocks
    uint32_t work_sum;   // all of them, in clocks
    uint32_t loads;      // stand-in loads (usb_host_load())
    uint32_t mounts, umounts, reports;
    uint32_t hotkeys;    // presses of the launcher hotkey (launch_hotkey.h)
    uint8_t last[8];     // the last report
    uint8_t last_len;
} usb_stats_t;

static usb_stats_t __scratch_y("usb_host_data") st;
static volatile bool __scratch_y("usb_host_data") running;
static bool __scratch_y("usb_host_data") busy;  // the stack may have work without an interrupt
static uint32_t __scratch_y("usb_host_data") busy_until;
static bool __scratch_y("usb_host_data") handed_over;  // with busy: BUSY_US counts from the next hook call
static uint32_t __scratch_y("usb_host_data") load_clocks, load_every, load_n;
static launch_hotkeys_t hotkeys;  // one state for each HID instance
static_assert(CFG_TUH_HID <= LAUNCH_HOTKEY_INSTANCES, "launch_hotkey.h has too few instances");
static c64keys_t keys[CFG_TUH_HID];  // the same for the C64's keys: only RESTORE is used yet

// The quick path looks only at the NVIC's pending bit of the controller's
// interrupt, which is set while PRIMASK holds it off too, and is in the
// core: a read of usb_hw->ints, across to the USB clock, and of the timer
// made the watcher's longest absence 135 clocks instead of 72.
#define USB_IRQ_BIT (1u << (USBCTRL_IRQ % 32))

void __attribute__((noinline, section(".scratch_y.usb_hook"))) usb_host_hook(void) {
    st.calls++;
    const bool irq = nvic_hw->ispr[USBCTRL_IRQ / 32] & USB_IRQ_BIT;
    if (running && (irq || busy)) {
        const uint32_t c0 = DWT_CYCCNT;
        const uint32_t now = time_us_32();
        bool work = false;
        if (irq) {
            if (usb_hw->ints) {
                st.ints++;
                hcd_int_handler(0, true);
                work = true;
            }
            nvic_hw->icpr[USBCTRL_IRQ / 32] = USB_IRQ_BIT;  // set again if the controller still has more
            busy = true;
            busy_until = now + BUSY_US;
        }
        if (busy) {
            if (handed_over) {
                handed_over = false;
                busy_until = now + BUSY_US;
            }
            if (tuh_task_event_ready()) {
                st.tasks++;
                tuh_task_ext(0, false);
                busy_until = now + BUSY_US;
                work = true;
            } else if ((int32_t)(busy_until - now) <= 0) {
                busy = false;  // only with nothing due, however late this call is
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
    if (load_clocks && ++load_n >= load_every) {
        load_n = 0;
        st.loads++;
        const uint32_t c1 = DWT_CYCCNT;
        while (DWT_CYCCNT - c1 < load_clocks) {
        }
    }
}

// The stack has work, or will have within BUSY_US.
static void hand_over(void) {
    const uint32_t irqs = save_and_disable_interrupts();
    handed_over = true;
    busy = true;
    restore_interrupts(irqs);
}

// TinyUSB: an event went into its queue, from the interrupt or the hook.
void tuh_event_hook_cb(uint8_t rhport, uint32_t eventid, bool in_isr) {
    (void)rhport;
    (void)eventid;
    (void)in_isr;
    hand_over();
}

static void hook_on(void) {
    DEMCR |= 1u << 24;  // TRCENA: core 0's cycle counter
    DWT_CTRL |= 1u;     // CYCCNTENA
}

void usb_host_start(void) {
    if (running) {
        return;
    }
    gpio_put(CIA1_GPIO_USB_EN, true);  // keyboard port power on (U1502)
    const tusb_rhport_init_t rh_init = {.role = TUSB_ROLE_HOST, .speed = TUSB_SPEED_FULL};
    tusb_init(0, &rh_init);
    hand_over();
    running = true;
    hook_on();
}

bool usb_host_running(void) {
    return running;
}

void usb_host_task(void) {
    // The watcher has returned, perhaps in the middle of RESTORE's pulse
    // (#92). What follows, here and in loop(), can take long.
    board_restore_finish();
    if (running && tuh_task_event_ready()) {
        tuh_task_ext(0, false);
        hand_over();  // it may have left a timed step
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

void usb_host_time_stack(uint32_t out[6]) {
    DEMCR |= 1u << 24;
    DWT_CTRL |= 1u;
    if (!running) {
        memset(out, 0, 6 * sizeof(uint32_t));
        return;
    }
    // Each twice: the first call after the console's code may miss in the
    // flash cache, the second runs from it. The interrupt handler finds
    // nothing to do here.
    const uint32_t irqs = save_and_disable_interrupts();
    for (unsigned i = 0; i < 2; i++) {
        uint32_t c0 = DWT_CYCCNT;
        (void)tuh_task_event_ready();
        out[i] = DWT_CYCCNT - c0;
        c0 = DWT_CYCCNT;
        tuh_task_ext(0, false);
        out[2 + i] = DWT_CYCCNT - c0;
        c0 = DWT_CYCCNT;
        hcd_int_handler(0, true);
        out[4 + i] = DWT_CYCCNT - c0;
    }
    restore_interrupts(irqs);
}

void usb_host_report(Print &out) {
    const uint32_t irqs = save_and_disable_interrupts();
    const usb_stats_t s = st;
    restore_interrupts(irqs);
    out.printf("usb host=%s poll_us=%lu calls=%lu ints=%lu tasks=%lu work=%lu work_max=%lu work_sum=%lu "
               "load=%lu every=%lu loads=%lu connected=%u mounts=%lu umounts=%lu reports=%lu hotkeys=%lu "
               "restores=%lu restore_blocked=%lu restore_max_us=%lu last=",
               running ? "on" : "off", (unsigned long)cia_bus_hook_us, (unsigned long)s.calls,
               (unsigned long)s.ints, (unsigned long)s.tasks, (unsigned long)s.work, (unsigned long)s.work_max,
               (unsigned long)s.work_sum, (unsigned long)load_clocks, (unsigned long)load_every,
               (unsigned long)s.loads, running && (usb_hw->sie_status & USB_SIE_STATUS_SPEED_BITS) ? 1u : 0u,
               (unsigned long)s.mounts, (unsigned long)s.umounts, (unsigned long)s.reports,
               (unsigned long)s.hotkeys, (unsigned long)board_restore_data.pulses,
               (unsigned long)board_restore_data.blocked, (unsigned long)board_restore_data.longest);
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
// last one, and watch a keyboard's reports for the launcher hotkey, which
// goes to the supervisor through the link's EVENTS register, and for
// RESTORE (Page Up, Compact64Keys), once per press (#92). The matrix gets no
// keys from here yet (#12); when it does, RUN/STOP has to be in it before
// RESTORE's pulse (Compact64Keys, README.md). TinyUSB asks for the boot protocol
// (its default), so a keyboard's reports have the boot layout.
void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *desc_report, uint16_t desc_len) {
    (void)desc_report;
    (void)desc_len;
    st.mounts++;
    if (instance < CFG_TUH_HID) {
        c64keys_init(&keys[instance], C64KEYS_POSITIONAL);  // RESTORE is the same in both mappings
    }
    tuh_hid_receive_report(dev_addr, instance);
}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
    (void)dev_addr;
    launch_hotkeys_unplug(&hotkeys, instance);
    if (instance < CFG_TUH_HID) {
        c64keys_unplug(&keys[instance]);
    }
    st.umounts++;
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report, uint16_t len) {
    st.reports++;
    st.last_len = (uint8_t)(len < sizeof(st.last) ? len : sizeof(st.last));
    memcpy(st.last, report, st.last_len);
    if (tuh_hid_interface_protocol(dev_addr, instance) == HID_ITF_PROTOCOL_KEYBOARD &&
        tuh_hid_get_protocol(dev_addr, instance) == HID_PROTOCOL_BOOT) {
        if (launch_hotkeys_report(&hotkeys, instance, report, len)) {
            st.hotkeys++;
#if CIA_LINK
            link_set_event(LINK_EVENT_HOTKEY);
#endif
        }
        if (instance < CFG_TUH_HID && len >= 8) {
            c64keys_boot_report(&keys[instance], report);
            if (c64keys_take_restore(&keys[instance])) {
                board_restore_press();
            }
        }
    }
    tuh_hid_receive_report(dev_addr, instance);
}

#endif
