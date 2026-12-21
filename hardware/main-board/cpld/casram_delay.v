// SPDX-License-Identifier: CERN-OHL-S-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Delay element between the PLA's ~CASRAM term and the output (#93).
//
// Requirement: y follows a by about 20 to 35 ns on both edges, measured
// from the ~CAS pin to the ~CASRAM pin, like the original PLA (#152). It
// must pass pulses (no filtering) and must not be removed by synthesis.
//
// This file is the generic version: zero delay, for simulation and for
// checking the logic. How the delay is built depends on the chip chosen in
// #219, for example a chain of logic cells that the tools are told to keep,
// a carry chain, or a delay through an unused pin. The chip's build replaces
// this file with its own version and checks the delay in its timing report.
// Final value by measurement on the prototype (#158).

module casram_delay (
    input  wire a,
    output wire y
);
    assign y = a;
endmodule
