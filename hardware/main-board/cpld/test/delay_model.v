// SPDX-License-Identifier: CERN-OHL-S-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Simulation model of casram_delay for tb_casram.v (#93): a transport
// delay of D ns, which passes pulses of any width. Used instead of
// ../casram_delay.v.

`timescale 1ns / 1ps

module casram_delay #(
    parameter D = 25
) (
    input  wire a,
    output reg  y
);
    initial y = 1'b1;
    always @(a) y <= #D a;
endmodule
