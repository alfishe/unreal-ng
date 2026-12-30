# WD1793: the microcode chip against the RTL of the die

`lockstep` runs the emulator's chip (`core/src/emulator/io/fdc/vg93chip.h`) and the Verilog of the reverse engineered
1818VG93 side by side, one 28 MHz cycle at a time, with a random host, disk and board, and compares every register, every
pin and what a host read would return. Run it after any change of `vg93chip.h`.

```bash
# RTL_DIR: rtl/ of https://github.com/demyanenko-d/FD1793_1818VG93 (deathsoft, dr.Titus); needs verilator
tools/verification/fdc/run.sh RTL_DIR scratch/fdc-lockstep SEEDS JOBS MILLISECONDS PROFILE [FIRST_SEED]
tools/verification/fdc/run.sh RTL_DIR scratch/fdc-lockstep 400 16 250 board
```

Profiles: `board`, `disk`, `pins`, `wild`, `turbo`, `hd` (`core/tests/_helpers/vg93bench.h`). The exit code is 0 when all runs are equal.
On a machine without verilator put its output (`obj/`, `include/`) into the output directory first.

`core-tests` need no RTL: they repeat runs recorded here (`testdata/fdc/vg93/recorded-runs.txt`, a hash of all the chip
has done per run; all of them with `UNREAL_LONG_TESTS=1`). A new regression is a new line in that file: `lockstep` prints
it. The coverage and mutation tools of the study are in `tools/poc/058-wd1793-microcode-core/cosim/`.
