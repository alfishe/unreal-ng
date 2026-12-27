# MiSTer ZX-Spectrum port sweep (`mister-ports/`)

Checks the OUT port decode of our base machines against the RTL of the
[MiSTer ZX-Spectrum core](https://github.com/MiSTer-devel/ZX-Spectrum_MISTer), pinned in `fetch-refs.sh`.

The core runs under Verilator with its CPU (T80pa) replaced by a bus driver
(`stubs/t80pa_bus.sv`). The board-side modules (HPS I/O, video, SD card, SDRAM, GS, WD1793) are stand-ins with the
core's own port lists and parameters (`make_stubs.py`). `tb/portsweep.cpp` powers the core on in one machine mode
and sends an OUT of #17 to each of the 65536 addresses, each time from cleared latches. It then prints which latch
each write reached (#7FFD, the ULA's #FE, the Pentagon 1024's #EFF7, #1FFD) as a mask / match.

| Machine | status[12:10] (memory) | status[66:64] (timing) |
|---------|------------------------|------------------------|
| `p128` | 0 (128K) | 2 (Pentagon) |
| `p1024` | 1 (Pentagon 1024) | 2 (Pentagon) |
| `128k` | 0 (128K) | 1 (ULA-128) |
| `plus3` | 4 (+2A/+3) | 4 (+2A/+3) |
| `scorpion` | 5 (Scorpion) | 3 (Scorpion) |

The output is `testdata/ports/mister-zx-spectrum-sweep.txt`. `MisterPortSweep_Test` (core-tests) sweeps our
decoders in the same way and compares the two. Some differences have no decision from the owner yet: the test
lists them in `kKnownDifferences` with the reason, and fails if any of them changes.

## Usage

On a Linux build host with Verilator 5 (not on the owner's Mac):

```bash
tools/verification/mister-ports/fetch-refs.sh        # build.sh calls it when refs/ is empty
tools/verification/mister-ports/build.sh             # MISTER_CORE=<checkout> uses another copy of the core
cd tools/verification/mister-ports/build
for m in p128 p1024 128k plus3 scorpion; do ./portsweep $m; done   # about 2 min per machine
```

To refresh the testdata file, put its comment header above the five outputs.

## How the core is adapted

The logic is not changed. `prepare_core.py` changes three things in a copy of the core:

- An unpacked array net that has an initializer becomes a declaration plus an `assign`.
- A variable declared with an initializer inside an `always` block loses the initializer. Verilator would turn it
  into a blocking assignment and then refuse the mix. The script lists the non-zero ones; they are edge detectors
  and counters, idle at power-on.
- `build_id.v` is written with a fixed date.

The testbench writes the `tb_*` registers of the stand-ins, and the core sees them at the next clock edge.

## Results (cbcd87a)

| Machine | #7FFD | #FE | #EFF7 | #1FFD |
|---------|-------|-----|-------|-------|
| p128, 128k | 8002/0000 | 0001/0000 | - | - |
| p1024 | 8002/0000 | 0001/0000 | F008/E000 | - |
| plus3 | C002/4000 | 0001/0000 | - | F002/1000 |
| scorpion | 8002/0000 except #1FFD | 0001/0000 | - | F002/1000 |
