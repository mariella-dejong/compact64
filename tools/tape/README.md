# Virtual Datasette tests

Host tests of the supervisor's virtual Datasette
([`firmware/libraries/Compact64Tape`](../../firmware/libraries/Compact64Tape),
#101). They need gcc (or `CC`) and make, and no hardware:

```sh
tools/tape/test/run.sh               # all tests, about 20 s
make -C tools/tape/test SAN= test    # without the sanitizers, faster
```

The deck (`c64tape.c`) runs as on the supervisor, with the .tap parser of
Compact64Sd. In place of the PIO and DMA it feeds a cycle-by-cycle model
of a PIO state machine (`test/pio_sim.h`) that runs the instruction words
pioasm made from `c64tape.pio`, so the tests check the real program. The
model records when `CASS_RD` falls and rises, and drives `CASS_MOTOR` from
a list of times. Every .tap image is made by the tests.

| Test | What it checks |
| ---- | -------------- |
| Clocks, counter | The recording clock for each platform and video standard; the counter rises, is slower at the end of the tape, and winding by counter and back gives the same time |
| Model | The model's fast path (it skips counting loops) gives the same edges as cycle by cycle, with a pause and a 1-cycle motor glitch |
| Timing | 6000 pulses each (short, medium, long, and 24-bit gaps of up to 0.2 s), versions 0 and 1, C64 PAL and NTSC and VIC-20 tapes, real time and target cycles, at 133, 150 and 300 MHz: every falling and rising edge within two state machine cycles of its exact time, without drift, and no underrun |
| Version 0, 1, 2 | The version 0 overflow byte (2048 cycles), a version 1 long pulse and the 500 us cap on the low time, version 2 half waves and a half wave left over |
| Motor | Off at the start and twice while playing, once in an edge's low time: no edge lost or added, every edge shifted by the pause and the 100 ms spin-up (13 cycles of the program on top), and the line released at once in the low time |
| KERNAL loader | A tape header block (leader, countdown, 192 bytes, checksum, repeat) encoded in the KERNAL's format, played, and read back by a model of the loader from the edges in the C64's own PHI2 cycles: PAL tape on PAL and NTSC machines, an NTSC tape on PAL, in target cycles, and with the motor paused in the leader |
| Controls | No tape; PLAY refused while a real Datasette holds `CASS_SENSE` low; stop and play on (the edges continue, at most the one that was due again); rewind; wind by time and by counter; wind past the end; play at the end; eject while playing; versions the deck refuses. `CASS_SENSE` is low exactly while playing |
| Blackout | Interrupts off on all cores, as during a flash erase: the DMA keeps only what it was given, and the deck is not polled. Ten blackouts of 100 ms during a KERNAL tape, each after `c64tape_unattended_us()` allowed it (the supervisor's rule): the tape still reads, with no gap; blackouts exactly as long as it says, at many places: never dry (a bound 20 ms too optimistic fails this); a 1 s blackout without asking runs the ring dry. The model's DMA gets new words only when idle or from its interrupt when it has moved the last ones, as on the RP2350 |
| Ring | A ring of 8 edges that wraps all the time is exact when polled every 0.5 ms; polled every 5 ms it runs dry, the deck counts the underruns, and every edge still comes in order |
| Truncated | A long pulse cut off by the end of the file: the edges before it play, then the deck stops with a read error |

What they do not cover: the RP2350 code (`c64tape_rp2350.c`: DMA,
interrupt, pins), real turbo loaders, and the electrical side of the
cassette port.
