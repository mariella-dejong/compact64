// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See drive_1541.h. Everything for core 1 runs from RAM: the flash may be busy
// with core 0, and a miss in its cache takes longer than a cycle of the drive.

#include "drive_1541.h"

#if SV_DRIVE

#include <Arduino.h>
#include <disk1541.h>

#include "drive_1541.pio.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/sync.h"
#include "pins.h"

static_assert(SV_PIN_SER_CLK == SV_PIN_SER_ATN + 1 && SV_PIN_SER_DATA == SV_PIN_SER_ATN + 2 &&
                  SV_PIN_SER_DATA_IN == SV_PIN_SER_CLK_IN + 1,
              "drive_1541.pio needs the pins in this order");

#define RING D1541_RING          // 256 samples; the DMA wants it aligned
#define BATCH 16u                // samples that the model looks up by itself
#define HISTORY (RING - D1541_RING_BACK - 4u)  // ... that the drive may be behind
#define SAMPLES 0x0FFFFF00u      // one round of the DMA: 268 s, whole rings

static const PIO pio = pio1;  // PIO0 has the edge counter, PIO2 the Datasette
static int gate_sm = -1, sample_sm = -1, dma = -1;
static uint8_t ring[RING] __attribute__((aligned(RING)));
static drive_1541_disk_t source;  // a copy, as the caller's may be in flash

static d1541_t model;
static disk1541_t deck;
static gcr_disk_t gcr_image;

static struct {
    uint32_t now;   // the cycle of the newest sample
    uint32_t left;  // the DMA's count at that time
    uint32_t slot;  // the place of cycle n in the ring is n + slot
    uint32_t since;  // the last cycle asked about: the model looks at later ones
    bool behind;
} bus;
static volatile uint32_t worst, late, worst_out, lost;

// ---- Core 0 ----

bool d41_init(const drive_1541_disk_t *disk) {
    source = *disk;
    gate_sm = pio_claim_unused_sm(pio, false);
    sample_sm = pio_claim_unused_sm(pio, false);
    dma = dma_claim_unused_channel(false);
    if (gate_sm < 0 || sample_sm < 0 || dma < 0 || !pio_can_add_program(pio, &d1541_gate_program)) {
        return false;
    }
    const uint gate = pio_add_program(pio, &d1541_gate_program);
    if (!pio_can_add_program(pio, &d1541_sample_program)) {
        return false;
    }
    const uint sample = pio_add_program(pio, &d1541_sample_program);

    pio_sm_config c = d1541_gate_program_get_default_config(gate);
    sm_config_set_in_pin_base(&c, SV_PIN_SER_ATN);
    sm_config_set_out_pins(&c, SV_PIN_SER_CLK_IN, 2);
    pio_sm_init(pio, gate_sm, gate, &c);

    c = d1541_sample_program_get_default_config(sample);
    sm_config_set_in_pin_base(&c, SV_PIN_SER_ATN);
    sm_config_set_clkdiv_int_frac8(&c, clock_get_hz(clk_sys) / 1000000u, 0);
    pio_sm_init(pio, sample_sm, sample, &c);

    dma_channel_config d = dma_channel_get_default_config(dma);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_8);
    channel_config_set_read_increment(&d, false);
    channel_config_set_write_increment(&d, true);
    channel_config_set_ring(&d, true, __builtin_ctz(RING));
    channel_config_set_dreq(&d, pio_get_dreq(pio, sample_sm, false));
    channel_config_set_high_priority(&d, true);
    // It waits for the state machine, which d41_begin() starts.
    dma_channel_configure(dma, &d, ring, &pio->rxf[sample_sm], dma_encode_transfer_count_with_self_trigger(SAMPLES), true);
    bus.left = SAMPLES;
    return true;
}

d41_status_t d41_status(void) {
    d41_status_t s;
    s.cycles = model.now;
    s.worst = worst;
    s.late = late;
    s.worst_out = worst_out;
    s.lost = lost;
    s.pc = model.pc;
    s.half = (uint8_t)disk1541_half(&deck);
    s.motor = model.disk.motor;
    s.led = model.led;
    s.jam = model.jam;
    return s;
}

// ---- Core 1: the bus ----

// The cycle that the bus is in. Call it at least every 268 s.
static inline __attribute__((always_inline)) uint32_t look(void) {
    const uint32_t left = dma_hw->ch[dma].transfer_count & 0x0FFFFFFFu;  // the mode is above
    uint32_t n = bus.left - left;
    if (left > bus.left) {
        n += SAMPLES;
    }
    bus.left = left;
    return bus.now += n;
}

// d1541_hooks_t.sync. The model reads the ring by itself up to model.seen, so this
// is called for each cycle only while the drive is not behind.
static uint8_t __not_in_flash_func(bus_sync)(void *ctx, uint32_t cycle) {
    (void)ctx;
    uint32_t now = look();
    while ((int32_t)(cycle - now) > 0) {
        now = look();
    }
    const uint32_t ago = now - cycle;
    if ((int32_t)(now - bus.since) > (int32_t)HISTORY) {
        lost = lost + 1;  // the DMA may have been faster than a look since the last call
    }
    bus.since = cycle;
    model.seen = ago > BATCH ? cycle + BATCH : now - (ago != 0);
    if (ago == 0) {
        // The DMA counts when it begins with a sample. A few clocks later it is there.
        busy_wait_at_least_cycles(12);
    } else if (ago > D41_LATE_US) {
        late = late + !bus.behind;
        bus.behind = true;
        if (ago > worst) {
            worst = ago;
        }
        return (uint8_t)~ring[(cycle + bus.slot) % RING] & 7u;
    } else if (ago > worst) {
        worst = ago;
    }
    bus.behind = false;
    // Bit 0 ATN, 1 CLK, 2 DATA: D1541_ATN, D1541_CLK and D1541_DATA, 1 for low.
    return (uint8_t)~ring[(cycle + bus.slot) % RING] & 7u;
}
static_assert(D1541_ATN == 1 && D1541_CLK == 2 && D1541_DATA == 4, "the bits of a sample");

// The outputs while ATN is low and while it is high: bit 0 pulls CLK, bit 1 DATA.
static inline __attribute__((always_inline)) void set_outputs(uint32_t atn_low, uint32_t atn_high) {
    pio->rxf_putget[gate_sm][0] = atn_low;
    pio->rxf_putget[gate_sm][1] = atn_high;
}

static inline __attribute__((always_inline)) uint32_t pulls(uint8_t out, uint8_t lines) {
    return (uint32_t)d1541_pulls(out, lines) >> 1;
}
static_assert(D1541_OUT_CLK == 2 && D1541_OUT_DATA == 4, "the bits of the outputs");

// d1541_hooks_t.pull: from `cycle` on, which begins with the sample of the one before.
static void __not_in_flash_func(bus_pull)(void *ctx, uint32_t cycle, uint8_t out) {
    (void)ctx;
    uint32_t now = look();
    while ((int32_t)(cycle - 1u - now) > 0) {
        now = look();
    }
    set_outputs(pulls(out, D1541_ATN), pulls(out, 0));
    if (now - (cycle - 1u) > worst_out) {
        worst_out = now - (cycle - 1u);
    }
}

static void __not_in_flash_func(move_disk)(void *ctx, d1541_disk_t *d) {
    (void)ctx;
    disk1541_move(&deck, d);
}

// ---- Core 1: the drive ----

void d41_begin(const uint8_t *rom) {
    static const d1541_hooks_t hooks = {bus_sync, bus_pull, move_disk, nullptr};
    d1541_init(&model, rom, 8, &hooks);
    disk1541_init(&deck);
    worst = late = worst_out = lost = 0;
    set_outputs(0, 0);
    // Outputs, low, before the pins change from the SIO, which also has them low: no
    // moment with a floating or a high level (erratum E9).
    const uint32_t pins = 3u << SV_PIN_SER_CLK_IN;
    pio_sm_set_pins_with_mask(pio, gate_sm, 0, pins);
    pio_sm_set_pindirs_with_mask(pio, gate_sm, pins, pins);
    pio_sm_set_enabled(pio, gate_sm, true);
    pio_sm_set_enabled(pio, sample_sm, true);
    pio_gpio_init(pio, SV_PIN_SER_CLK_IN);
    pio_gpio_init(pio, SV_PIN_SER_DATA_IN);
    d41_resume(0);
}

void d41_end(void) {
    d41_stop(false);
    gpio_set_function(SV_PIN_SER_CLK_IN, GPIO_FUNC_SIO);  // outputs, low, as loop1() left them
    gpio_set_function(SV_PIN_SER_DATA_IN, GPIO_FUNC_SIO);
    pio_sm_set_enabled(pio, gate_sm, false);
    pio_sm_set_enabled(pio, sample_sm, false);
    gcr_set_disk(&deck.gcr, nullptr, deck.now);  // core 0 may have it back
}

void __not_in_flash_func(d41_stop)(bool pull) { set_outputs(pull ? 3 : 0, pull ? 3 : 0); }

void __not_in_flash_func(d41_start)(uint8_t device) {
    d1541_set_device(&model, device);
    // That is in flash, which may take some microseconds.
    bus.since = look() + 30u;
    d1541_reset(&model, bus.since);
}

void __not_in_flash_func(d41_run)(void) {
    gcr_image.write_sector = source.is_protected(source.ctx) ? nullptr : source.write_sector;
    d1541_run(&model, model.now + D41_SLICE);
}

uint32_t __not_in_flash_func(d41_pause)(void) { return look(); }

void __not_in_flash_func(d41_resume)(uint32_t paused) {
    (void)look();
    bus.now = paused;
    bus.slot = (SAMPLES - bus.left - 1u) - paused;
    bus.since = paused;
    bus.behind = false;
    d1541_record(&model, ring, bus.slot, 0xFF);  // the pins are high for 1
}

void __not_in_flash_func(d41_insert)(bool in) {
    const uint8_t *const bam = in ? source.sector(source.ctx, 18, 0) : nullptr;
    if (bam) {
        gcr_image.ctx = source.ctx;
        gcr_image.sector = source.sector;
        gcr_image.write_sector = nullptr;  // see d41_run()
        gcr_image.error = source.error;
        gcr_image.id[0] = bam[0xA2];
        gcr_image.id[1] = bam[0xA3];
    }
    disk1541_set_disk(&deck, bam ? &gcr_image : nullptr);
    d1541_disk_changed(&model);
}

void __not_in_flash_func(d41_cover)(bool covered) {
    deck.covered = covered;
    d1541_disk_changed(&model);
}

bool __not_in_flash_func(d41_writing)(void) { return model.disk.writing; }

bool __not_in_flash_func(d41_motor)(void) { return model.disk.motor; }

bool __not_in_flash_func(d41_unsaved)(void) { return source.unsaved(source.ctx); }

#endif
