# Cross-Platform & Compiler Compatibility

Unreal-NG is a heavily cross-platform project that must compile cleanly and function identically across all supported operating systems and compiler toolchains. 

## Supported Platforms
We officially support three primary platforms:
1. **Windows** (x86_64, ARM64)
2. **macOS** (Apple Silicon / ARM64, Intel / x86_64)
3. **Linux** (x86_64, ARM64)

## Supported Compilers
The codebase is validated against multiple modern C++ compilers to ensure standard compliance. You must ensure your code compiles on all of them:
- **GCC** (Linux/MinGW)
- **Clang** (macOS/Linux)
- **MSVC** (Windows)
- **MinGW** (Windows cross-compilation)

## Zero Warnings Policy
We enforce a strict **zero-warnings** policy. All builds must compile without triggering any compiler warnings across all supported toolchains. If a warning appears:
1. Fix the underlying issue rather than suppressing it.
2. If it is a false positive from a 3rd-party library, isolate the include and suppress the warning only around that specific include block.

## Verifying the Linux Build Locally
GitHub Actions builds with gcc inside a Docker image; gcc and libstdc++ are stricter than Apple clang
(a missing `#include <algorithm>` or a deprecated enum-to-enum operation compiles fine on macOS and
fails on Linux). Reproduce that build on any machine with Docker:

```bash
docker/linux/build.sh --test          # build core-tests and run them, host-native architecture
docker/linux/build.sh --platform amd64   # force x86_64 (emulated on Apple Silicon: slow)
```

The image is multi-arch and runs natively by default, so there is no emulation cost. Details:
[`docker/linux/README.md`](../../docker/linux/README.md). Windows cross-builds use `docker/windows/`.

## Development Guidelines
- **Path Handling**: Never hardcode `\` or `/` for file paths. Always rely on `std::filesystem::path` and its overloaded `/` operator to naturally build paths.
- **Platform-Specific Code**: Try to avoid platform-specific `#ifdef` macros (e.g., `#ifdef _WIN32` or `#ifdef __APPLE__`) unless absolutely necessary (like OS-specific system calls). Abstract platform-specific logic behind common interfaces.
- **Data Types**: Use explicit fixed-width integer types (`uint8_t`, `uint16_t`, `uint32_t`, etc.) from `<cstdint>` instead of ambiguous types like `int` or `long` to guarantee size consistency across 32-bit and 64-bit platforms.
- **Names `windows.h` takes**: `far`, `near`, `min`, `max`, `small`, `interface` and the like are macros on MSVC;
  a variable or field with such a name breaks the Windows build only (`farCycle`, `nearFrame`, not `far`, `near`).
- **One side effect per expression**: the order of two side-effecting calls in one expression is unspecified and
  MSVC evaluates the right one first (`rd(sp) + 0x100 * rd(sp + 1)` changed a Z80 bus phase). One read per statement.
- **No `requires` probes of private members**: `requires(Card& c) { c.privateHook(); }` in a befriended class
  template is false under MSVC 2019 (a fast path compiled out silently). Use a public constexpr mark.
- **No `\u` escapes inside raw string literals**: MSVC 2019 expands them.
- **Guard `__builtin_*`**; never tell identical empty functions apart by address (`/OPT:ICF` folds them).
- MSVC 2019 `/O2` miscompiled `(uint16_t)(size_t + (int8_t)u8)` (zero-extended): keep such arithmetic in a typed
  local. C4244 / C4267 also fire for int literals into `uint8_t` through `std::fill` / `make_unique` / `pair`.
- **Tests on Windows**: NTFS 8.3 aliases (`README~1.TXT` may be another file), `resize_file` allocates on NTFS (use
  `testfiles::ResizeSparse`), a refused loopback connect takes about 2 s, a read-only stream answers a seek inside its
  buffer from the buffer, a lower-case drive letter in the cwd breaks path equality.
- **Standard Library**: Stick to the C++ standard library. Avoid POSIX-only or Windows-only APIs.
- **Sockets and child processes**: every raw socket (listening and accepted) gets `setSocketNoInherit`
  (`platform-sockets.h`: close-on-exec, or not inheritable on Windows), and a process the emulator starts gets only
  the descriptors meant for it: `Subprocess` closes the rest in the child (Windows: a handle list), `Child` spawns with
  `POSIX_SPAWN_CLOEXEC_DEFAULT` (macOS), `addclosefrom_np` (glibc 2.34+) or a handle list (Windows). An inherited
  listening socket outlives the emulator in a child left behind: an ffmpeg once kept the CLI, GDB, DeZog and ZRCP
  ports taken, and their connections timed out. A stream into a child is an anonymous pipe whose reader end the child
  inherits (`NamedPipe` on Unix, read as `pipe:N`), never a FIFO opened by name: an ffmpeg blocked in a FIFO's
  `open()` waited for good when the emulator died before its writer came.

By maintaining strict compatibility across these diverse environments, we ensure Unreal-NG remains universally accessible and robust.
