// SPDX-License-Identifier: CERN-OHL-S-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Timing structure of ~CASRAM in u301.v (#93), for Icarus Verilog with
// delay_model.v: the delay element takes 25 ns, the rest of the logic none.
// Checks that both edges of ~CASRAM follow ~CAS by the delay, and that the
// two cases in README.md ("~CASRAM delay") give no low pulse on ~CASRAM.

`timescale 1ns / 1ps

module tb_casram;
    reg n_cas = 1, n_loram = 1, n_hiram = 1, n_charen = 1, n_va14 = 1;
    reg [15:12] a = 4'h1;
    reg ba = 1, aec = 1, r_w = 1, n_exrom = 1, n_game = 1, va5 = 0, va4 = 0;
    wire n_casram;

    u301 dut (
        .n_cas(n_cas), .n_loram(n_loram), .n_hiram(n_hiram),
        .n_charen(n_charen), .n_va14(n_va14), .a15(a[15]), .a14(a[14]),
        .a13(a[13]), .a12(a[12]), .ba(ba), .aec(aec), .r_w(r_w),
        .n_exrom(n_exrom), .n_game(n_game), .va5(va5), .va4(va4),
        .a8(1'b0), .a9(1'b0), .a10(1'b0), .a11(1'b0), .n_dma(1'b1),
        .pla_enable(1'b1),
        .n_casram(n_casram), .n_basic(), .n_kernal(), .n_charom(), .gr_w(),
        .n_roml(), .n_romh(), .n_vic(), .n_sid(), .n_cia1(), .n_cia2(),
        .n_io1(), .n_io2(), .n_coloram(), .n_aec(), .caec(), .rdy(),
        .aec_n_oe(), .n_buf_oe(), .heartbeat()
    );

    integer falls = 0, errors = 0;
    realtime t_fall, t_rise;
    always @(negedge n_casram) begin falls = falls + 1; t_fall = $realtime; end
    always @(posedge n_casram) t_rise = $realtime;

    task expect(input integer want_falls, input [8*40-1:0] what);
        begin
            if (falls != want_falls) begin
                $display("FAIL %0s: %0d falling edges of ~CASRAM, want %0d", what, falls, want_falls);
                errors = errors + 1;
            end else
                $display("ok   %0s", what);
            falls = 0;
        end
    endtask

    initial begin
        #100;

        // 1. CPU reads RAM at $1000: both edges 25 ns behind ~CAS.
        n_cas = 0; #200;
        if (t_fall != 125) begin $display("FAIL fall at %0t, want 125", t_fall); errors = errors + 1; end
        n_cas = 1; #100;
        if (t_rise != 325) begin $display("FAIL rise at %0t, want 325", t_rise); errors = errors + 1; end
        expect(1, "RAM read: delay on both edges");

        // 2. CPU writes I/O at $D000, then 10 ns after ~CAS rises the bus
        //    moves on to a RAM address: no RAM write.
        a = 4'hD; r_w = 0; #100;
        n_cas = 0; #200;
        n_cas = 1; #10;
        a = 4'h1; r_w = 1; #100;
        expect(0, "I/O write, then RAM address");

        // 3. Same with AEC falling 10 ns after ~CAS rises (VIC-II takes
        //    the bus with A15 to A12 pulled up, bank 0, VIC-II address
        //    $0000, which is RAM).
        a = 4'hD; r_w = 0; #100;
        n_cas = 0; #200;
        n_cas = 1; #10;
        aec = 0; a = 4'hF; r_w = 1; #100;
        expect(0, "I/O write, then VIC-II cycle");

        // 4. VIC-II cycle: VA12 settles 10 ns after ~CAS falls and selects
        //    the character ROM (~VA14 high, VIC-II address $1000).
        va4 = 0; va5 = 0; #100;
        n_cas = 0; #10;
        va4 = 1; #200;
        n_cas = 1; #100;
        expect(0, "VIC-II character ROM, late VA12");

        // 5. The other way: the row bits select the character ROM, the
        //    column bits RAM. ~CASRAM falls once, late.
        va4 = 1; #100;
        n_cas = 0; #10;
        va4 = 0; #200;
        n_cas = 1; #100;
        expect(1, "VIC-II RAM, late VA12");

        if (errors != 0) $fatal(1, "~CASRAM timing structure failed");
        $display("~CASRAM timing structure: 5 cases, 0 errors");
        $finish;
    end
endmodule
