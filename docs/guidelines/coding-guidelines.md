# Unreal-NG Coding Guidelines

## File Naming
- All source and header files should be strictly lowercase.
- Do NOT use underscores in filenames (e.g., use `testpathhelper.h` instead of `test_path_helper.h`).

## Paths in Documentation and Scripts
- Reference repository files **relative to the repository root only** — never with machine-specific absolute paths (documentation, Python, and code comments alike).
- Python scripts must compute the root at runtime (`REPO_ROOT = Path(__file__).resolve().parents[N]`) instead of hardcoding it — this works from any working directory.
- Local collections outside the repo are written as placeholders: `<emulators>` (reference emulator checkouts),
  `<zx-data>` (ZX hardware, software and documentation collection), `<archive>` (offline archive), `<projects>`
  (sibling projects). No host names, host roles, LAN addresses or per-host timings in committed files.
- In GUI code use platform APIs (e.g., `QStandardPaths::writableLocation()`) instead of hardcoded user directories.
- To detect and repair leaks, run `python3 tools/fix-absolute-paths.py` (dry run over tracked markdown by default; add `--ext py --apply` to widen and write). Supports `--root` to also strip historical mount points of this checkout.
- In Markdown prose and tables put `$hex` addresses in code spans: GitHub renders a pair of `$` as inline math. Fenced blocks and mermaid labels are safe.

## C++ Conventions
- **Methods/Functions**: Use `PascalCase` (e.g., `GetExecutableDir()`).
- **Variables/Fields**: Use `camelCase` (e.g., `framebufferDigest`, `tStates`).
- **Private Member Variables**: Prefix with an underscore (e.g., `_emulator`, `_context`).
- **Qt moc**: a source whose header declares `Q_OBJECT` / `Q_GADGET` / `Q_NAMESPACE` ends with
  `#include "moc_<header name>.cpp"`. AUTOMOC then compiles that moc with the source; otherwise it lands in the
  target's `mocs_compilation.cpp`, one file of all the target's mocs, rebuilt whole when any of those headers changes.

## Testing Conventions
- **Test Classes**: Use the pattern `ClassName_Test` (e.g., `WD1793_Test`).
- **Test Setup**: Use the `CUT` (Class Under Test) pattern for exposing internal state in tests without polluting the public API.
- **File System/Paths**: Use `TestPathHelper::GetTestDataPath()` for fixtures and `TestPathHelper::GetTestScratchPath()` for outputs. Ensure all test artifacts go to `scratch/`.

## Performance & Memory Management
- **Hot paths**: a feature must cost nothing for machines that do not use it; several rare checks on one hot path become one combined gate; every hot-path change gets an A/B benchmark. Patterns, procedure and a worked example: [performance-guidelines.md](performance-guidelines.md).
- **Large POD Buffer Allocation**: Avoid `std::vector<T>::resize(n, 0)` for multi-megabyte buffers of trivial/POD types. Under unoptimized or Debug builds (`-O0`), standard library implementations (`libc++`, `libstdc++`) execute scalar per-element copy-construct loops (costing ~50–60 ms per 24 MiB array). Prefer value-initialized array allocation (`new T[n]()` / `std::make_unique<T[]>` or specialized zero-init buffers like `ZeroInitBuffer`) which standard C++ guarantees lowers to kernel zero-fill/`calloc`/`memset` across all optimization levels.
- **Bulk Memory Zeroing**: Use vectorized `std::memset` for large POD arrays instead of `std::fill`, which can remain a scalar loop under unoptimized compilation.
- **Deallocation**: Avoid `std::vector<T>().swap(v)` idioms that create and discard temporary vector objects; prefer explicit ownership primitives (`std::unique_ptr<T[]>::reset()`).
- **Lazy Buffer Allocation**: Profiling and diagnostic subsystems (e.g., memory tracking, trace buffers) must allocate counters lazily upon feature activation and release them promptly when deactivated.

## General Architecture
- **Video colors**: every recording path writes BT.709 limited range YUV tagged BT.709 matrix and primaries, limited
  range, sRGB transfer (`iec61966-2-1`): untagged or BT.601 files play washed out, a BT.709 transfer tag makes macOS
  show mid-tones lighter. RGB -> YUV goes through `FrameScaler` (its BT.709 constants); ffmpeg graphs end with
  `FrameScaler::FfmpegColorTags` (ffmpeg 7+ ignores `-color_primaries` / `-color_trc` for frames from a raw pipe).
  A new encoder path is checked with `tools/verification/recording/colors.py`.
- **GUI Decoupling**: Keep `core/` completely decoupled from `unreal-qt/`. The core must remain headless and platform-agnostic.
- **Instance lifetime in the GUI**: an instance can be removed from any thread (WebAPI, CLI, MCP) at any moment. A
  removal retires it (stopped, refuses execution and changes) and the last `shared_ptr<Emulator>` holder frees it.
  So GUI code gets the instance from `EmulatorBinding` (`emulator()`, `context()` for the current handler) or holds a
  `std::shared_ptr<Emulator>` of its own, and **never stores `Emulator*` or `EmulatorContext*` in a member** - keep an
  instance id instead when only identity matters. `tools/verification/gui-instance-reads.sh` enforces this in CI; a
  reviewed exception carries `// lifetime-ok: <why>` on its line. A holder must let go when the GUI unbinds (a
  removed instance still held after 10 s is logged). `ContextLease` means "the machine is live, not being removed":
  take one before changing the machine, not for memory safety. Design:
  `docs/inprogress/2026-10-10-gui-instance-lifetime`.
- **Cross-Platform Compatibility**: Use `<filesystem>` for path manipulation to handle `/` and `\` transparently across macOS, Linux, and Windows.
