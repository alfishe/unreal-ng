#!/usr/bin/env python3
"""Copies the core into the build folder in the form Verilator 5 takes, the logic unchanged:
- a net declaration that assigns an unpacked array (`wire [1:0] env[8][2] = '{...};`, which Quartus takes) becomes
  the declaration and a continuous assignment;
- a variable declared with an initializer inside an always block (`reg old_rst = 0;`: Quartus treats it as a power-up
  value, Verilator as a blocking assignment next to the block's non-blocking ones) loses the initializer; the
  variable starts at 0 (--x-initial 0), the non-zero ones are listed (edge detectors, idle until the first edge);
- build_id.v, which the Quartus flow writes, is written with a fixed date.

prepare_core.py <core checkout> <out dir>
"""
import os
import re
import shutil
import sys

ARRAY_NET = re.compile(r"(?m)^(\s*wire\s+(?:signed\s+)?(?:\[[^\]]*\]\s*)?)(\w+)((?:\s*\[[^\]]*\])+)\s*=\s*('\{.*?\});",
                       re.S)


LOCAL_INIT = re.compile(r"^(\s*(?:reg|logic|integer|int|bit)\b[^;=]*?)\s*=\s*([^;]+);")
TOKEN = re.compile(r"\b(always\w*|begin|end|fork|join)\b")


def strip_local_inits(text, path, nonzero):
    """Initializers of the declarations inside always blocks (begin / end depth counted from the always)"""
    out = []
    depth = 0
    in_always = False
    pending = False  # an always seen, its begin not yet
    for line in text.split('\n'):
        code = line.split('//')[0]
        if in_always and depth > 0:
            m = LOCAL_INIT.match(code)
            if m:
                value = m.group(2).strip()
                if not re.fullmatch(r"(?:\d+'[bhd])?0+|'0", value):
                    nonzero.append(f"{os.path.basename(path)}: {m.group(1).strip()} = {value}")
                line = m.group(1) + ';' + line[len(m.group(0)):]
        for t in TOKEN.findall(code):
            if t.startswith('always'):
                in_always, pending, depth = True, True, 0
            elif t in ('begin', 'fork') and in_always:
                depth += 1
                pending = False
            elif t in ('end', 'join') and in_always:
                depth -= 1
                if depth <= 0:
                    in_always = False
        out.append(line)
    return '\n'.join(out)


def main():
    core, out = sys.argv[1], sys.argv[2]
    if os.path.exists(out):
        shutil.rmtree(out)
    shutil.copytree(core, out, ignore=shutil.ignore_patterns('.git', 'releases', '*.rbf'))
    changed = 0
    nonzero = []
    for d, _, files in os.walk(out):
        for f in files:
            if not f.endswith(('.sv', '.v')):
                continue
            path = os.path.join(d, f)
            with open(path, encoding='latin-1') as h:
                text = h.read()
            text2 = strip_local_inits(text, path, nonzero)
            new, n = ARRAY_NET.subn(lambda m: f"{m.group(1)}{m.group(2)}{m.group(3)};\nassign {m.group(2)} = "
                                              f"{m.group(4)};", text2)
            if new != text:
                changed += n
                with open(path, 'w', encoding='latin-1') as h:
                    h.write(new)
    with open(os.path.join(out, 'build_id.v'), 'w') as h:
        h.write('`define BUILD_DATE "000000"\n')
    print(f"prepared {out}: {changed} array net declarations split")
    for line in nonzero:
        print(f"  non-zero initializer dropped: {line}")


if __name__ == '__main__':
    main()
