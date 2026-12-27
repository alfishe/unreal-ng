#!/usr/bin/env python3
"""Writes empty stand-ins for the modules of the MiSTer ZX-Spectrum core that the port sweep does not need and
Verilator cannot take or does not need to build: the MiSTer framework's HPS link, video scaler and SD card
(sys/), and the General Sound card (its Z80 is the VHDL T80). Each stand-in keeps the module's own header and localparams, copied
from the core's source, so every port and parameter matches; the body drives nothing (outputs read as 0), except
hps_io's status word, which the testbench sets (it picks the machine and releases the power-on reset).

make_stubs.py <core checkout> <out dir>
"""
import os
import re
import sys

# module name -> source file in the core, and the body of the stand-in
STUBS = {
    # the testbench writes tb_status; a clocked copy, so the core sees the change at the next edge (an assign from a
    # variable written from C++ is not evaluated again)
    'hps_io': ('sys/hps_io.sv', '    reg [127:0] tb_status /*verilator public_flat_rw*/ = 0;\n'
                                '    always @(posedge clk_sys) status <= tb_status[$bits(status)-1:0];\n'),
    'video_mixer': ('sys/video_mixer.sv', ''),
    'video_freak': ('sys/video_freak.sv', ''),
    'sd_card': ('sys/sd_card.sv', ''),
    'ltc2308_tape': ('sys/ltc2308.sv', ''),
    'gs': ('rtl/gs.v', ''),
    # the floppy controller: its EDSK generate block names a register of another scope, which Quartus takes and
    # Verilator does not; no port of the sweep reaches it outside TR-DOS
    'wd1793': ('rtl/wd1793.sv', ''),
    # the SDRAM controller: a tristate data bus Verilator does not model; the sweep reads no memory
    'sdram': ('rtl/sdram.sv', ''),
}


def header(text, name):
    """The text from 'module <name>' to the ');' that closes its port list"""
    m = re.search(r'\bmodule\s+' + name + r'\b', text)
    if not m:
        raise SystemExit(f'module {name} not found')
    i = m.end()
    depth = 0
    while i < len(text):
        c = text[i]
        if text.startswith('//', i):
            i = text.index('\n', i)
            continue
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if depth == 0 and text[i + 1:].lstrip().startswith(';'):
                # the parameter list closes with ')' followed by '(', the port list with ');'
                return text[m.start():text.index(';', i) + 1]
        i += 1
    raise SystemExit(f'no end of the header of {name}')


def localparams(text, head):
    """The localparam declarations of the module's body: the header's port widths may use them"""
    start = text.index(head) + len(head)
    end = text.find('endmodule', start)
    body = text[start:end]
    return ''.join('    ' + m.group(0).strip() + '\n' for m in re.finditer(r'(?m)^\s*localparam\b[^;]*;', body))


def main():
    core, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    for name, (path, body) in STUBS.items():
        with open(os.path.join(core, path), encoding='latin-1') as f:
            text = f.read()
        head = header(text, name)
        # 'output reg' ports keep 'reg', so they read as 0 with nothing assigned
        with open(os.path.join(out, f'{name}_stub.sv'), 'w') as f:
            f.write(f'// Stand-in for {name} ({path} of the core), written by make_stubs.py\n')
            f.write('/* verilator lint_off UNDRIVEN */\n/* verilator lint_off UNUSEDSIGNAL */\n')
            f.write(head + '\n' + localparams(text, head) + body + 'endmodule\n')


if __name__ == '__main__':
    main()
