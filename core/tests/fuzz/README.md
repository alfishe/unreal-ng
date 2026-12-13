# libFuzzer targets of the loaders and the floppy controllers

Coverage-guided fuzzing of every file loader that reads a file without a machine: the disk image formats of
unreal-disk and the core's tape, replay and snapshot-container loaders; of the snapshot loaders into machines; and of
the floppy controllers, WD1793 and uPD765, under port traffic. An input may be refused; it must not crash, hang, leak or
read out of bounds (ASan and UBSan watch every run).

| Targets | Entry | Executables |
|---------|-------|-------------|
| `trd scl hobeta fdi udi td0 dsk mgt img rawpc pro mb02 mdos hfe scp hdd` | [`unreal-disk/tests/fuzz/fuzzone.h`](../../src/3rdparty/unreal-disk/tests/fuzz/fuzzone.h) | `unreal-disk-fuzz-<target>` |
| `tap tzx rzx spg zxp nex szx`, into machines `sna z80 szxload nexload spgload` | [`fuzzone.h`](fuzzone.h) | `unreal-core-fuzz-<target>` |
| controllers `wd1793 upd765` | [`fdcfuzz.h`](fdcfuzz.h) through [`fuzzone.h`](fuzzone.h) | `unreal-core-fuzz-<target>` |

A disk target parses the input with its format driver, writes the image back where the driver writes in memory,
mounts every volume DiskFs finds on it, lists each one whole, reads its files (the first 256) and, on a volume that takes
one, writes and deletes a file. `hdd` takes the input as a hard disk or card (MBR, FAT, the hard disk file systems).
A core target without a machine parses (`tap`, `tzx`: `LoaderTapeBase::Load`; `rzx`: `RzxReader::Parse`, then
`RzxWriter::Write`; `spg`: `LoaderSPG::Parse` and `BuildSnapshotImage`; `zxp`: `LoaderZXP::ParseBuffer`; `nex`: the
header; `szx`: `SzxReader::Parse` and `LoaderSZX::BuildImage`). The machine targets load into machines made once per
process and kept (an input loads over what the last one left, as a user's next file does): `sna`, `z80`, `szxload`
through `Emulator::ApplySnapshotData` on a 48K, a 128K, a Pentagon, a +3 and a Scorpion (the plan refuses what a model
cannot hold, another commits it), `nexload` through `LoaderNex::Load` on a Next, `spgload` through `LoaderSPG::Commit`
on a TS-Conf. `corefuzz::Release()` removes them (the replay test does: core-tests checks for leaked emulators).

The controller targets read the input as a stream of choices, a byte or a few per choice, one step after another until
it ends: what a Z80 program can do to the controller's ports (any command byte or whole commands with their
parameters, register values, drive / side / density selections, DRQ or execution-phase service, time passing from one
byte cell to three revolutions), TTD state round trips in the middle of a command, disk swaps and ejects with the old
image freed, write-protect tabs, a reset, a debugger's register reads, host reads and writes of the image under a
running command, damaged sectors (a byte of an ID field, a data mark, data or a CRC changed or made weak). `wd1793`:
the Beta 128 ports, three TR-DOS disks, or (one input in four) the MGT +D's WD1772 with two MGT disks; `upd765`: the
+3's #2FFD / #3FFD and motor bit, two disks of +3DOS, TR-DOS, MGT or no format. Each input builds its
controller, drives and images anew. Every 64 steps and at the end each image must hold its sector index inside its
own track streams and at most 86 cylinders; one that does not aborts with what broke. The same steps, from a seeded
mt19937 instead of an input, are the long-tier tests `WD1793_Fuzz_Test` and `UPD765_Fuzz_Test` (seeds:
`UNREAL_FDC_FUZZ_*`, [environment variables](../../../docs/emulator/environment-variables.md)). These targets have no
seed files: libFuzzer starts from nothing, inputs up to 4 KB (about a thousand steps).

## Running

```bash
tools/fuzz/run.py                              # configure once, build, 10 minutes on every target at once
tools/fuzz/run.py --minutes 60 --fork 2 tzx    # one target, an hour, two processes
tools/fuzz/run.py --no-build --replay          # the saved inputs of testdata/fuzz/ through the fuzz build
```

On a Linux build host (it runs 22 targets side by side). The build directory `cmake-build-fuzz`: clang,
`-DSANITIZE=address,undefined,fuzzer-no-link -DUNREAL_FUZZ=ON`, no automation and no Qt. Linux: clang 18 does not parse
gcc 16's libstdc++, `run.py` points it at the newest gcc it parses (`--gcc-install-dir`). macOS: Homebrew's clang (Apple's
has no libFuzzer runtime). unreal-disk alone, standalone: `cmake -S core/src/3rdparty/unreal-disk -B <dir>
-DCMAKE_CXX_COMPILER=clang++ -DUNREAL_DISK_FUZZ=ON` (the library built again with the fuzzer's instrumentation).

Per target in `scratch/fuzz/<target>/`: `seeds/` (the files of its format in `testdata/`; HFE and SCP converted from
TRD by zxdisk), `corpus/` (what libFuzzer kept; it grows run after run), `artifacts/`, `log.txt`. The summary groups
the artifacts by their failure and first frame and gives a command to reproduce each. A `slow-unit-` artifact (an
input over 10 s, under the 20 s limit) is listed, not counted as a failure: the instrumented build runs several times
slower. 2026-12-11: 4-9 s under ASan for 1-2 MB images, the same inputs through the same entry without sanitizers at
most 2.1 s (`hdd`; `rawpc` 0.5 s, `hfe` 0.3 s). The `hdd` and `rawpc` ones are FAT volumes whose directories span the
image: `FatVolumeReader::Find` read a directory's whole cluster chain on every lookup, and the entry looks up each
of 256 files twice. Bounded by the image's size, not a hang. DiskFs now keeps the directories a lookup walks until its
reader opens again (`FatVolumeReader::CacheDirectories`): reading every file of real HDD / SD images in one session
reads under 4 % of its sectors for lookups instead of up to 54 % (NedoOS, Sprinter, Next and TS-Conf images, 2026-12-11).

## A finding

1. Reproduce: `cmake-build-fuzz/bin/<binary> <artifact>` prints the sanitizer's report.
2. Minimize: `<binary> -minimize_crash=1 -runs=10000 <artifact>` (a leak or UBSan: `-exact_artifact_path=<out>`).
3. Fix it in the loader (unreal-disk: the Python mirror `tools/diskconverter` too when it computes the same thing,
   then its tests and `tools/verification/disk/parity.py`).
4. Put the minimized input in `testdata/fuzz/<unreal-disk|core>/<target>/`, named after the fault:
   `unreal-disk-tests` (`FuzzReplay_Test`) and `core-tests` (`LoaderFuzzReplay_Test`) run every input there through
   the same entry in every test run, the sanitizer builds included.

## Found

| Date | Target | Fault | Input |
|------|--------|-------|-------|
| 2026-12-11 | `tzx` | Hardware type block (#33): a type past the last group walked off the end of the name table (ASan global-buffer-overflow) | `testdata/fuzz/core/tzx/hardware-type-past-table` |
| 2026-12-11 | `scp` | a flux interval of seconds: the PLL's error times its gain overflowed 32 bits (UBSan) | `testdata/fuzz/unreal-disk/scp/flux-interval-overflow` |
| 2026-12-11 | `z80` | a v2 / v3 file naming a page twice: the earlier block's staging buffer leaked (LSan) | `testdata/fuzz/core/z80/page-named-twice` |
| 2026-12-11 | `z80` | a v3 file ending inside the extended header it declares: the #1FFD byte read past the end (ASan heap-buffer-overflow) | `testdata/fuzz/core/z80/v3-header-past-end` |

