// SPDX-License-Identifier: CERN-OHL-S-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U301: the PLA replacement of the Compact 64 main board (#83, #93). It
// takes over
//   - the PLA 906114-01 (U17),
//   - the 74LS139 (U15),
//   - the 7408 (U27),
//   - the ~AEC inverter (U8 gate B),
// and passes AEC through to the ~OE of the address latch U508 (#135).
//
// The PLA logic is written from the equations in "The C64 PLA Dissected" by
// Thomas 'skoe' Giesel (2012), section 2.7. The product terms are grouped by
// memory area and cartridge mode here; test/ref_u301.py checks the result
// against the paper's fuse table (section 2.6) for all inputs.
//
// Plain Verilog-2001 without vendor attributes. The chip is an iCE40HX1K
// (#219); the only chip-specific part is the ~CASRAM delay element,
// casram_delay.v here and ice40/casram_delay_ice40.v for the chip. Pins,
// build, tests and timing: README.md.
//
// PLA_ENABLE low (the supervisor's default) drives every output high, which
// selects nothing, and turns off the buffer U305 (n_buf_oe high). The
// heartbeat keeps running. The supervisor raises PLA_ENABLE once +5V is up.

module u301 #(
    // Heartbeat LED: 1 = blink from ~CAS, 0 = off.
    parameter HEARTBEAT = 1,
    // Counter width of the heartbeat. ~CAS runs at about 1.97 MHz (PAL), so
    // bit 20 toggles about every 0.53 s.
    parameter HB_BITS = 21
) (
    // PLA inputs (906114-01 input in brackets)
    input  wire n_cas,      // ~CAS     (I0)
    input  wire n_loram,    // ~LORAM   (I1)
    input  wire n_hiram,    // ~HIRAM   (I2)
    input  wire n_charen,   // ~CHAREN  (I3)
    input  wire n_va14,     // ~VA14    (I4)
    input  wire a15,        // A15      (I5)
    input  wire a14,        // A14      (I6)
    input  wire a13,        // A13      (I7)
    input  wire a12,        // A12      (I8)
    input  wire ba,         // BA       (I9)
    input  wire aec,        // AEC; the PLA's I10 is ~AEC.
    input  wire r_w,        // R/~W     (I11)
    input  wire n_exrom,    // ~EXROM   (I12)
    input  wire n_game,     // ~GAME    (I13)
    input  wire va5,        // VA13 in VIC-II cycles (I14)
    input  wire va4,        // VA12 in VIC-II cycles (I15)
    // U15 and U27 inputs
    input  wire a8,
    input  wire a9,
    input  wire a10,
    input  wire a11,
    input  wire n_dma,      // ~DMA
    // Output enable from the supervisor (PLA_ENABLE, GPIO14): high = on
    input  wire pla_enable,
    // PLA outputs
    output wire n_casram,   // ~CASRAM  (F0)
    output wire n_basic,    // ~BASIC   (F1)
    output wire n_kernal,   // ~KERNAL  (F2)
    output wire n_charom,   // ~CHAROM  (F3)
    output wire gr_w,       // GR/~W    (F4)
    output wire n_roml,     // ~ROML    (F6)
    output wire n_romh,     // ~ROMH    (F7)
    // U15 outputs
    output wire n_vic,      // ~VIC   (1Y0)
    output wire n_sid,      // ~SID   (1Y1)
    output wire n_cia1,     // ~CIA1  (2Y0)
    output wire n_cia2,     // ~CIA2  (2Y1)
    output wire n_io1,      // ~I/O1  (2Y2)
    output wire n_io2,      // ~I/O2  (2Y3)
    // U27 and U8 gate B outputs
    output wire n_coloram,  // ~COLOR AND AEC
    output wire n_aec,      // NOT AEC
    output wire caec,       // AEC AND ~DMA
    output wire rdy,        // BA AND ~DMA
    output wire aec_n_oe,   // AEC, to U508's ~OE (#135)
    // ~OE of U305, the buffer for ~VIC, ~SID, ~ROML, ~ROMH, ~I/O1, ~I/O2,
    // CAEC and RDY: low = on
    output wire n_buf_oe,
    // Heartbeat LED D301, high = on, not switched by PLA_ENABLE
    output wire heartbeat
);

    // ------------------------------------------------------------------
    // PLA (906114-01)

    // Who has the bus. The PLA's ~AEC input (I10) is high in VIC-II cycles.
    wire cpu = aec;
    wire vic = ~aec;
    wire rd  = r_w;

    // Cartridge modes, from ~GAME and ~EXROM:
    //   ~GAME high:                 none or 8k cartridge
    //   ~GAME low, ~EXROM low:      16k cartridge
    //   ~GAME low, ~EXROM high:     Ultimax
    wire ultimax  = ~n_game &  n_exrom;
    wire cart_16k = ~n_game & ~n_exrom;
    wire normal   = ~ultimax;             // none, 8k or 16k

    // CPU address areas (A15 to A12)
    wire at_8000 =  a15 & ~a14 & ~a13;          // $8000-$9FFF
    wire at_a000 =  a15 & ~a14 &  a13;          // $A000-$BFFF
    wire at_c000 =  a15 &  a14 & ~a13 & ~a12;   // $C000-$CFFF
    wire at_d000 =  a15 &  a14 & ~a13 &  a12;   // $D000-$DFFF
    wire at_e000 =  a15 &  a14 &  a13;          // $E000-$FFFF

    // BASIC ROM (p0): $A000, ~LORAM and ~HIRAM high, CPU read, no 16k
    // cartridge and no Ultimax.
    wire sel_basic = n_loram & n_hiram & at_a000 & cpu & rd & n_game;

    // KERNAL ROM (p1, p2): $E000, ~HIRAM high, CPU read, not Ultimax.
    wire sel_kernal = n_hiram & at_e000 & cpu & rd & normal;

    // Character ROM.
    // CPU (p3 to p5): $D000 read with ~CHAREN low, if ~HIRAM is high (not
    // Ultimax), or if ~LORAM is high (none or 8k cartridge only).
    // VIC-II (p6, p7): VIC-II address $1000-$1FFF in banks 0 and 2
    // (~VA14 high), not Ultimax.
    wire sel_charom_cpu = ~n_charen & at_d000 & cpu & rd &
                          ((n_hiram & normal) | (n_loram & n_game));
    wire sel_charom_vic = n_va14 & ~va5 & va4 & vic & normal;
    wire sel_charom = sel_charom_cpu | sel_charom_vic;

    // I/O (p9 to p18): $D000 for the CPU, if ~CHAREN is high and ~LORAM or
    // ~HIRAM is high, or always in Ultimax. Reads only while BA is high, so
    // that the CPU's dummy reads after BA falls go to RAM and cannot
    // acknowledge an interrupt; writes always.
    wire sel_io = at_d000 & cpu & (~rd | ba) &
                  (ultimax | (n_charen & (n_hiram | n_loram)));

    // Cartridge ROML (p19, p20): $8000. Reads with ~LORAM and ~HIRAM high
    // and ~EXROM low; in Ultimax reads and writes.
    wire sel_roml = at_8000 & cpu &
                    ((n_loram & n_hiram & rd & ~n_exrom) | ultimax);

    // Cartridge ROMH (p21 to p23).
    // CPU: $A000 read with ~HIRAM high and a 16k cartridge (p21), or $E000
    // in Ultimax, read or write (p22).
    // VIC-II in Ultimax: VIC-II address $3000-$3FFF of each bank (p23).
    wire sel_romh = (at_a000 & cpu & rd & n_hiram & cart_16k) |
                    (at_e000 & cpu & ultimax) |
                    (va5 & va4 & vic & ultimax);

    // Ultimax hides most of the RAM (p24 to p28): $1000-$7FFF, $A000-$CFFF.
    // These terms do not look at AEC.
    wire ultimax_hole = ultimax &
                        ((~a15 & ~a14 & (a13 | a12)) |
                         (~a15 &  a14) |
                         at_a000 |
                         at_c000);

    // No RAM access when anything else is selected or ~CAS is high (p30).
    wire not_ram = sel_basic | sel_kernal | sel_charom | sel_io |
                   sel_roml | sel_romh | ultimax_hole;

    // GR/~W (p31): colour RAM write strobe, low while ~CAS is low in a CPU
    // write to $D000-$DFFF.
    wire grw_i = ~(~n_cas & at_d000 & cpu & ~rd);

    // ------------------------------------------------------------------
    // ~CASRAM delay
    //
    // casram_pla is the PLA's ~CASRAM (~CAS OR not_ram). It passes through
    // casram_delay (20 to 35 ns in hardware, see README.md) and is then ORed
    // with the undelayed not_ram:
    //   - both edges of ~CASRAM follow ~CAS by the delay;
    //   - an address change after ~CAS rises reaches the output only
    //     through the delay, so it cannot pull ~CASRAM low again;
    //   - a select that settles late after ~CAS falls (VA12 and VA13 in
    //     VIC-II cycles) takes the short path and holds ~CASRAM high before
    //     the delayed ~CAS arrives.
    // Statically, n_casram = ~CAS OR not_ram, as in the PLA.

    wire casram_pla = n_cas | not_ram;
    wire casram_late;
    casram_delay u_casram_delay (.a(casram_pla), .y(casram_late));
    wire casram_i = casram_late | not_ram;

    // ------------------------------------------------------------------
    // U15 (74LS139), U27 (7408) and U8 gate B (7406)

    // ~I/O (PLA F5) is internal now.
    wire io = sel_io;

    // U15A: ~I/O enables, A11 and A10 select ($D000, $D400, $D800, $DC00).
    wire vic_i   = ~(io & ~a11 & ~a10);
    wire sid_i   = ~(io & ~a11 &  a10);
    wire color_i = ~(io &  a11 & ~a10);    // ~COLOR, internal
    wire cias    = io & a11 & a10;         // ~CIAS low, internal

    // U15B: ~CIAS enables, A9 and A8 select ($DC00, $DD00, $DE00, $DF00).
    wire cia1_i  = ~(cias & ~a9 & ~a8);
    wire cia2_i  = ~(cias & ~a9 &  a8);
    wire io1_i   = ~(cias &  a9 & ~a8);
    wire io2_i   = ~(cias &  a9 &  a8);

    // U27 gates and the inverter.
    wire coloram_i = color_i & aec;
    wire caec_i    = aec & n_dma;
    wire rdy_i     = ba & n_dma;
    wire n_aec_i   = ~aec;

    // ------------------------------------------------------------------
    // Outputs: all high while PLA_ENABLE is low

    wire off = ~pla_enable;

    assign n_buf_oe  = off;
    assign n_casram  = off | casram_i;
    assign n_basic   = off | ~sel_basic;
    assign n_kernal  = off | ~sel_kernal;
    assign n_charom  = off | ~sel_charom;
    assign gr_w      = off | grw_i;
    assign n_roml    = off | ~sel_roml;
    assign n_romh    = off | ~sel_romh;
    assign n_vic     = off | vic_i;
    assign n_sid     = off | sid_i;
    assign n_cia1    = off | cia1_i;
    assign n_cia2    = off | cia2_i;
    assign n_io1     = off | io1_i;
    assign n_io2     = off | io2_i;
    assign n_coloram = off | coloram_i;
    assign n_aec     = off | n_aec_i;
    assign caec      = off | caec_i;
    assign rdy       = off | rdy_i;
    assign aec_n_oe  = off | aec;

    // ------------------------------------------------------------------
    // Heartbeat (#131): a counter on ~CAS shows that U301 is
    // programmed and that the VIC-II runs. It is the only register in the
    // design and does not touch the bus logic.

    generate
        if (HEARTBEAT) begin : hb
            reg [HB_BITS-1:0] hb_count = {HB_BITS{1'b0}};
            always @(posedge n_cas)
                hb_count <= hb_count + 1'b1;
            assign heartbeat = hb_count[HB_BITS-1];
        end else begin : no_hb
            assign heartbeat = 1'b0;
        end
    endgenerate

endmodule
