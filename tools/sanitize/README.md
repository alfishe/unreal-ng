# tools/sanitize

Instruments for memory, thread and lifetime bugs. The method: [`docs/testing/sanitizers.md`](../../docs/testing/sanitizers.md).

| Script | What it does |
|:--|:--|
| `configure.sh asan\|tsan` | One-time configure of `cmake-build-asan` (address + undefined; Linux: address alone) or `cmake-build-tsan` with the CMake option `-DSANITIZE=<list>` (`cmake/Sanitize.cmake`; any configure takes it); build with `BUILD_DIR=... tools/build/build.sh <target>` |
| `full_run.py tsan\|asan\|plain [--binary core-tests\|unreal-qt-tests] [--shards N] [--no-build] [--filter F]` | A full run of `core-tests` (or `unreal-qt-tests`, offscreen): configures and builds the sanitizer tree, runs the shards at once in the test pool, prints one summary (shard exit codes, failed tests, report sites with counts, UBSan errors, TSan suppressions matched); logs and `summary.txt` in `scratch/sanitize/<san>-full/` (`<san>-qt/`). Exit 0 only when clean. Start it detached (`nohup`), it takes tens of minutes. A flake: `--filter F --copies M --repeat N` runs M copies of the filtered tests at once, each N times, and adds passes / failures per test (`scratch/sanitize/<san>-repeat/`). `plain` does the same on the release build of `test.sh` (no sanitizer, the tests' own time scale): a flake that needs many processes at the release build's speed |
| `stress_round.sh <seconds> <tag> [build-dir]` | Builds the sanitizer `unreal-qt`, runs it headless on port 8190, drives it with `webapi_stress.py`, reports the finding / hang / survival; output in `scratch/sanitize/<tag>/` |
| `webapi_stress.py <port> <seconds> <workers>` | The WebAPI load: workers create, run, read, model-switch and delete instances; two neighbours keep running |
| `ips_stacks.py <report.ips> \| --list` | A macOS crash report as text: exception, sanitizer runtime or not, crashed thread, project threads |
| `lsan.supp`, `tsan.supp` | Suppressions for leaks and races outside our code (`LSAN_OPTIONS` / `TSAN_OPTIONS=suppressions=...`), each with the test that shows it |
| `ubsan.supp` | UBSan suppressions for two patterns of the test sources only (packed fields in `EXPECT_EQ`, CUT downcasts); `full_run.py asan` passes it |
| `valgrind.sh [--filter EXPR] [--origins] [--no-build]` | valgrind memcheck over `core-tests` in the CI Linux image, the short profile (`valgrind-exclude.txt`, `valgrind.supp`, `UNREAL_TEST_TIME_SCALE=20`); results in `scratch/valgrind/<date>/summary.txt` |
