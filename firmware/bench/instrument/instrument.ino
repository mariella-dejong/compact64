// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bench instrument on a WeAct RP2350B board (#254): a frequency counter, a
// logic sampler and a slow ADC recorder, for the bring-up of the main board
// (#158) with an analog scope that cannot store. The host side is
// tools/instrument/instrument.py; README.md has the pins, the wiring and the
// commands.
//
// Core 0: USB serial commands and the output. Core 1: the measurements, one
// at a time, from RAM: run_count(), run_cap() and run_rec() are kept out of
// line (__no_inline_not_in_flash_func), so that GCC does not inline them
// into loop1(), which is in flash, and what they call in their loops is
// inline.

#include <Compact64Bus.h>
#include <stdarg.h>

#include "hardware/adc.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "instrument_core.h"

C64BUS_CORE_VOLTAGE()

// Pins (README.md).
#define INST_PIN_SYNC      24u  // high while the sampler captures (side-set)
#define INST_PIN_TEST      8u   // test output, PWM slice 4 A
#define INST_PIN_LED       25u
#define INST_SAMPLER_GPIO  26u  // sampler channels 0 to 15: GPIO26 to GPIO41
#define INST_ADC_GPIO      40u  // ADC channels 0 to 7: GPIO40 to GPIO47
static const uint8_t counter_pin[4] = {1, 3, 5, 7};  // PWM slices 0 to 3, channel B
#define TEST_SLICE    4u
#define FIRMWARE_VERSION 1

// One buffer for the sampler (32-bit words) and the recorder (16-bit
// samples): 320 KB.
#define BUF_WORDS (80u * 1024u)
static uint32_t buf[BUF_WORDS];

enum { JOB_NONE, JOB_COUNT, JOB_CAP, JOB_REC };
enum { TRIG_NONE, TRIG_RISE, TRIG_FALL, TRIG_HIGH, TRIG_LOW, TRIG_PATTERN, TRIG_GPIO_RISE, TRIG_GPIO_FALL };

static volatile int job = JOB_NONE;  // set by core 0, cleared by core 1 when done

static struct {
    uint32_t gate_us, mask;
    uint64_t counts[4];
    uint32_t measured_us;
} cnt;

static struct {
    uint32_t width, div, samples, trig, ch, pmask, pvalue, timeout_ms;
    uint32_t capture_us;  // the capture itself, added to the wait for the trigger
    uint32_t captured;  // samples
    bool timed_out, stalled;
} cap;

static struct {
    uint32_t nch, ch[3], div_8_8, frames, pre, trig, tchan, level, pin, timeout_ms;
    bool timed_out;  // no trigger within timeout_ms
    uint32_t out_first, out_frames, trigger_frame;  // frames; out_first is absolute
    bool triggered, overflow;
    uint32_t errors;
} rec;

static uint dma_ch;
static int pio_offset = -1;
static pio_program_t pio_prog;
static uint16_t pio_instr[4];

// All output goes through say(). SerialUSB::write() gives up when the host
// takes nothing for a second, and drops the rest of the buffer: a busy host
// then got half lines in a long list. say() sends the rest again as long as
// the port is open and the host takes something within SAY_TIMEOUT_MS; after
// that, the rest of this command's output is left out, and the host script
// misses the `end` line.
#define SAY_TIMEOUT_MS 20000u
static bool say_lost;  // set when the host is gone, cleared by each command

static void __attribute__((format(printf, 1, 2))) say(const char *format, ...) {
    char text[320];
    va_list ap;
    va_start(ap, format);
    const int n = vsnprintf(text, sizeof(text), format, ap);
    va_end(ap);
    size_t left = n < 0 ? 0 : (size_t)n < sizeof(text) ? (size_t)n : sizeof(text) - 1;
    const char *p = text;
    uint32_t last = millis();
    while (left && !say_lost) {
        const size_t sent = Serial.write((const uint8_t *)p, left);
        p += sent;
        left -= sent;
        if (sent) {
            last = millis();
        } else if (!Serial || millis() - last > SAY_TIMEOUT_MS) {
            say_lost = true;
        }
    }
}

// --- Output helpers: printf without 64-bit formats.

static void put_u64(char *out, uint64_t v) {
    char t[24];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n) {
        *out++ = t[--n];
    }
    *out = '\0';
}

static void put_milli(char *out, uint64_t milli) {
    put_u64(out, milli / 1000);
    char *e = out;
    while (*e) {
        e++;
    }
    const unsigned f = (unsigned)(milli % 1000);
    e[0] = '.';
    e[1] = (char)('0' + f / 100);
    e[2] = (char)('0' + f / 10 % 10);
    e[3] = (char)('0' + f % 10);
    e[4] = '\0';
}

// --- Argument parsing: key=value tokens after the command.

static char *args[16];
static int nargs;

static bool arg_str(const char *key, const char **value) {
    const size_t k = strlen(key);
    for (int i = 0; i < nargs; i++) {
        if (!strncmp(args[i], key, k) && args[i][k] == '=') {
            *value = args[i] + k + 1;
            return true;
        }
    }
    return false;
}

static uint32_t arg_u32(const char *key, uint32_t def) {
    const char *v;
    return arg_str(key, &v) ? (uint32_t)strtoul(v, nullptr, 0) : def;
}

static int arg_trig(uint32_t def) {
    static const char *const names[] = {"none", "rise", "fall", "high", "low", "pattern", "gpio_rise", "gpio_fall"};
    const char *v;
    if (!arg_str("trig", &v)) {
        return (int)def;
    }
    for (int i = 0; i < 8; i++) {
        if (!strcmp(v, names[i])) {
            return i;
        }
    }
    return -1;
}

// --- Core 1: counter.

static void __no_inline_not_in_flash_func(run_count)(void) {
    inst_counter_t c[4];
    uint32_t en = 0;
    for (uint i = 0; i < 4; i++) {
        if (cnt.mask & (1u << i)) {
            pwm_config pc = pwm_get_default_config();
            pwm_config_set_clkdiv_mode(&pc, PWM_DIV_B_RISING);
            pwm_config_set_clkdiv_int(&pc, 1);
            pwm_config_set_wrap(&pc, 0xFFFF);
            pwm_init(i, &pc, false);
            en |= 1u << i;
        }
        inst_counter_start(&c[i], 0);
    }
    const uint32_t irq = save_and_disable_interrupts();
    uint32_t t = timer_hw->timerawl;
    uint32_t t0;
    while ((t0 = timer_hw->timerawl) == t) {
    }
    pwm_hw->en = (pwm_hw->en & ~0xFu) | en;  // all counters start in one write
    for (;;) {
        for (uint i = 0; i < 4; i++) {
            inst_counter_update(&c[i], (uint16_t)pwm_hw->slice[i].ctr);
        }
        if (timer_hw->timerawl - t0 >= cnt.gate_us) {
            break;
        }
    }
    pwm_hw->en &= ~0xFu;
    const uint32_t t1 = timer_hw->timerawl;
    restore_interrupts(irq);
    for (uint i = 0; i < 4; i++) {
        inst_counter_update(&c[i], (uint16_t)pwm_hw->slice[i].ctr);
        cnt.counts[i] = (en & (1u << i)) ? c[i].total : 0;
    }
    cnt.measured_us = t1 - t0;
}

// --- Core 1: sampler.

static inline __attribute__((always_inline)) uint32_t sampler_pins(void) {
    const uint64_t v = ((uint64_t)sio_hw->gpio_hi_in << 32) | sio_hw->gpio_in;
    return (uint32_t)(v >> INST_SAMPLER_GPIO) & 0xFFFFu;
}

static void __no_inline_not_in_flash_func(run_cap)(void) {
    PIO pio = pio0;
    const uint sm = 0;
    if (pio_offset >= 0) {
        pio_remove_program(pio, &pio_prog, (uint)pio_offset);
    }
    // The recorder's adc_gpio_init() turns off the digital input of GPIO40
    // and GPIO41 (sampler inputs 14 and 15) if it used ADC 0 or 1.
    for (uint g = INST_SAMPLER_GPIO; g < INST_SAMPLER_GPIO + 16; g++) {
        gpio_set_input_enabled(g, true);
    }
    uint n = 0;
    const uint side0 = pio_encode_sideset(1, 0);
    switch (cap.trig) {
    case TRIG_RISE:
        pio_instr[n++] = (uint16_t)(pio_encode_wait_pin(false, cap.ch) | side0);
        pio_instr[n++] = (uint16_t)(pio_encode_wait_pin(true, cap.ch) | side0);
        break;
    case TRIG_FALL:
        pio_instr[n++] = (uint16_t)(pio_encode_wait_pin(true, cap.ch) | side0);
        pio_instr[n++] = (uint16_t)(pio_encode_wait_pin(false, cap.ch) | side0);
        break;
    case TRIG_HIGH:
        pio_instr[n++] = (uint16_t)(pio_encode_wait_pin(true, cap.ch) | side0);
        break;
    case TRIG_LOW:
        pio_instr[n++] = (uint16_t)(pio_encode_wait_pin(false, cap.ch) | side0);
        break;
    default:
        break;
    }
    const uint loop = n;
    pio_instr[n++] = (uint16_t)(pio_encode_in(pio_pins, cap.width) | pio_encode_sideset(1, 1));
    pio_prog.instructions = pio_instr;
    pio_prog.length = (uint8_t)n;
    pio_prog.origin = -1;
    pio_offset = pio_add_program(pio, &pio_prog);

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_in_pins(&c, INST_SAMPLER_GPIO);
    sm_config_set_in_shift(&c, true, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, INST_PIN_SYNC);
    sm_config_set_clkdiv_int_frac8(&c, cap.div, 0);
    sm_config_set_wrap(&c, (uint)pio_offset + loop, (uint)pio_offset + loop);
    pio_sm_init(pio, sm, (uint)pio_offset, &c);
    pio_sm_set_consecutive_pindirs(pio, sm, INST_PIN_SYNC, 1, true);
    pio->fdebug = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm);

    const uint32_t per_word = 32u / cap.width;
    const uint32_t words = (cap.samples + per_word - 1) / per_word;
    dma_channel_config d = dma_channel_get_default_config(dma_ch);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
    channel_config_set_read_increment(&d, false);
    channel_config_set_write_increment(&d, true);
    channel_config_set_dreq(&d, pio_get_dreq(pio, sm, false));
    channel_config_set_high_priority(&d, true);
    dma_channel_configure(dma_ch, &d, buf, &pio->rxf[sm], words, true);

    const uint32_t irq = save_and_disable_interrupts();
    const uint32_t t0 = timer_hw->timerawl;
    const uint32_t timeout_us = cap.timeout_ms * 1000u;
    const uint32_t stall_bit = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm);
    cap.timed_out = false;
    cap.stalled = false;
    if (cap.trig == TRIG_PATTERN) {
        while ((sampler_pins() & cap.pmask) != cap.pvalue) {
            if (timer_hw->timerawl - t0 >= timeout_us) {
                cap.timed_out = true;
                break;
            }
        }
    }
    if (!cap.timed_out) {
        pio_sm_set_enabled(pio, sm, true);
        // A stall counts only while the DMA still takes samples. Once it has
        // all of them, the state machine runs on until it is stopped below
        // and fills the FIFO in about 18 clocks at div 1 and 16 inputs: that
        // stall comes after the capture and loses nothing.
        const uint32_t limit_us = timeout_us + cap.capture_us;
        while (dma_channel_is_busy(dma_ch)) {
            if (pio->fdebug & stall_bit) {
                cap.stalled = true;
            }
            if (timer_hw->timerawl - t0 >= limit_us) {
                cap.timed_out = true;
                break;
            }
        }
    }
    restore_interrupts(irq);
    pio_sm_set_enabled(pio, sm, false);
    const uint32_t left = dma_channel_hw_addr(dma_ch)->transfer_count & 0x0FFFFFFFu;
    if (dma_channel_is_busy(dma_ch)) {
        dma_channel_abort(dma_ch);
    }
    const uint32_t got = (words - left) * per_word;
    cap.captured = got < cap.samples ? got : cap.samples;
    pio_sm_clear_fifos(pio, sm);
    pio_sm_restart(pio, sm);
    pio_sm_exec(pio, sm, pio_encode_nop() | pio_encode_sideset(1, 0));  // sync low
}

// --- Core 1: recorder.

static void __no_inline_not_in_flash_func(run_rec)(void) {
    uint16_t *ring = (uint16_t *)buf;
    const uint32_t nch = rec.nch;
    const uint32_t size = rec.frames * nch;
    uint32_t mask = 0;
    for (uint32_t k = 0; k < nch; k++) {
        adc_gpio_init(INST_ADC_GPIO + rec.ch[k]);
        mask |= 1u << rec.ch[k];
    }
    adc_run(false);
    adc_set_round_robin(0);
    adc_select_input(rec.ch[0]);  // the channels are in ascending order
    adc_set_round_robin(nch > 1 ? mask : 0);
    adc_fifo_setup(true, false, 1, true, false);
    adc_hw->div = rec.div_8_8;
    adc_fifo_drain();
    adc_hw->fcs |= ADC_FCS_OVER_BITS | ADC_FCS_UNDER_BITS;

    const uint32_t timeout_us = rec.timeout_ms * 1000u;
    const uint32_t post = rec.frames - rec.pre;
    uint32_t n = 0, frame = 0, slot = 0, pos = 0;
    const bool gpio_trig = rec.trig == TRIG_GPIO_RISE || rec.trig == TRIG_GPIO_FALL;
    const bool rising = rec.trig == TRIG_RISE || rec.trig == TRIG_GPIO_RISE;
    const uint16_t level = gpio_trig ? 1u : (uint16_t)rec.level;
    // A pin trigger on GPIO40 or GPIO41: an earlier recording on ADC 0 or 1
    // turned its digital input off (adc_gpio_init()).
    if (gpio_trig) {
        gpio_set_input_enabled(rec.pin, true);
    }
    // The pin in SIO's low or high input word (sampler inputs 0 to 5 are
    // GPIO26 to GPIO31, 6 to 15 are GPIO32 to GPIO41).
    const uint32_t pin_lo_bit = rec.pin < 32u ? 1u << rec.pin : 0u;
    const uint32_t pin_hi_bit = rec.pin >= 32u ? 1u << (rec.pin - 32u) : 0u;
    inst_trigger_t trig_state = {false, 0};
    rec.triggered = rec.trig == TRIG_NONE;
    rec.trigger_frame = 0;
    rec.errors = 0;
    rec.timed_out = false;

    // timeout_ms is the wait for the trigger. After it the recording ends by
    // itself, as the ADC runs on.
    const uint32_t irq = save_and_disable_interrupts();
    const uint32_t t0 = timer_hw->timerawl;
    adc_run(true);
    for (;;) {
        while (adc_fifo_is_empty()) {
            if (!rec.triggered && timer_hw->timerawl - t0 >= timeout_us) {
                rec.timed_out = true;
                break;
            }
        }
        if (rec.timed_out) {
            break;
        }
        uint16_t v = (uint16_t)adc_hw->fifo;
        if (v & 0x8000u) {
            rec.errors++;
        }
        v &= 0x0FFFu;
        ring[pos] = v;
        pos = pos + 1 == size ? 0 : pos + 1;
        n++;
        if (++slot < nch) {
            continue;
        }
        // A frame is complete.
        slot = 0;
        // The trigger looks at every frame, also before `pre`, so that it
        // always compares with the frame before; it fires from `pre` on.
        if (!rec.triggered) {
            uint16_t cur;
            if (gpio_trig) {
                cur = pin_lo_bit ? (sio_hw->gpio_in & pin_lo_bit) != 0 : (sio_hw->gpio_hi_in & pin_hi_bit) != 0;
            } else {
                cur = ring[(n - nch + rec.tchan) % size];
            }
            if (inst_trigger_step(&trig_state, cur, level, rising, frame >= rec.pre)) {
                rec.triggered = true;
                rec.trigger_frame = frame;
            }
        }
        frame++;
        if (rec.triggered && frame >= rec.trigger_frame + post) {
            break;
        }
    }
    adc_run(false);
    restore_interrupts(irq);
    rec.overflow = (adc_hw->fcs & ADC_FCS_OVER_BITS) != 0;
    adc_fifo_drain();
    // The ring holds the last `frames` frames (or fewer).
    rec.out_frames = frame < rec.frames ? frame : rec.frames;
    rec.out_first = frame - rec.out_frames;
    if (!rec.triggered) {
        rec.trigger_frame = frame;  // none: every index is negative
    }
}

void setup1() {
}

void loop1() {
    const int j = job;
    __dmb();  // the job's settings, written by core 0 before `job`
    if (j == JOB_COUNT) {
        run_count();
    } else if (j == JOB_CAP) {
        run_cap();
    } else if (j == JOB_REC) {
        run_rec();
    }
    if (j != JOB_NONE) {
        __dmb();
        job = JOB_NONE;
    }
}

// --- Core 0: commands.

static void run_job(int j) {
    __dmb();  // the job's settings before `job`, for core 1
    job = j;
    uint32_t last = millis();
    while (job != JOB_NONE) {
        if (millis() - last > 250) {
            last = millis();
            gpio_xor_mask(1u << INST_PIN_LED);
        }
    }
    __dmb();
}

static void cmd_info(void) {
    // The counter inputs' output enable, read back: `off` when the override
    // of setup() holds on all four.
    bool counter_off = true;
    for (uint i = 0; i < 4; i++) {
        const uint32_t ctrl = io_bank0_hw->io[counter_pin[i]].ctrl;
        counter_off = counter_off && (ctrl & IO_BANK0_GPIO0_CTRL_OEOVER_BITS) >> IO_BANK0_GPIO0_CTRL_OEOVER_LSB ==
                                         GPIO_OVERRIDE_LOW;
    }
    say("info firmware=instrument version=%d sys_hz=%lu counter=1,3,5,7 sampler=%u-%u adc=%u-%u "
                  "sync=%u test=%u buffer_words=%u counter_oe=%s\n",
                  FIRMWARE_VERSION, (unsigned long)rp2040.f_cpu(), INST_SAMPLER_GPIO, INST_SAMPLER_GPIO + 15, INST_ADC_GPIO,
                  INST_ADC_GPIO + 7, INST_PIN_SYNC, INST_PIN_TEST, BUF_WORDS,
                  counter_off ? "off" : "PWM");
}

static void cmd_count(void) {
    const uint32_t gate_ms = arg_u32("gate_ms", 1000);
    const uint32_t mask = arg_u32("mask", 0xF) & 0xFu;
    if (gate_ms < 1 || gate_ms > 60000 || !mask) {
        say("error count: gate_ms 1 to 60000, mask 1 to 0xf\n");
        return;
    }
    cnt.gate_us = gate_ms * 1000u;
    cnt.mask = mask;
    run_job(JOB_COUNT);
    char a[24], b[24];
    put_u64(a, cnt.measured_us);
    say("count gate_us=%s", a);
    for (uint i = 0; i < 4; i++) {
        if (mask & (1u << i)) {
            put_u64(a, cnt.counts[i]);
            put_milli(b, inst_hz_milli(cnt.counts[i], cnt.measured_us));
            say(" c%u=%s hz%u=%s", i, a, i, b);
        }
    }
    say("\n");
    // Ratios of the channels counted in the same gate.
    for (uint i = 0; i < 4; i++) {
        for (uint k = i + 1; k < 4; k++) {
            uint64_t whole;
            uint32_t nano;
            if ((mask & (1u << i)) && (mask & (1u << k)) && inst_ratio(cnt.counts[i], cnt.counts[k], &whole, &nano)) {
                put_u64(a, whole);
                say("ratio c%u/c%u=%s.%09lu\n", i, k, a, (unsigned long)nano);
            }
        }
    }
    say("end\n");
}

static void cmd_test(const char *arg) {
    if (!arg || !strcmp(arg, "off")) {
        pwm_set_enabled(TEST_SLICE, false);
        gpio_set_function(INST_PIN_TEST, GPIO_FUNC_SIO);
        gpio_set_dir(INST_PIN_TEST, GPIO_IN);
        say("test off\n");
        return;
    }
    uint32_t div, wrap;
    const uint64_t milli = inst_pwm_settings(rp2040.f_cpu(), strtoul(arg, nullptr, 0), &div, &wrap);
    if (!milli) {
        say("error test: frequency out of range\n");
        return;
    }
    pwm_set_enabled(TEST_SLICE, false);
    pwm_set_clkdiv_int_frac4(TEST_SLICE, (uint8_t)div, 0);
    pwm_set_wrap(TEST_SLICE, (uint16_t)wrap);
    pwm_set_chan_level(TEST_SLICE, PWM_CHAN_A, (uint16_t)((wrap + 1) / 2));
    pwm_set_counter(TEST_SLICE, 0);
    gpio_set_function(INST_PIN_TEST, GPIO_FUNC_PWM);
    pwm_set_enabled(TEST_SLICE, true);
    char a[24];
    put_milli(a, milli);
    say("test hz=%s div=%lu wrap=%lu\n", a, (unsigned long)div, (unsigned long)wrap);
}

static void emit_transition(void *ctx, size_t index, uint32_t value) {
    (void)ctx;
    say("t %lu %lx\n", (unsigned long)index, (unsigned long)value);
}

static void cmd_cap(void) {
    const int trig = arg_trig(TRIG_NONE);
    cap.width = arg_u32("width", 16);
    cap.div = arg_u32("div", 1);
    const uint32_t max_samples = BUF_WORDS * (32u / (cap.width == 8 ? 8u : 16u));
    cap.samples = arg_u32("samples", max_samples);
    cap.ch = arg_u32("ch", 0);
    cap.pmask = arg_u32("pmask", 0) & 0xFFFFu;
    cap.pvalue = arg_u32("pvalue", 0) & cap.pmask;
    cap.timeout_ms = arg_u32("timeout_ms", 1000);
    const uint32_t mask = arg_u32("mask", 0xFFFF);
    const uint32_t max_lines = arg_u32("max", 100000);
    if ((cap.width != 8 && cap.width != 16) || cap.div < 1 || cap.div > 65535 || cap.samples < 2 ||
        cap.samples > max_samples || cap.ch >= cap.width || trig < 0 || trig > TRIG_PATTERN ||
        cap.timeout_ms > 60000) {
        say("error cap: width 8|16 div 1..65535 samples 2..buffer ch <width "
                       "trig none|rise|fall|high|low|pattern timeout_ms <=60000\n");
        return;
    }
    cap.trig = (uint32_t)trig;
    // timeout_ms is the wait for the trigger; the capture itself comes on
    // top (71.6 s for the whole buffer at 8 inputs and div 65535).
    cap.capture_us = (uint32_t)((uint64_t)cap.samples * cap.div * 1000000ull / rp2040.f_cpu()) + 1000u;
    run_job(JOB_CAP);
    char a[24];
    put_milli(a, (uint64_t)rp2040.f_cpu() * 1000ull / cap.div);
    const uint32_t first = cap.captured ? inst_sample(buf, cap.width, 0) & mask : 0;
    say("cap width=%lu rate_hz=%s samples=%lu timeout=%d stall=%d first=%lx\n", (unsigned long)cap.width,
                  a, (unsigned long)cap.captured, cap.timed_out, cap.stalled, (unsigned long)first);
    const size_t found =
        inst_transitions(buf, cap.width, cap.captured, mask, emit_transition, nullptr, max_lines);
    say("end transitions=%lu truncated=%d\n", (unsigned long)found, found > max_lines);
}

static void cmd_rec(void) {
    const int trig = arg_trig(TRIG_NONE);
    const char *chs = "5,6,7";
    arg_str("ch", &chs);
    rec.nch = 0;
    int last = -1;
    bool ok = true;
    for (const char *p = chs; *p && ok;) {
        char *e;
        const long c = strtol(p, &e, 10);
        if (e == p || c < 0 || c > 7 || c <= last || rec.nch == 3) {
            ok = false;
            break;
        }
        rec.ch[rec.nch++] = (uint32_t)c;
        last = (int)c;
        p = *e == ',' ? e + 1 : e;
    }
    const uint32_t rate = arg_u32("rate", 500000);  // conversions per second, all channels
    uint32_t div = 0;
    const uint64_t rate_milli = inst_adc_divider(rate, &div);
    const uint32_t max_frames = rec.nch ? (2u * BUF_WORDS) / rec.nch : 0;
    rec.frames = arg_u32("frames", max_frames);
    rec.pre = arg_u32("pre", rec.frames / 10);
    rec.tchan = arg_u32("tchan", 0);
    rec.level = arg_u32("level", 2048);
    const uint32_t dch = arg_u32("dch", 0);  // gpio_rise, gpio_fall: a sampler input
    rec.pin = INST_SAMPLER_GPIO + dch;
    rec.timeout_ms = arg_u32("timeout_ms", 10000);
    const uint32_t every = arg_u32("every", 1);
    const bool gpio_trig = trig == TRIG_GPIO_RISE || trig == TRIG_GPIO_FALL;
    bool clash = false;  // sampler inputs 14 and 15 are ADC channels 0 and 1
    for (uint32_t k = 0; k < rec.nch; k++) {
        clash = clash || rec.pin == INST_ADC_GPIO + rec.ch[k];
    }
    if (!ok || !rec.nch || !rate_milli || rec.frames < 2 || rec.frames > max_frames || rec.pre >= rec.frames ||
        rec.tchan >= rec.nch || rec.level > 4095 || every < 1 || rec.timeout_ms > 600000 ||
        (trig != TRIG_NONE && trig != TRIG_RISE && trig != TRIG_FALL && !gpio_trig) || (gpio_trig && (dch > 15 || clash))) {
        say("error rec: ch up to 3 of 0..7 ascending, rate <=500000, frames 2..buffer, pre <frames, "
                       "trig none|rise|fall|gpio_rise|gpio_fall, tchan, level 0..4095, dch 0..15 not an ADC pin\n");
        return;
    }
    if (trig == TRIG_NONE) {
        rec.pre = 0;
    }
    rec.trig = (uint32_t)trig;
    rec.div_8_8 = div;
    run_job(JOB_REC);
    char a[24], b[24];
    put_milli(a, rate_milli);
    put_milli(b, rate_milli / rec.nch);
    say("rec ch=%s rate_hz=%s frame_hz=%s frames=%lu triggered=%d timeout=%d overflow=%d errors=%lu\n", chs, a, b,
                  (unsigned long)rec.out_frames, rec.triggered, rec.timed_out, rec.overflow, (unsigned long)rec.errors);
    const uint16_t *ring = (const uint16_t *)buf;
    const uint32_t size = rec.frames * rec.nch;
    for (uint32_t f = 0; f < rec.out_frames; f += every) {
        const uint32_t abs_frame = rec.out_first + f;
        const uint32_t base = (abs_frame * rec.nch) % size;
        say("a %ld", (long)abs_frame - (long)rec.trigger_frame);
        for (uint32_t k = 0; k < rec.nch; k++) {
            say(" %u", ring[(base + k) % size]);
        }
        say("\n");
    }
    say("end\n");
}

static void handle(char *line) {
    char *cmd = strtok(line, " \t");
    if (!cmd) {
        return;
    }
    say_lost = false;
    nargs = 0;
    char *t;
    while (nargs < 16 && (t = strtok(nullptr, " \t"))) {
        args[nargs++] = t;
    }
    if (!strcmp(cmd, "info")) {
        cmd_info();
    } else if (!strcmp(cmd, "count")) {
        cmd_count();
    } else if (!strcmp(cmd, "test")) {
        cmd_test(nargs ? args[0] : nullptr);
    } else if (!strcmp(cmd, "cap")) {
        cmd_cap();
    } else if (!strcmp(cmd, "rec")) {
        cmd_rec();
    } else {
        say("error commands: info count cap rec test (README.md)\n");
    }
}

void setup() {
    // Inputs without pulls (RP2350 erratum E9): the sampler, the counters.
    for (uint g = INST_SAMPLER_GPIO; g < INST_SAMPLER_GPIO + 16; g++) {
        gpio_init(g);
        gpio_disable_pulls(g);
    }
    for (uint i = 0; i < 4; i++) {
        gpio_init(counter_pin[i]);
        gpio_disable_pulls(counter_pin[i]);
        // Never driven. The override comes after gpio_set_function(), which
        // writes the whole CTRL register and so clears it. Without it, a slice
        // that has not counted yet drives its B pin low, against the signal.
        gpio_set_function(counter_pin[i], GPIO_FUNC_PWM);
        gpio_set_oeover(counter_pin[i], GPIO_OVERRIDE_LOW);
    }
    gpio_init(INST_PIN_TEST);
    gpio_disable_pulls(INST_PIN_TEST);
    gpio_init(INST_PIN_LED);
    gpio_set_dir(INST_PIN_LED, GPIO_OUT);
    adc_init();
    pio_set_gpio_base(pio0, 16);
    pio_claim_sm_mask(pio0, 1u);
    pio_gpio_init(pio0, INST_PIN_SYNC);
    dma_ch = (uint)dma_claim_unused_channel(true);
    Serial.begin(115200);
}

void loop() {
    static char line[160];
    static size_t len = 0;
    static uint32_t beat = 0;
    while (Serial.available()) {
        const int c = Serial.read();
        if (c == '\n' || c == '\r') {
            line[len] = '\0';
            if (len) {
                handle(line);
            }
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)c;
        }
    }
    if (millis() - beat >= 1000) {
        beat = millis();
        gpio_xor_mask(1u << INST_PIN_LED);
    }
}
