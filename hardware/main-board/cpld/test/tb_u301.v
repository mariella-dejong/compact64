// SPDX-License-Identifier: CERN-OHL-S-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Exhaustive testbench of u301.v (#93), for Icarus Verilog.
//
// With the outputs on, it drives the input vectors FIRST to LAST - 1 (all
// 2^21 combinations of the 21 logic inputs by default) and writes one line
// of output levels per vector to OUT. test/check.py compares them with the
// reference model. The vector bit order is ref_u301.VECTOR_BITS.
//
// With PLA_ENABLE low, it checks here that every output except the
// heartbeat is high (nothing selected, U305 off), for all 2^16 PLA inputs.
//
// Plusargs: +FIRST=<n> +LAST=<n> +OUT=<file>; +NO_OFF skips the
// outputs-off sweep.

`timescale 1ns / 1ps

module tb_u301;
    reg [20:0] v;
    reg en;

    wire n_casram, n_basic, n_kernal, n_charom, gr_w, n_roml, n_romh;
    wire n_vic, n_sid, n_cia1, n_cia2, n_io1, n_io2;
    wire n_coloram, n_aec, caec, rdy, aec_n_oe, n_buf_oe, heartbeat;

    u301 dut (
        .n_cas(v[0]), .n_loram(v[1]), .n_hiram(v[2]), .n_charen(v[3]),
        .n_va14(v[4]), .a15(v[5]), .a14(v[6]), .a13(v[7]), .a12(v[8]),
        .ba(v[9]), .aec(v[10]), .r_w(v[11]), .n_exrom(v[12]),
        .n_game(v[13]), .va5(v[14]), .va4(v[15]),
        .a8(v[16]), .a9(v[17]), .a10(v[18]), .a11(v[19]), .n_dma(v[20]),
        .pla_enable(en),
        .n_casram(n_casram), .n_basic(n_basic), .n_kernal(n_kernal),
        .n_charom(n_charom), .gr_w(gr_w), .n_roml(n_roml), .n_romh(n_romh),
        .n_vic(n_vic), .n_sid(n_sid), .n_cia1(n_cia1), .n_cia2(n_cia2),
        .n_io1(n_io1), .n_io2(n_io2), .n_coloram(n_coloram), .n_aec(n_aec),
        .caec(caec), .rdy(rdy), .aec_n_oe(aec_n_oe), .n_buf_oe(n_buf_oe),
        .heartbeat(heartbeat)
    );

    // Same order as ref_u301.OUTPUT_ORDER.
    wire [18:0] outs = {n_casram, n_basic, n_kernal, n_charom, gr_w, n_roml,
                        n_romh, n_vic, n_sid, n_cia1, n_cia2, n_io1, n_io2,
                        n_coloram, n_aec, caec, rdy, aec_n_oe, n_buf_oe};

    integer first, last, k, fd, errors;
    reg [1023:0] outname;

    initial begin
        if (!$value$plusargs("FIRST=%d", first)) first = 0;
        if (!$value$plusargs("LAST=%d", last)) last = 1 << 21;
        if (!$value$plusargs("OUT=%s", outname)) outname = "u301_out.txt";
        errors = 0;

        if (!$test$plusargs("NO_OFF")) begin
            en = 1'b0;
            for (k = 0; k < (1 << 16); k = k + 1) begin
                v = k;
                #1;
                if (outs !== {19{1'b1}}) begin
                    if (errors < 10)
                        $display("FAIL PLA_ENABLE low: v=%h outs=%b", v, outs);
                    errors = errors + 1;
                end
            end
            $display("PLA_ENABLE low: %0d vectors, %0d errors", 1 << 16, errors);
        end

        en = 1'b1;
        fd = $fopen(outname, "w");
        for (k = first; k < last; k = k + 1) begin
            v = k;
            #1;
            $fdisplay(fd, "%b", outs);
        end
        $fclose(fd);
        $display("outputs on: wrote vectors %0d to %0d", first, last - 1);
        if (errors != 0) $fatal(1, "PLA_ENABLE low check failed");
        $finish;
    end
endmodule
