// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Stand-ins for the Pico SDK, the Arduino core and TinyUSB's host stack, as
// far as the files of firmware/cia that the tests build use them. usbhost.cpp and
// keyboard.cpp have the models behind them.

#ifndef USBHOST_SIM_H
#define USBHOST_SIM_H

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#define __scratch_y(group)
#define __not_in_flash_func(name) name
#define __force_inline inline __attribute__((always_inline))

// ---- Arduino ----------------------------------------------------------------

class Print {
public:
    void printf(const char *format, ...) __attribute__((format(printf, 2, 3)));
    void println(const char *text);
};

// ---- Pico SDK ---------------------------------------------------------------

#define USBCTRL_IRQ 14
#define USB_SIE_STATUS_SPEED_BITS 0x00000300u

struct nvic_hw_t {
    uint32_t ispr[2], icpr[2];
};
struct usb_hw_t {
    uint32_t ints, sie_status;
};
extern nvic_hw_t sim_nvic;
extern usb_hw_t sim_usb;
#define nvic_hw (&sim_nvic)
#define usb_hw (&sim_usb)

uint32_t time_us_32(void);
void gpio_put(unsigned gpio, bool value);
#define GPIO_OUT true
inline void gpio_init(unsigned) {}
inline void gpio_set_dir(unsigned, bool) {}
inline void gpio_disable_pulls(unsigned) {}
void panic(const char *text) __attribute__((noreturn));
uint32_t save_and_disable_interrupts(void);
void restore_interrupts(uint32_t status);

// SIO, as far as board_restore.c uses it: a write to an output enable
// register takes effect at once, in the model.
void sim_oe(uint32_t pins, bool on);
void sim_oe_hi(uint32_t pins, bool on);
uint32_t sim_in(void);
struct sio_hw_t {
    struct {
        operator uint32_t() const { return sim_in(); }
    } gpio_in;
    struct {
        void operator=(uint32_t pins) { sim_oe(pins, true); }
    } gpio_oe_set;
    struct {
        void operator=(uint32_t pins) { sim_oe(pins, false); }
    } gpio_oe_clr;
    // GPIO32 up (board_cia1.c).
    struct {
        void operator=(uint32_t pins) { sim_oe_hi(pins, true); }
    } gpio_hi_oe_set;
    struct {
        void operator=(uint32_t pins) { sim_oe_hi(pins, false); }
    } gpio_hi_oe_clr;
};
extern sio_hw_t sim_sio;
#define sio_hw (&sim_sio)

// ---- TinyUSB ----------------------------------------------------------------

#define TUSB_ROLE_HOST 2
#define TUSB_SPEED_FULL 0
struct tusb_rhport_init_t {
    int role, speed;
};
bool tusb_init(uint8_t rhport, const tusb_rhport_init_t *init);
void hcd_int_handler(uint8_t rhport, bool in_isr);
bool tuh_task_event_ready(void);
void tuh_task_ext(uint32_t timeout_ms, bool in_isr);
void tuh_event_hook_cb(uint8_t rhport, uint32_t eventid, bool in_isr);
bool tuh_hid_receive_report(uint8_t dev_addr, uint8_t instance);
#define CFG_TUH_HID 12
#define HID_ITF_PROTOCOL_KEYBOARD 1
#define HID_PROTOCOL_BOOT 0
uint8_t tuh_hid_interface_protocol(uint8_t dev_addr, uint8_t instance);
uint8_t tuh_hid_get_protocol(uint8_t dev_addr, uint8_t instance);
void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *desc_report, uint16_t desc_len);
void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance);
void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report, uint16_t len);

#endif
