# iCE40 loader test

Host test of the loader that configures U301's iCE40 over slave SPI
([`firmware/libraries/Compact64Ice40`](../../firmware/libraries/Compact64Ice40),
#86). It needs a C compiler and no hardware:

```sh
make -C tools/ice40/test                        # with a made-up image
make -C tools/ice40/test U301_BIN=path/u301.bin # with a real u301.bin
```

`test/load.c` compiles the loader against stand-ins for the Pico SDK
(`test/stubs/`) with simulated time, and a model of the iCE40's
configuration port that checks the rules of Lattice FPGA-TN-02001 and
FPGA-DS-02029 while the loader drives the pins: SPI mode 3 and MSB first at
1 to 25 MHz, `CRESET_B` low for at least 200 ns with `SPI_SS` low when it
rises, no clock in the 1200 us after that, at least 8 dummy clocks with
`SPI_SS` high, the image byte for byte with `SPI_SS` low, at least 100 more
clocks with `SPI_SS` still low, then `SPI_SS` high before `CDONE` is read
(the order of the note's appendix A), and at least 49 clocks after `CDONE` is
high.
It runs a good load at the default clock, at 25 MHz and at 1 MHz, and the
failures: an image the iCE40 rejects, a corrupted image, `CDONE` stuck high,
a slow `CDONE`, no free DMA channel, bad arguments and retries.

The model takes whole bytes, so it does not check that the clock keeps
running during the image, nor setup and hold times: that is for the iCE40
test board (#225, [bench README](../../firmware/bench/README.md#ice40-loader)).
Changing one of the loader's waits or clock counts below the rules, or the
SPI mode, makes the test fail.
