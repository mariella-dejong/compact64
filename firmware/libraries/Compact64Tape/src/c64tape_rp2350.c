// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual Datasette's hardware on the supervisor (#101). See c64tape_rp2350.h.

#if defined(ARDUINO_ARCH_RP2040) || defined(PICO_PLATFORM)

#include "c64tape_rp2350.h"

#include "c64tape.pio.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/sync.h"

static uint32_t ring[C64TAPE_RP2350_RING_WORDS] __attribute__((aligned(C64TAPE_RP2350_RING_WORDS * 4u)));
static c64tape_mark_t marks[C64TAPE_RP2350_RING_WORDS / 2u];

static struct {
    c64tape_rp2350_config_t cfg;
    PIO pio;
    uint sm, offset;
    int dma;
    uint32_t spinup_steps;
    volatile uint32_t written;  // words the deck has written since start
    volatile uint32_t given;    // words handed to the DMA since start
    volatile bool running;
    uint32_t stopped_played;
    spin_lock_t *lock;          // between the DMA interrupt and the deck, on either core
} hw;

uint32_t *c64tape_rp2350_ring(void) {
    return ring;
}

c64tape_mark_t *c64tape_rp2350_marks(void) {
    return marks;
}

uint32_t c64tape_rp2350_pio_hz(void) {
    return clock_get_hz(clk_sys);
}

void c64tape_rp2350_default_config(c64tape_rp2350_config_t *cfg) {
    cfg->pio = 2;
    cfg->sm = -1;
    cfg->dma = -1;
    cfg->dma_irq = 1;
    cfg->spinup_ms = C64TAPE_SPINUP_MS;
    cfg->pin_rd = C64TAPE_PIN_RD;
    cfg->pin_sense = C64TAPE_PIN_SENSE;
    cfg->pin_motor = C64TAPE_PIN_MOTOR;
}

// Hands the words written since to the DMA, if it is idle. With hw.lock
// held: the DMA interrupt may run on the other core than the deck.
static void give(void) {
    if (!hw.running || dma_channel_is_busy((uint)hw.dma)) {
        return;
    }
    const uint32_t n = hw.written - hw.given;
    if (!n) {
        return;
    }
    // The read address carries on from the last transfer and wraps in the
    // ring by itself (ring mode).
    dma_channel_set_trans_count((uint)hw.dma, n, true);
    hw.given += n;
}

static void dma_irq(void) {
    if (!dma_irqn_get_channel_status(hw.cfg.dma_irq, (uint)hw.dma)) {
        return;  // another channel's interrupt (shared handler)
    }
    dma_irqn_acknowledge_channel(hw.cfg.dma_irq, (uint)hw.dma);
    // Nothing new: the state machine plays what is in its FIFO, then waits
    // at its first pull with the line released, until port_written().
    const uint32_t irq = spin_lock_blocking(hw.lock);
    give();
    spin_unlock(hw.lock, irq);
}

// Words the state machine has taken: given to the DMA, less what the DMA
// has not moved yet and what is still in the FIFO.
static uint32_t taken(void) {
    const uint32_t left = dma_channel_hw_addr((uint)hw.dma)->transfer_count & 0x0fffffffu;
    return hw.given - left - pio_sm_get_tx_fifo_level(hw.pio, hw.sm);
}

static void release_rd(void) {
    pio_sm_set_pindirs_with_mask(hw.pio, hw.sm, 0, 1u << hw.cfg.pin_rd);
}

static void port_stop(void *ctx) {
    (void)ctx;
    const uint32_t irq = spin_lock_blocking(hw.lock);
    if (hw.running) {
        pio_sm_set_enabled(hw.pio, hw.sm, false);
        hw.stopped_played = taken();
    }
    hw.running = false;
    dma_irqn_set_channel_enabled(hw.cfg.dma_irq, (uint)hw.dma, false);
    dma_channel_abort((uint)hw.dma);
    dma_irqn_acknowledge_channel(hw.cfg.dma_irq, (uint)hw.dma);
    dma_irqn_set_channel_enabled(hw.cfg.dma_irq, (uint)hw.dma, true);
    pio_sm_clear_fifos(hw.pio, hw.sm);
    pio_sm_restart(hw.pio, hw.sm);
    release_rd();
    pio_sm_exec(hw.pio, hw.sm, pio_encode_jmp(hw.offset));
    spin_unlock(hw.lock, irq);
}

static void port_start(void *ctx) {
    port_stop(ctx);
    // Y: the spin-up, in steps of two cycles.
    pio_sm_put(hw.pio, hw.sm, hw.spinup_steps);
    pio_sm_exec(hw.pio, hw.sm, pio_encode_pull(false, true));
    pio_sm_exec(hw.pio, hw.sm, pio_encode_mov(pio_y, pio_osr));
    pio_sm_exec(hw.pio, hw.sm, pio_encode_jmp(hw.offset));
    dma_channel_set_read_addr((uint)hw.dma, ring, false);
    hw.written = 0;
    hw.given = 0;
    hw.stopped_played = 0;
    hw.running = true;
    pio_sm_set_enabled(hw.pio, hw.sm, true);
}

static void port_written(void *ctx, uint32_t words) {
    (void)ctx;
    __dmb();  // the words are in RAM before the DMA may read them
    const uint32_t irq = spin_lock_blocking(hw.lock);
    hw.written = words;
    give();
    spin_unlock(hw.lock, irq);
}

static uint32_t port_given(void *ctx) {
    (void)ctx;
    return hw.given;
}

static uint32_t port_played(void *ctx) {
    (void)ctx;
    if (!hw.running) {
        return hw.stopped_played;
    }
    const uint32_t irq = spin_lock_blocking(hw.lock);
    const uint32_t n = taken();
    spin_unlock(hw.lock, irq);
    return n;
}

static bool port_idle(void *ctx) {
    (void)ctx;
    if (!hw.running) {
        return true;
    }
    // Everything handed over and moved, the FIFO empty, and the program
    // waiting at its first pull (after the last rising edge).
    return hw.written == hw.given && !dma_channel_is_busy((uint)hw.dma) && pio_sm_is_tx_fifo_empty(hw.pio, hw.sm) &&
           pio_sm_get_pc(hw.pio, hw.sm) == hw.offset;
}

static bool port_sense_low(void *ctx) {
    (void)ctx;
    return !gpio_get(hw.cfg.pin_sense);
}

static void port_sense_drive(void *ctx, bool low) {
    (void)ctx;
    gpio_set_dir(hw.cfg.pin_sense, low);  // output latch is 0: output = low, input = released
}

static bool port_motor_on(void *ctx) {
    (void)ctx;
    return !gpio_get(hw.cfg.pin_motor);
}

bool c64tape_rp2350_init(const c64tape_rp2350_config_t *cfg, c64tape_port_t *port) {
    hw.cfg = *cfg;
    if (cfg->pio > 2 || cfg->dma_irq > 1) {
        return false;
    }
    hw.pio = pio_get_instance(cfg->pio);
    if (!pio_can_add_program(hw.pio, &c64tape_program)) {
        return false;
    }
    int sm = cfg->sm;
    if (sm < 0) {
        sm = pio_claim_unused_sm(hw.pio, false);
        if (sm < 0) {
            return false;
        }
    } else {
        pio_sm_claim(hw.pio, (uint)sm);
    }
    int ch = cfg->dma;
    if (ch < 0) {
        ch = dma_claim_unused_channel(false);
        if (ch < 0) {
            pio_sm_unclaim(hw.pio, (uint)sm);
            return false;
        }
    } else {
        dma_channel_claim((uint)ch);
    }
    const int lock = spin_lock_claim_unused(false);
    if (lock < 0) {
        dma_channel_unclaim((uint)ch);
        pio_sm_unclaim(hw.pio, (uint)sm);
        return false;
    }
    hw.lock = spin_lock_init((uint)lock);
    hw.sm = (uint)sm;
    hw.dma = ch;
    hw.offset = pio_add_program(hw.pio, &c64tape_program);

    // CASS_SENSE: SIO, output latch 0, input = released.
    gpio_init(cfg->pin_sense);
    gpio_disable_pulls(cfg->pin_sense);
    gpio_put(cfg->pin_sense, 0);
    gpio_set_dir(cfg->pin_sense, false);
    // CASS_MOTOR: an input that the state machine reads.
    gpio_init(cfg->pin_motor);
    gpio_disable_pulls(cfg->pin_motor);
    gpio_set_dir(cfg->pin_motor, false);
    gpio_set_input_enabled(cfg->pin_motor, true);
    // CASS_RD: the state machine's side-set pin, latch 0, released.
    gpio_disable_pulls(cfg->pin_rd);
    pio_sm_set_pins_with_mask(hw.pio, hw.sm, 0, 1u << cfg->pin_rd);
    pio_sm_set_pindirs_with_mask(hw.pio, hw.sm, 0, 1u << cfg->pin_rd);
    pio_gpio_init(hw.pio, cfg->pin_rd);

    pio_sm_config c = c64tape_program_get_default_config(hw.offset);
    sm_config_set_sideset_pins(&c, cfg->pin_rd);
    sm_config_set_jmp_pin(&c, cfg->pin_motor);
    sm_config_set_in_pins(&c, cfg->pin_motor);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv_int_frac(&c, 1, 0);
    pio_sm_init(hw.pio, hw.sm, hw.offset, &c);
    release_rd();

    const uint64_t steps = (uint64_t)cfg->spinup_ms * clock_get_hz(clk_sys) / 1000u / C64TAPE_PIO_STEP;
    hw.spinup_steps = steps > 0xffffffffu ? 0xffffffffu : (uint32_t)steps;

    dma_channel_config d = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
    channel_config_set_read_increment(&d, true);
    channel_config_set_write_increment(&d, false);
    channel_config_set_ring(&d, false, C64TAPE_RP2350_RING_LOG2 + 2u);  // bytes
    channel_config_set_dreq(&d, pio_get_dreq(hw.pio, hw.sm, true));
    dma_channel_configure((uint)ch, &d, &hw.pio->txf[hw.sm], ring, 0, false);

    const uint irq = cfg->dma_irq ? DMA_IRQ_1 : DMA_IRQ_0;
    irq_add_shared_handler(irq, dma_irq, PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    dma_irqn_set_channel_enabled(cfg->dma_irq, (uint)ch, true);
    irq_set_enabled(irq, true);

    port->ctx = NULL;
    port->start = port_start;
    port->stop = port_stop;
    port->written = port_written;
    port->played = port_played;
    port->idle = port_idle;
    port->sense_low = port_sense_low;
    port->sense_drive = port_sense_drive;
    port->motor_on = port_motor_on;
    port->given = port_given;
    return true;
}

#endif
