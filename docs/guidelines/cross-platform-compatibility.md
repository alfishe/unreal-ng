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
3. If it is a false positive of the compiler itself on plain standard library code, see the next section.

### Warning levels

`core/src/CMakeLists.txt` sets them for core and the libraries declared under it (coordinator, recording,
controllers, swsignature); the other targets take the same flags from `cmake/UnrealWarnings.cmake`
(`unreal_warnings(<target>...)`, PRIVATE):

| Compiler | Level | Errors |
|----------|-------|--------|
| gcc, clang | `-Wall -Wextra` | `-Werror` |
| MSVC | `/W3` | no `/WX`: the zero-warnings rule above, checked before landing |

MSVC's `/W3` warns about every implicit narrowing conversion, which gcc and clang leave alone without `-Wconversion`:
C4244 (`uint64_t` to `uint32_t`, `double` to `int`, `uint16_t` argument to a `uint8_t` parameter), C4267 (`size_t` to
a smaller type), C4305 (`double` constant to `float`), C4018 (signed / unsigned compare after promotion). Code that
narrows on purpose says so: `static_cast<uint32_t>(frame_counter)`, an integer literal `3'500'000` for a
`size_t` constant instead of `3.5 * 1'000'000`. A cast to the type the value goes to anyway changes nothing in the
generated code (the 2026-12-22 cleanup of 119 sites left every clang object byte for byte the same in its
instructions); if a value can really be out of range, fix the type instead.

Third-party libraries keep their own level: the `/W3` is set after their `add_subdirectory` calls (an inherited
level would clash with theirs: D9025 "overriding '/W3' with '/W4'"), and the vendored sources compiled into core
itself turn off only the codes they trip, per file (lodepng). `unreal_warnings` goes on our targets only, never on a
vendored library's, and a vendored header our code includes is a `SYSTEM` include (sol2), so its warnings stay out of
our build.

| Covered | Not yet (MSVC `/W1`; gcc / clang without `-Wall`, or a set of their own) |
|---------|-------------------------------------------------------------|
| core/src, core/automation (all planes but Python), apps/unreal-runner, companions/streamdeck, unreal-qt (the app, unreal-qt-tests, hud-core-tests, crt-render, unreal-gui-catalogue), unreal-videowall, unreal-screen-viewer, debuggers/qt (adapter, plane, unreal-debugger), core-tests (the test sources, `core/tests/*`; googletest is a SYSTEM include), apps/ttd-studio (the library, the program, unreal-ttd-studio-tests) | a set of their own: guicontrol (the same plus `/WX`), shared/websocket (`/W4`, no `-Werror`), debuggers/tui (frozen); eCat3's views in debuggers/qt (vendored) |

Unused parameters are commented out (`const HttpRequestPtr& /*req*/`). Winsock takes `int` lengths where POSIX takes
`size_t`: `static_cast<SocketLength>(...)` (`core/automation/cli/include/platform-sockets.h`) is explicit on Windows
and a no-op on POSIX. An aggregate initialized without its last members (`Row{icon, label, value, picker, activate}`)
gives those members a default member initializer (`std::function<void(int)> adjust{};`): gcc and clang then say
nothing about them. A vendored implementation compiled inside one of our files (miniaudio's in `soundmanager.cpp`)
turns off the one warning it trips around its `#include` (`#pragma GCC diagnostic push` / `pop`). Vulkan's idiom
`VkFoo info{VK_STRUCTURE_TYPE_FOO}` zero-fills the rest of the struct on purpose: gcc's
`-Wmissing-field-initializers` is off for `unreal-qt/src/gpu/vulkan*.cpp` only (`unreal-qt/CMakeLists.txt`).

### GCC false positives

gcc's `-Wstringop-overflow`, `-Wfree-nonheap-object` and `-Warray-bounds` are not checks of the source: they run
after inlining and vectorization, on the paths the optimizer made and cannot prove dead. On plain `std::vector` /
`std::string` code some gcc versions report impossible paths (the PR108247 family). The message gives it away: "a
region of size 0", an offset near 2^63 (`9223372036854775800`), "between 9223372036854775817 and 7", a frame inside
libstdc++ (`new_allocator.h`, `move.h`, `_M_realloc_append`) and none in our code. The same unit compiles clean with
clang, MSVC and other gcc versions or targets.

Such a warning is turned off in `core/src/CMakeLists.txt` (or the one target's CMakeLists) for exactly the compiler
that misfires, never in general:
the others keep it, and a real overflow still fails their builds. Each entry names the compiler, the target, the
optimization level and the units it was seen on.

| gcc | Target | Level | Off | Seen on |
|-----|--------|-------|-----|---------|
| 14+ | any | `-O3` | `-Wfree-nonheap-object`, `-Wstringop-overflow` | std::vector growth: `foldertapebuilder.cpp`, `portdecoder.cpp` (mingw cross build) |
| 14+ | any | `-O2` | `-Warray-bounds` stays a warning, not an error | std::string concatenation, `std::copy` (RelWithDebInfo) |
| 13 | aarch64 | `-O3` | `-Wfree-nonheap-object`, `-Wstringop-overflow` | loops over a `std::vector<uint8_t>` it vectorizes: `szxformat.cpp` (`PagesOf`), unreal-asm `compress.cpp` (`std::reverse`) and `sync/reader.cpp`; gcc 13 on x86-64 is clean |
| 13+ | any | `-O3` | `-Warray-bounds`, for `automation_lua` only (`core/automation/lua/CMakeLists.txt`) | sol2 inlined into the bindings: `table.get<sol::optional<std::string>>("key")` reads "partly outside array bounds of 'const char [6]'" at `sol.hpp`'s `lua_getfield(L, tableindex, &key[0])` (gcc 13 x86-64, MinGW gcc 16); a middle-end warning, so the `SYSTEM` include does not hide it |

A new compiler or target fails this way: reproduce it on a build host (the Linux build host has the aarch64 cross
gcc), compile every unit with it to get the whole list, and add a row here and a condition there that covers only
it. Recipe: [`.recipe/testing/gcc-false-positives.md`](../../.recipe/testing/gcc-false-positives.md). A real defect
(an index past the end, a freed pointer) is fixed in the code, not here: the test is that the same unit, unchanged,
compiles clean with the other compilers and the paths the message names cannot happen.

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

## Optional builds CI does not make
CI builds the default options only. A variant nobody compiles rots: an `#ifdef` around a feature hides code that no
longer compiles, a helper only the feature used turns into an unused-function error, an include ends up inside the
wrong `#ifdef`. Such a variant is built by hand, now and then and after a change near the feature, zero warnings and
its tests green, like the default build:

| Option | When to build it | How |
|---|---|---|
| `-DENABLE_RECORDING=OFF` (no encoders, no recording UI) | every few weeks; after a change in recording code, an `#ifdef ENABLE_RECORDING` site, recording UI or a test that records | [`.recipe/testing/recording-off-build.md`](../../.recipe/testing/recording-off-build.md) |

The owner decided against a CI job for it (2026-12-16). A fix for such a build leaves the default build unchanged.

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
