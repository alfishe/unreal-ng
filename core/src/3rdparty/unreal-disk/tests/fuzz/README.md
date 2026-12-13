# libFuzzer targets of unreal-disk

`unreal-disk-fuzz-<target>`: one per format driver and `hdd` (the input as a hard disk), all through
[`fuzzone.h`](fuzzone.h): parse, write back, mount, list, read, write. Built by `-DUNREAL_DISK_FUZZ=ON` with clang,
standalone or in the emulator's fuzz build (`-DUNREAL_FUZZ=ON`). Running, findings, the saved inputs that
`unreal-disk-tests` replays (`tests/fuzzreplay_test.cpp`, `testdata/fuzz/unreal-disk/`): `core/tests/fuzz/README.md` of the
unreal-ng repository.
