// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Functional model of the parts of an RP2350B that the bus firmware uses
// (#306): the GPIOs, the PIO blocks, which run the assembled PIO programs
// instruction by instruction, DMA, the SIO registers and FIFOs, the PWM edge
// counter, and two cores. The cores run the firmware's own functions,
// compiled for the host, as coroutines.
//
// Time works by settling, not by the clock. settle() is called after the
// levels on the pins have changed. It lets the state machines, DMA and both
// cores run until none of them does anything any more except look at the same
// pins again. So the model shows what the firmware does in each phase of the
// bus cycle, but not whether it does so in time.
//
// Written from the RP2350 datasheet; it contains no Pico SDK code.

#ifndef SYSTEM_RP2350_H
#define SYSTEM_RP2350_H

#include <setjmp.h>
#include <stdint.h>
#include <ucontext.h>

namespace rp {

struct Chip;
extern Chip *cur;  // the chip whose code runs now

// A register the firmware reads or writes. `raw` is what a write through a
// plain pointer leaves (the CIA firmware keeps pointers to toggle registers);
// Chip::take_plain_writes() picks those up.
struct Reg {
    volatile uint32_t raw;
    operator uint32_t() const;
    uint32_t operator=(uint32_t v);
    uint32_t operator=(const Reg &r) { return *this = (uint32_t)r; }
    volatile uint32_t *operator&() { return &raw; }
};

// The FIFOs' read registers. The sources drop a word with
// `(void)pio->rxf[n]` or `(void)sio_hw->fifo_rd`, which reads the register in
// C, but in C++ does nothing with a class such as Reg. So these give an
// object that reads the register at its end, if nothing else was done with it.
struct RxFifoRef {
    Reg &r;
    bool used = false;
    explicit RxFifoRef(Reg &reg) : r(reg) {}
    RxFifoRef(const RxFifoRef &) = delete;
    ~RxFifoRef() {
        if (!used) {
            (void)(uint32_t)r;
        }
    }
    operator uint32_t() {
        used = true;
        return (uint32_t)r;
    }
    volatile uint32_t *operator&() {
        used = true;
        return &r;
    }
};
struct RxFifoRegs {
    Reg reg[4];
    RxFifoRef operator[](unsigned n) { return RxFifoRef(reg[n]); }
};

struct SioRegs {
    Reg gpio_in, gpio_hi_in;
    Reg gpio_out, gpio_set, gpio_clr, gpio_togl, gpio_oe, gpio_oe_set, gpio_oe_clr, gpio_oe_togl;
    Reg gpio_hi_out, gpio_hi_set, gpio_hi_clr, gpio_hi_togl, gpio_hi_oe, gpio_hi_oe_set, gpio_hi_oe_clr,
        gpio_hi_oe_togl;
    Reg fifo_st, fifo_wr, fifo_rd;
    RxFifoRef pop() { return RxFifoRef(fifo_rd); }  // fifo_rd in the sources: sdk.h
};

struct PioSmRegs {
    Reg instr, execctrl, shiftctrl, pinctrl, addr;
};
struct PioRegs {
    Reg fstat, fdebug, flevel, irq, irq_force, input_sync_bypass;
    Reg txf[4];
    RxFifoRegs rxf;
    Reg rxf_putget[4][4];
    PioSmRegs sm[4];
};

struct DmaChRegs {
    Reg read_addr, write_addr, transfer_count, al3_read_addr_trig;
};
struct DmaRegs {
    DmaChRegs ch[16];
};

struct Regs {
    SioRegs sio;
    PioRegs pio[3];
    DmaRegs dma;
};

enum FifoJoin { JOIN_NONE = 0, JOIN_TX = 1, JOIN_RX = 2, JOIN_TXGET = 4, JOIN_TXPUT = 8, JOIN_PUTGET = 12 };

struct SmConfig {
    uint8_t wrap_target, wrap;
    uint8_t in_base, in_count, out_base, out_count, set_base, set_count, jmp_pin;
    bool in_right, autopush, out_right, autopull;
    uint8_t push_thresh, pull_thresh;
    uint8_t join;
    uint8_t status_sel, status_n;
    bool slow;  // one instruction per microsecond, by Chip::tick()
};

struct Fifo {
    uint32_t d[8];
    uint8_t rd, level, depth;
    void clear() { rd = level = 0; }
    bool empty() const { return level == 0; }
    bool full() const { return level >= depth; }
    void push(uint32_t v) { d[(rd + level++) & 7u] = v; }
    uint32_t pop() {
        const uint32_t v = d[rd];
        rd = (rd + 1) & 7u;
        level--;
        return v;
    }
};

struct Sm {
    SmConfig c;
    bool enabled;
    uint16_t bit;      // in Chip::awake
    uint8_t pc, delay;
    uint16_t exec_ins;  // from MOV EXEC, for the next clock
    bool exec_due;
    uint32_t x, y, isr, osr;
    uint8_t isr_count, osr_count;
    Fifo tx, rx;
    uint32_t putget[4];
    uint64_t sens;     // pins the program looks at, absolute
    uint32_t effects;  // counts what others can see
    struct {
        uint8_t pc, isr_count, osr_count;
        uint32_t x, y, isr, osr, effects;
    } loop;            // the state at the last jump back
};

struct Pio {
    uint16_t mem[32];
    uint32_t used;
    uint8_t claimed;
    uint8_t base;      // GPIO base, 0 or 16
    uint32_t out, oe;  // relative to base
    uint32_t irq;
    uint32_t fdebug;
    Sm sm[4];
};

struct DmaCh {
    bool claimed, busy, endless;
    bool again;        // triggers itself at its end
    uint32_t ring;     // the write address wraps in so many bytes, or 0
    uint8_t size;      // bytes
    bool rinc, winc;
    uint8_t dreq;
    uint32_t count, reload;
};
constexpr uint8_t DREQ_NONE = 0x3F;

enum Func : uint8_t { F_NULL, F_SIO, F_PIO0, F_PIO1, F_PIO2, F_PWM };

struct Core {
    void (*fn)();
    bool started, quiet;
    ucontext_t uc;
    jmp_buf jb;
    char *stack;
    uint64_t sens;      // pins whose change wakes it
    uint32_t same;      // accesses since anything changed
    uint32_t patience;  // so many without a change: it is only polling
    uint32_t version;   // of the chip, at the last access
    uint32_t steps;     // accesses in this slice
};

struct Chip {
    const char *name;
    Regs regs;
    Pio pio[3];
    DmaCh dma[16];
    bool dma_work;
    Func func[48];
    uint64_t f_mask[6];  // pins per function
    uint64_t pins;       // the levels, from the board
    uint64_t sio_out, sio_oe;
    uint64_t oe_off;     // output enable forced off
    Fifo to_core[2];
    uint32_t to_core_seen;
    uint64_t time_us;
    uint32_t cas_edges;  // the PWM edge counter, on pwm_pin's falling edges
    int pwm_pin;
    Core core[2];
    int running;         // the core that runs, or -1
    jmp_buf jb_board;
    uint32_t version;    // counts every change that anybody could see
    bool on;             // RUN high and started
    uint16_t awake;      // state machines that do something: 4 bits per block
    uint64_t pio_steps, accesses;

    void power_on(const char *n);
    void start_core(int n, void (*fn)(), uint64_t sens, uint32_t patience);
    void set_pins(uint64_t levels);
    void wake_cores();
    void settle();
    // Only so many PIO clocks, and nothing else of the chip.
    void clocks(unsigned n);
    // A microsecond for the state machines whose clock divider makes that: the only
    // thing in here that goes by time. False: there are none.
    bool tick();
    // Core 1 alone, until it only looks at the same pins again.
    void settle_core1();
    // What it drives: levels and enables per pin.
    uint64_t out_enable() const;
    uint64_t out_level() const;

    // For the SDK stand-ins (sdk.h).
    uint32_t reg_read(const volatile uint32_t *r);
    void reg_write(volatile uint32_t *r, uint32_t v);
    void access();       // a register access of the running core: may switch
    void take_plain_writes();
    void set_func(unsigned gpio, Func f);
    void sm_exec(Pio &p, Sm &s, uint16_t ins);
    void sm_sens(Pio &p, Sm &s);
    void wake(Sm &s) {
        awake |= s.enabled && !s.c.slow ? s.bit : 0;
        version++;
    }
    void dma_trigger(unsigned ch);

  private:
    bool exec(Pio &p, Sm &s, uint16_t ins, bool direct);
    void step_sm(Pio &p, Sm &s);
    bool step_dma();
    void run_pio(unsigned clocks = ~0u);
    void run_core(int n);
    uint32_t in_pins(const Pio &p, const Sm &s) const;
    uint32_t dma_load(uint32_t a, unsigned size);
    void dma_store(uint32_t a, unsigned size, uint32_t v);
    bool is_reg(uint32_t a) const;
};

[[noreturn]] void die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

}  // namespace rp

#endif
