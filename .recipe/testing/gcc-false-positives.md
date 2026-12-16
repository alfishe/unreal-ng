# Recipe: a -Werror only one gcc (or one target) sees

Goal: a build fails with gcc's `-Wstringop-overflow`, `-Wfree-nonheap-object` or `-Warray-bounds` on one compiler
or one target only (a board's gcc, a newer gcc, the mingw cross build), and every other build is clean. Find out
whether it is the gcc false-positive family or a real defect, get the whole list of units it breaks, and turn the
warning off for exactly that compiler. No MCP / WebAPI call is involved. Policy and the current entries:
[cross-platform-compatibility.md#gcc-false-positives](../../docs/guidelines/cross-platform-compatibility.md#gcc-false-positives).

The case it was written on (2026-12-16): an aarch64 board with gcc 13 stopped at
`szxformat.cpp:105:21: error: writing 1 byte into a region of size 0 [-Werror=stringop-overflow=]`, on
`pages[page] = page` over a `std::vector<uint8_t>` of 8 to 64 elements. gcc 13 on x86-64, clang and MSVC compile
it clean; gcc 13 on aarch64 at `-O3` vectorizes the loop and warns on a path it cannot prove dead. Two more units
(unreal-asm `compress.cpp`, `sync/reader.cpp`) failed the same way after it.

## 1. False positive or a real defect

The family has a signature: "a region of size 0", offsets near 2^63 (`9223372036854775800`), "size between
9223372036854775817 and 7", "called on pointer '<unknown>' with nonzero offset", and the frames inside libstdc++
(`new_allocator.h`, `move.h`, `stl_vector.h`) with our code only in "inlined from". Read the line it names: if the
index or the size can really go out of range, it is a defect, fixed in the code. If the same unit compiles clean
with another gcc version or target at the same level, and the code is plain container use, it is the family.

## 2. Reproduce on a build host

The Linux build host has cross compilers (`aarch64-linux-gnu-g++-13`; `ls /usr/bin/*-g++*`). A unit's real command
is in a configured build directory's `build.ninja`: its `DEFINES`, `INCLUDES` and `FLAGS`. In your worktree
(`scratch/wt-<task>`), configure once with the cross compiler, a Qt-free core is enough:

```bash
cmake -S . -B scratch/arm -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc-13 -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++-13 \
    -DBUILD_QT_APPS=OFF -DENABLE_WEBAPI_AUTOMATION=OFF -DENABLE_MCP_AUTOMATION=OFF -DUNREAL_CCACHE=OFF
```

The WebAPI and MCP are off because the host has no aarch64 libuuid (drogon's configure stops on it). Keep the other
options at their defaults: `ENABLE_RECORDING=OFF` does not compile at all today (`recordingcontrol.cpp`'s unused
`OutputFile`, `cli-processor-analysis.cpp`'s `TemporalStatus`), on any compiler.

Then compile one unit, or all of them, with the command `build.ninja` gives it (no ninja run, nothing is linked;
`-o /dev/null`). The level matters: the family often shows at Release's `-O3` only.

```bash
python3 - scratch/arm 24 <<'EOF'
import re, subprocess, sys, concurrent.futures as cf
bdir, jobs = sys.argv[1], int(sys.argv[2])
s = open(bdir + "/build.ninja").read()
cxx = re.search(r"^CMAKE_CXX_COMPILER:\w+=(.*)$", open(bdir + "/CMakeCache.txt").read(), re.M)[1]
units = []
for m in re.finditer(r"\nbuild (\S+\.cpp\.o): CXX_COMPILER\S* (\S+\.cpp)[^\n]*((?:\n  [^\n]*)*)", s):
    v = dict(re.findall(r"\n  (\w+) = (.*)", m[3]))
    units.append((m[2], f"{cxx} {v.get('DEFINES', '')} {v.get('INCLUDES', '')} {v.get('FLAGS', '')} -c {m[2]} -o /dev/null"))
def run(u):
    r = subprocess.run(u[1], shell=True, cwd=bdir, capture_output=True, text=True)
    return u[0], r.returncode, r.stderr
with cf.ThreadPoolExecutor(jobs) as ex:
    for unit, rc, err in ex.map(run, units):
        if rc:
            kinds = sorted(set(re.findall(r"\[-Werror=[\w=-]+\]", err))) or [err.strip().splitlines()[-1][:120]]
            print(unit, *kinds)
EOF
```

A unit that fails on a missing header (a library the host has only for its own architecture: OpenSSL's
`opensslconf.h` for `hosttls.cpp`) is a limit of the host, not a result: say which ones in the report. With `-DTESTS=ON` the test units are compiled too.

## 3. Turn it off for that compiler only

In `core/src/CMakeLists.txt`, the gcc block: a condition on `CMAKE_CXX_COMPILER_VERSION` and, when one target only
misfires, `CMAKE_SYSTEM_PROCESSOR` (`^(aarch64|arm64|ARM64)$`). Never in general: the other compilers keep the
warning. Its comment names the compiler, the target, the level and the units; add the row to the table in
[cross-platform-compatibility.md](../../docs/guidelines/cross-platform-compatibility.md#gcc-false-positives).

Check it both ways, by the flags a configure gives the unit and by compiling it:

```bash
grep -A6 'szxformat.cpp.o: CXX' scratch/arm/build.ninja | grep FLAGS   # the -Wno-... are there
cmake -S . -B scratch/x86 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++-13 -DBUILD_QT_APPS=OFF
grep -A6 'szxformat.cpp.o: CXX' scratch/x86/build.ninja | grep FLAGS   # unchanged: the warnings stay on
```

The units that failed compile clean with the change and fail again without it (the A/B goes in the report), and
the usual `tools/build/build.sh` on the macOS and Linux build hosts stays at zero warnings. Remove `scratch/arm`
and `scratch/x86` with the worktree.
