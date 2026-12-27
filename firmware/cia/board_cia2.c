// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 2 (U1601): VIC-II bank, serial bus and user port (#184). All port
// lines are open drain against pull-ups, except the three inputs of the
// serial bus driver U1602, where high pulls the bus line low. Main board
// README, "CIA 2, serial port and user port".

#include "board.h"

#if CIA_UNIT == 2

#include <string.h>

#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/sio.h"
#include "pico.h"

#include "cia_bank.pio.h"

// The hooks run in the bus loop on every cycle that needs them: as fast as
// the library (the sketch is built with -Os).
#pragma GCC optimize("O3")

const char board_name[] = "cia2";
const unsigned board_heartbeat_gpio = 47;  // also in board.heartbeat_hi

// D0 to D7, CNT, SP, ~PC, PA2, ~VA14, ~VA15, ~NMI, PB0 to PB7, DATA and
// CLK in, and the inputs of the serial bus driver U1602 (GPIO36, GPIO38,
// GPIO39; R1610 to R1612 keep them low, the bus released, while undriven).
const uint32_t board_gate_lo = (0xFFu << CIA_GPIO_D0) | (1u << CIA_GPIO_CNT) | (1u << CIA_GPIO_SP) |
                               (0xFu << CIA2_GPIO_PC) | (1u << CIA_GPIO_IRQ) | (0x1Fu << CIA2_GPIO_PB0);
const uint32_t board_gate_hi = 0xFFu;  // PB5 to PB7, GPIO35 to GPIO39

// Open-drain lines in GPIO0 to GPIO31 and GPIO32 to GPIO47. The VIC-II bank
// (PA0, PA1) is the bank state machine's (below).
#define LO_PA (1u << CIA2_GPIO_PA2)
#define LO_PB (0x1Fu << CIA2_GPIO_PB0)
#define HI_PORTS 0x7u  // PB5 to PB7 on GPIO32 to GPIO34
#define HI_BUS_OUT ((1u << (CIA2_GPIO_ATN_OUT - 32)) | (1u << (CIA2_GPIO_CLK_OUT - 32)) | \
                    (1u << (CIA2_GPIO_DATA_OUT - 32)))

// The VIC-II bank: a state machine on PIO1 sets ~VA14 and ~VA15 when PHI2
// falls at the end of a write to PRA or DDRA (cia_bank.pio), from the table
// that port_a() keeps. outputs() only sets them after a reset.
#define BANK_PIO pio1
#define BANK_SM 0u
_Static_assert(CIA2_GPIO_VA15N == CIA2_GPIO_VA14N + 1, "~VA14, ~VA15 next to each other");

// The state machine's four words for each value of PRA and DDRA bits 0 and 1
// (index PRA + 4 * DDRA). Word n: the bank lines to pull low after a write
// of n (D1, D0) to PRA (bits 0, 1) or to DDRA (bits 2, 3). A DMA channel
// copies them, so that the bus loop only gives two addresses: writing them
// itself took it long enough to make CNT and SP late at 110 %.
static uint32_t bank_words[16][4] __attribute__((aligned(16)));
static volatile uint32_t *bank_dma_write, *bank_dma_trigger;

static void bank_init(void) {
    pio_claim_sm_mask(BANK_PIO, 1u << BANK_SM);
    // The access sampled when cia_cycle samples it (#247).
    static uint16_t ins[sizeof(cia_bank_program_instructions) / sizeof(uint16_t)];
    memcpy(ins, cia_bank_program_instructions, sizeof(ins));
    cia_bus_set_sample(ins, cia_bank_offset_pre, cia_bank_offset_pre2);
    pio_program_t prog = cia_bank_program;
    prog.instructions = ins;
    const uint off = pio_add_program(BANK_PIO, &prog);
    pio_sm_config c = cia_bank_program_get_default_config(off);
    sm_config_set_in_pin_base(&c, 0);
    sm_config_set_in_pin_count(&c, 27);
    sm_config_set_jmp_pin(&c, CIA_GPIO_PHI2);
    sm_config_set_out_pins(&c, CIA2_GPIO_VA14N, 2);
    sm_config_set_set_pins(&c, CIA2_GPIO_VA14N, 2);
    sm_config_set_out_shift(&c, true, false, 32);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(BANK_PIO, BANK_SM, off, &c);
    pio_sm_set_pins_with_mask(BANK_PIO, BANK_SM, 0, 3u << CIA2_GPIO_VA14N);  // open drain: low when driven
    pio_sm_set_pindirs_with_mask(BANK_PIO, BANK_SM, 0, 3u << CIA2_GPIO_VA14N);
    for (uint32_t i = 0; i < 16; i++) {
        const uint32_t pra = i & 3u, ddra = i >> 2;
        for (uint32_t n = 0; n < 4; n++) {
            bank_words[i][n] = (ddra & ~n & 3u) | ((n & ~pra & 3u) << 2);
        }
    }
    for (unsigned n = 0; n < 4; n++) {
        BANK_PIO->rxf_putget[BANK_SM][n] = bank_words[0][n];  // after a reset: PRA and DDRA 0
    }
    const uint ch = (uint)dma_claim_unused_channel(true);
    dma_channel_config d = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
    channel_config_set_read_increment(&d, true);
    channel_config_set_write_increment(&d, true);
    dma_channel_configure(ch, &d, &BANK_PIO->rxf_putget[BANK_SM][0], bank_words[0], 4, false);
    bank_dma_write = &dma_hw->ch[ch].write_addr;
    bank_dma_trigger = &dma_hw->ch[ch].al3_read_addr_trig;
    pio_gpio_init(BANK_PIO, CIA2_GPIO_VA14N);
    pio_gpio_init(BANK_PIO, CIA2_GPIO_VA15N);
    gpio_disable_pulls(CIA2_GPIO_VA14N);
    gpio_disable_pulls(CIA2_GPIO_VA15N);
    pio_sm_set_enabled(BANK_PIO, BANK_SM, true);
}

// The state machine's words for these PRA and DDRA: the DMA channel starts
// again at entry 0 (its count reloads with 4). And the lines as they are now:
// the same as the state machine set them, unless a write came before the
// words for it, which a 6510 cannot do (the exerciser's random accesses can).
static void __not_in_flash_func(port_a)(uint32_t pra, uint32_t ddra) {
    *bank_dma_write = (uint32_t)&BANK_PIO->rxf_putget[BANK_SM][0];
    *bank_dma_trigger = (uint32_t)bank_words[(pra & 3u) | ((ddra & 3u) << 2)];
    BANK_PIO->sm[BANK_SM].instr = pio_encode_set(pio_pindirs, ddra & ~pra & 3u);
}

void board_init(void) {
    // The serial bus driver's inputs first, low: the bus released (erratum
    // E9 can leave a pin near 2 V after a reset).
    const unsigned outs[] = {CIA2_GPIO_ATN_OUT, CIA2_GPIO_CLK_OUT, CIA2_GPIO_DATA_OUT};
    for (unsigned i = 0; i < 3; i++) {
        gpio_init(outs[i]);
        gpio_put(outs[i], false);
        gpio_set_dir(outs[i], GPIO_OUT);
    }
    const unsigned ins[] = {CIA2_GPIO_PC, CIA2_GPIO_PA2, CIA2_GPIO_DATA_IN, CIA2_GPIO_CLK_IN};
    for (unsigned i = 0; i < 4; i++) {
        gpio_init(ins[i]);
        gpio_disable_pulls(ins[i]);
        gpio_put(ins[i], false);  // open drain: the output enable pulls low
    }
    for (unsigned g = CIA2_GPIO_PB0; g < CIA2_GPIO_PB0 + 8; g++) {
        gpio_init(g);
        gpio_disable_pulls(g);
        gpio_put(g, false);
    }
    bank_init();
}

#define IN_MASK ((1u << CIA2_GPIO_VA14N) | (1u << CIA2_GPIO_VA15N) | (1u << CIA2_GPIO_PA2) | \
                 (0x1Fu << CIA2_GPIO_PB0))
#define IN_HI_MASK (0x7u | (1u << (CIA2_GPIO_CLK_IN - 32)) | (1u << (CIA2_GPIO_DATA_IN - 32)))

static void __not_in_flash_func(outputs)(uint32_t levels, uint32_t changed) {
    const uint32_t pa = levels & 0xFFu;
    const uint32_t pb = levels >> 8;

    // Open drain: pull low where the port drives 0. PA0, PA1 on GPIO16,
    // GPIO17, PA2 on GPIO15, PB0 to PB4 on GPIO27 to GPIO31, PB5 to PB7 on
    // GPIO32 to GPIO34.
    const uint32_t npa = ~pa, npb = ~pb;
    if (changed >> 8) {
        const uint32_t lo = (npb & 0x1Fu) << CIA2_GPIO_PB0;
        sio_hw->gpio_oe_clr = LO_PB & ~lo;
        sio_hw->gpio_oe_set = lo;
        const uint32_t hi = (npb >> 5) & HI_PORTS;
        sio_hw->gpio_hi_oe_clr = HI_PORTS & ~hi;
        sio_hw->gpio_hi_oe_set = hi;
    }
    if (changed == 0xFFFFu) {
        // After a reset (or at the start): the bank as the levels say. The
        // state machine sets it after every write.
        pio_sm_exec(BANK_PIO, BANK_SM, pio_encode_set(pio_pindirs, npa & 0x3u));
    }
    if (changed & 0xFFu) {
        const uint32_t lo = (npa & 0x4u) << (CIA2_GPIO_PA2 - 2);
        sio_hw->gpio_oe_clr = LO_PA & ~lo;
        sio_hw->gpio_oe_set = lo;
        // Serial bus through U1602 (inverting): a high PA3 to PA5 pulls ATN,
        // CLK, DATA low, and so does PA6 or PA7 as an output set to low.
        const uint32_t low67 = npa & 0xC0u;
        const uint32_t bus = (((pa >> 3) & 1u) << (CIA2_GPIO_ATN_OUT - 32)) |
                             ((((pa >> 4) | (low67 >> 6)) & 1u) << (CIA2_GPIO_CLK_OUT - 32)) |
                             ((((pa >> 5) | (low67 >> 7)) & 1u) << (CIA2_GPIO_DATA_OUT - 32));
        sio_hw->gpio_hi_clr = HI_BUS_OUT & ~bus;
        sio_hw->gpio_hi_set = bus;
    }
}

static uint32_t __not_in_flash_func(pins)(uint32_t in, uint32_t in_hi, uint32_t levels) {
    (void)levels;
    // PA3 to PA5 only drive U1602, so they read as the port drives them.
    return ((in >> CIA2_GPIO_VA14N) & 0x3u) | ((in >> (CIA2_GPIO_PA2 - 2)) & 0x4u) | 0x38u |
           (((in_hi >> (CIA2_GPIO_CLK_IN - 32)) & 1u) << 6) | (((in_hi >> (CIA2_GPIO_DATA_IN - 32)) & 1u) << 7) |
           (((in >> CIA2_GPIO_PB0) & 0x1Fu) << 8) | ((in_hi & 0x7u) << 13);
}

// PA6 and PA7 read CLK and DATA, whatever the port drives.
// PB6 and PB7 on GPIO33 and GPIO34.
_Static_assert(CIA2_GPIO_PB0 + 6 == 33, "PB6 on GPIO33");
const cia_board_t board = {.pins = pins,
                           .pins_levels = 0,
                           .outputs = outputs,
                           .lines = 0,
                           .refresh = 0,
                           .in_mask = IN_MASK,
                           .in_mask_hi = IN_HI_MASK,
                           .pins_only = 0xC0u,
                           .pc_mask = 1u << CIA2_GPIO_PC,
                           .timer_togl = &sio_hw->gpio_hi_oe_togl,
                           .timer_shift = 14 - (33 - 32),
                           .port_a = port_a,
                           .heartbeat_hi = 1u << (47 - 32)};

#endif
