#!/usr/bin/env python3
"""Build MOONPLAY.EXE, a VGM player for a MoonSound in an ISA slot of the Sprinter (moonplay.asm).

    moonbuild.py -o MOONPLAY.EXE [--sjasmplus PATH]

The assembler is sjasmplus 1.20+ (--sjasmplus, $SJASMPLUS, or on PATH). The EXE is the 22-byte DSS header ("EXE", 0; +4
code offset #16; +#10 load, +#12 start, +#14 SP) and the code from #8100.
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LOAD = 0x8100
HEADER_SIZE = 0x16


def find_sjasmplus(given):
    for cand in (given, os.environ.get("SJASMPLUS"), shutil.which("sjasmplus")):
        if cand and os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    raise SystemExit("sjasmplus not found: give --sjasmplus PATH or set SJASMPLUS")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--sjasmplus")
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(args.output))) as work:
        raw, sym = os.path.join(work, "moonplay.bin"), os.path.join(work, "moonplay.sym")
        res = subprocess.run([find_sjasmplus(args.sjasmplus), "--nologo", "--msg=war", f"--raw={raw}", f"--sym={sym}",
                              os.path.join(HERE, "moonplay.asm")], capture_output=True, text=True)
        if res.returncode or res.stdout.strip() or res.stderr.strip():
            raise SystemExit(res.stdout + res.stderr)
        with open(raw, "rb") as f:
            code = f.read()
        with open(sym) as f:
            symbols = {m.group(1): int(m.group(2), 16) for m in re.finditer(r"^(\S+): EQU 0x([0-9A-Fa-f]+)", f.read(), re.M)}
    header = b"EXE\0" + struct.pack("<I", HEADER_SIZE) + bytes(8)
    header += struct.pack("<HHH", LOAD, symbols["Start"], symbols["StackTop"])
    with open(args.output, "wb") as f:
        f.write(header + code)
    print(f"{args.output}: {len(header) + len(code)} bytes, #{LOAD:04X}-#{symbols['CodeEnd'] - 1:04X}")


if __name__ == "__main__":
    main()
