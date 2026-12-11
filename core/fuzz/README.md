# libFuzzer targets of the loaders

Coverage-guided fuzzing of every file loader that reads a file without a machine: the disk image formats of
unreal-disk and the core's tape, replay and snapshot-container loaders. An input may be refused; it must not crash,
hang, leak or read out of bounds (ASan and UBSan watch every run).

| Targets | Entry | Executables |
|---------|-------|-------------|
| `trd scl hobeta fdi udi td0 dsk mgt img rawpc pro mb02 mdos hfe scp hdd` | [`unreal-disk/fuzz/fuzzone.h`](../src/3rdparty/unreal-disk/fuzz/fuzzone.h) | `unreal-disk-fuzz-<target>` |
| `tap tzx rzx spg zxp nex` | [`fuzzone.h`](fuzzone.h) | `unreal-core-fuzz-<target>` |

A disk target parses the input with its format driver, writes the image back where the driver writes in memory,
mounts every volume DiskFs finds on it, lists each one whole, reads its files (the first 256) and, on a volume that takes
one, writes and deletes a file. `hdd` takes the input as a hard disk or card (MBR, FAT, the hard disk file systems).
A core target parses (`tap`, `tzx`: `LoaderTapeBase::Load`; `rzx`: `RzxReader::Parse`, then `RzxWriter::Write`;
`spg`: `LoaderSPG::Parse` and `BuildSnapshotImage`; `zxp`: `LoaderZXP::ParseBuffer`; `nex`: the header).
Not here yet: the loaders that need a machine to load into (`.sna`, `.z80`, `.szx`, a NEX's banks).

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
image: `FatVolumeReader::Find` reads a directory's whole cluster chain on every lookup, and the entry looks up each
of 256 files twice. Bounded by the image's size, not a hang; open (below).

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

## Open

- `hdd`, `rawpc`: a FAT directory read whole on every path lookup (`FatVolumeReader::Find`): a hostile image of 1-2 MB
  costs up to 2.1 s for 256 files read through `DiskFs` (2026-12-11). A cache of the directories read would make it
  linear; worth it only with an A/B on real images.
- The loaders that need a machine (`.sna`, `.z80`, `.szx`, a NEX's banks) have no target yet.
