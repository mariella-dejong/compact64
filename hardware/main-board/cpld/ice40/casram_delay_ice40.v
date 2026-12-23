// SPDX-License-Identifier: CERN-OHL-S-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// ~CASRAM delay element for the iCE40HX1K (#93, #219). Replaces
// ../casram_delay.v in the chip build.
//
// A chain of STAGES single-input LUTs, each an inverter, kept by the keep
// attribute so that Yosys does not remove them. Inverters instead of
// buffers, so that differences between rising and falling edges cancel.
// Each stage adds a LUT and a piece of routing, about 0.7 to 1.0 ns in the
// timing model. With 15 stages, ~CAS to ~CASRAM takes 19.7 to 26.3 ns from
// pin to pin (timing.txt); the board adds U303. See ../README.md.

module casram_delay #(
    parameter STAGES = 15
) (
    input  wire a,
    output wire y
);
    wire [STAGES:0] c;
    assign c[0] = a;

    genvar i;
    generate
        for (i = 0; i < STAGES; i = i + 1) begin : stage
            (* keep *)
            SB_LUT4 #(.LUT_INIT(16'h5555)) inv (
                .O(c[i + 1]), .I0(c[i]), .I1(1'b0), .I2(1'b0), .I3(1'b0)
            );
        end
    endgenerate

    assign y = (STAGES % 2) ? ~c[STAGES] : c[STAGES];
endmodule
