#!/usr/bin/env bash
# build.sh: Verilates the MiSTer ZX-Spectrum core (refs/ZX-Spectrum_MISTer, fetch-refs.sh) with the stand-ins of
# stubs/ and make_stubs.py, and links the port sweep (tb/portsweep.cpp) into build/portsweep. Needs Verilator 5.x and
# python3. Runs at half the logical cores, as the build slot would (a Linux build host; no builds on the owner's Mac)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
CORE="${MISTER_CORE:-$HERE/refs/ZX-Spectrum_MISTer}"
BUILD="$HERE/build"
VERILATOR="${VERILATOR:-verilator}"
JOBS=$(( $(nproc 2>/dev/null || sysctl -n hw.ncpu) / 2 )); JOBS=$(( JOBS < 1 ? 1 : JOBS ))

[[ -f "$CORE/ZX-Spectrum.sv" ]] || "$HERE/fetch-refs.sh"
mkdir -p "$BUILD"
python3 "$HERE/prepare_core.py" "$CORE" "$BUILD/core"
CORE="$BUILD/core"
python3 "$HERE/make_stubs.py" "$CORE" "$BUILD/stubs"

# The core's Verilog / SystemVerilog sources by its Quartus lists (files.qip, the jt12 list), without the VHDL ones
# (T80, tzxplayer, jt12.vhd: stand-ins) and the modules make_stubs.py replaces
mapfile -t SOURCES < <(python3 - "$CORE" <<'EOF'
import re, sys, os
core = sys.argv[1]
def qip(path, base):
    for line in open(os.path.join(core, path), encoding='latin-1'):
        line = line.replace('\r', '')
        m = re.search(r'(?:SYSTEMVERILOG|VERILOG)_FILE\s+(?:\[file join \$::quartus\(qip_path\)\s+)?"?([^\s"\]]+)', line)
        if m:
            yield os.path.join(base, m.group(1))
skip = {'rtl/gs.v', 'rtl/wd1793.sv', 'rtl/sdram.sv'}  # make_stubs.py replaces them
files = [f for f in qip('files.qip', '') if f not in skip] + list(qip('rtl/jt12/jt03.qip', 'rtl/jt12'))
for f in files:
    print(os.path.join(core, f))
EOF
)

cd "$BUILD"
"$VERILATOR" --cc --exe --build -j "$JOBS" -O2 --x-assign 0 --x-initial 0 \
    --public-flat-rw -Wno-fatal -Wno-lint -Wno-style -Wno-MULTIDRIVEN -Wno-PINMISSING -Wno-PROCASSWIRE \
    --top-module emu -Mdir "$BUILD/obj" -o "$BUILD/portsweep" \
    -I"$CORE" -I"$CORE/rtl" -I"$CORE/rtl/jt12" -I"$CORE/sys" \
    -CFLAGS "-std=c++17 -O2" \
    "${SOURCES[@]}" "$BUILD"/stubs/*.sv "$HERE"/stubs/*.sv "$HERE/tb/portsweep.cpp" > "$BUILD/verilator.log" 2>&1 \
    || { grep -E '%Error' "$BUILD/verilator.log" | head -40; exit 1; }
echo "built $BUILD/portsweep"
