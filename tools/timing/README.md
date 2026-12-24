# Bus timing budget

A desk check of the timing of the whole C64 bus with the replacement parts
(#241): U301 (iCE40) with its level shifters, U505, U506 and U508 on the
VIC-II's address path, U1401 for RAM and ROM, and the CIA controllers
U1501 and U1601, against the timing of the 6510 and the VIC-II.

```sh
tools/timing/budget.py            # writes hardware/main-board/bus-timing.md
tools/timing/budget.py --summary  # prints the flagged paths
tools/timing/budget.py --check    # exit 1 if the report is out of date
```

Python 3.11 or later, no other packages. The report is
[`hardware/main-board/bus-timing.md`](../../hardware/main-board/bus-timing.md).
The pipeline (the timing job in `firmware/azure-pipelines.yml`) runs
`--check`, so commit the report with every change of `budget.toml` or
`budget.py`. In expressions, `cycle` is one cycle of the condition exactly
(the next `PHI0` fall), for the cycle drawings.

## Files

| File | Contents |
| ---- | -------- |
| `budget.toml` | Every figure, with its source and kind; the paths and the cycle diagrams as expressions of those figures |
| `budget.py` | Works out the slack of each path for PAL and NTSC at 100 % and 110 %, and writes the report |

## How it works

- **Figures** are intervals `[min, max]` in ns, or one `value`, or a value
  per condition (`at`). Each has a `kind`: `datasheet`, `model` (the iCE40
  timing model, #93), `bench` (#159, #182 to #184), `firmware` (worked out
  from the code), `literature` (measured by others on original boards) or
  `assumption`.
- **Scaling:** figures marked `scale = "cycle"` are the VIC-II's
  clock-derived times. They come from the 6567's data sheet (NTSC) and are
  scaled with the cycle time of each condition. Everything else is a fixed
  delay, as on the bench.
- **Paths** are expressions with `+`, `-`, `max()` and `min()` over figures
  and named events. Interval arithmetic takes every term at its own worst
  end; a term that appears on both sides of a comparison (the same edge)
  must be left out of the expression, or it is counted twice.
- **Flags:** a path is flagged when its slack is under `[report] margin`
  (10 ns) in any condition, or when it uses a figure of kind `assumption`.
  The report lists what to measure for the flagged paths, from the
  `measure` fields of the paths and figures, by issue: #158 (main board
  bring-up), #225 (iCE40 test board) and #159 (bench).

## Changing a figure

After a measurement, change the figure in `budget.toml` (and its `kind`
and `source`, for example from `model` to `bench`), run `budget.py`, and
commit both files. Replace a figure marked `assumption` with a measured one
as soon as there is one; that is what the flags are for.
