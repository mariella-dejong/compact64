// SPDX-License-Identifier: CERN-OHL-S-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Testbench of u301.v's heartbeat (#93, #131), for Icarus Verilog: with a
// 4-bit counter the LED must toggle every 8 rising edges of ~CAS, also while
// the other outputs are off. With HEARTBEAT = 0 it must stay low.

`timescale 1ns / 1ps

module tb_heartbeat;
    reg n_cas = 1'b0;
    reg en = 1'b0;
    wire hb, hb_off;

    u301 #(.HB_BITS(4)) dut (
        .n_cas(n_cas), .n_loram(1'b1), .n_hiram(1'b1), .n_charen(1'b1),
        .n_va14(1'b1), .a15(1'b0), .a14(1'b0), .a13(1'b0), .a12(1'b0),
        .ba(1'b1), .aec(1'b1), .r_w(1'b1), .n_exrom(1'b1), .n_game(1'b1),
        .va5(1'b0), .va4(1'b0), .a8(1'b0), .a9(1'b0), .a10(1'b0), .a11(1'b0),
        .n_dma(1'b1), .pla_enable(en),
        .n_casram(), .n_basic(), .n_kernal(), .n_charom(), .gr_w(),
        .n_roml(), .n_romh(), .n_vic(), .n_sid(), .n_cia1(), .n_cia2(),
        .n_io1(), .n_io2(), .n_coloram(), .n_aec(), .caec(), .rdy(),
        .aec_n_oe(), .n_buf_oe(), .heartbeat(hb)
    );

    u301 #(.HEARTBEAT(0)) dut_off (
        .n_cas(n_cas), .n_loram(1'b1), .n_hiram(1'b1), .n_charen(1'b1),
        .n_va14(1'b1), .a15(1'b0), .a14(1'b0), .a13(1'b0), .a12(1'b0),
        .ba(1'b1), .aec(1'b1), .r_w(1'b1), .n_exrom(1'b1), .n_game(1'b1),
        .va5(1'b0), .va4(1'b0), .a8(1'b0), .a9(1'b0), .a10(1'b0), .a11(1'b0),
        .n_dma(1'b1), .pla_enable(en),
        .n_casram(), .n_basic(), .n_kernal(), .n_charom(), .gr_w(),
        .n_roml(), .n_romh(), .n_vic(), .n_sid(), .n_cia1(), .n_cia2(),
        .n_io1(), .n_io2(), .n_coloram(), .n_aec(), .caec(), .rdy(),
        .aec_n_oe(), .n_buf_oe(), .heartbeat(hb_off)
    );

    integer k, errors;
    reg want;

    initial begin
        errors = 0;
        #1;
        for (k = 1; k <= 64; k = k + 1) begin
            if (k == 33) en = 1'b1;
            n_cas = 1'b1;      // rising edge number k
            #1;
            n_cas = 1'b0;
            #1;
            want = (k % 16) >= 8;
            if (hb !== want || hb_off !== 1'b0) begin
                $display("FAIL edge %0d: heartbeat %b (want %b), off %b", k, hb, want, hb_off);
                errors = errors + 1;
            end
        end
        $display("heartbeat: 64 edges, %0d errors", errors);
        if (errors != 0) $fatal(1, "heartbeat check failed");
        $finish;
    end
endmodule
