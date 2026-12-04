#!/usr/bin/env python3
"""Write companions/streamdeck/lib/src/zxkeys_table.inc: what each ZX Spectrum key enters in every cursor mode and
shift, read from the 48K ROM's own key tables the way its K-DECODE routine ($0333) reads them.

    gen_zxkeys.py [--rom data/rom/48.rom] [--out companions/streamdeck/lib/src/zxkeys_table.inc]

The ROM's tables (the 48K ROM, Sinclair 1982):
  $0205 the main table, 40 keys in the matrix order the scan gives (B H Y 6 5 T G V ...)
  $022C E mode letters, no shift          $0246 E mode letters, a shift
  $0260 CAPS SHIFT + digit 0..9 (the editing codes)
  $026A SYMBOL SHIFT + letter (K, L, C)   $0284 E mode, SYMBOL SHIFT + digit
and the code of K-DECODE: K mode letters are tokens (letter + $A5), L lower case, C (FLAGS2 bit 3) and CAPS SHIFT upper
case; SYMBOL SHIFT + digit is the digit - $10 ('2' -> '@', '0' -> '_'); E mode digits are colour codes (no shift
PAPER n, CAPS SHIFT INK n, 8 / 9: BRIGHT / FLASH 0 / 1, the editor's KEY-CONTR at $10FA and $10D1); G mode digits
1..8 are the block graphics (a shift: inverted), 9 GRAPHICS, 0 DELETE, letters + $4F (A..U the UDGs).
"""
import argparse
import os

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."))

CONTROL = {0x04: "TRUE VIDEO", 0x05: "INV VIDEO", 0x06: "CAPS LOCK", 0x07: "EDIT", 0x08: "LEFT", 0x09: "RIGHT",
           0x0A: "DOWN", 0x0B: "UP", 0x0C: "DELETE", 0x0D: "ENTER", 0x0F: "GRAPHICS"}
# characters of the Spectrum set the deck font draws under another byte (sdb/draw.h): pound, copyright
SPECIAL = {0x60: "\\x01", 0x7F: "\\x02"}
COLOURS = ["BLACK", "BLUE", "RED", "MAGENTA", "GREEN", "CYAN", "YELLOW", "WHITE"]


def tokens(rom):
    out, cur, i = [], "", 0x0095
    while len(out) < 92:  # the "?" of $A4, then RND ($A5) .. COPY ($FF)
        b = rom[i]
        i += 1
        cur += chr(b & 0x7F)
        if b & 0x80:
            out.append(cur)
            cur = ""
    return {0xA4 + n: t for n, t in enumerate(out)}


def text(code, toks):
    """What a code of the Spectrum set reads as on a key (a C string literal body)."""
    if code >= 0xA5:
        return toks[code].strip()
    if 0x90 <= code <= 0xA4:
        return f"UDG {chr(ord('A') + code - 0x90)}"
    if 0x80 <= code <= 0x8F:
        return f"BLOCK {code - 0x80}"
    if code in CONTROL:
        return CONTROL[code]
    if code in SPECIAL:
        return SPECIAL[code]
    if code == ord('"'):
        return '\\"'
    if code == ord("\\"):
        return "\\\\"
    if code == 0x20:
        return "SPACE"
    return chr(code)


def decode(rom):
    toks = tokens(rom)
    keys = []
    for i in range(40):
        main = rom[0x0205 + i]
        if main == 0x0E:
            keys.append(("symbol", None))
            continue
        if main == 0xE3:  # the table's CAPS SHIFT entry
            keys.append(("caps", None))
            continue
        name = {0x20: "space", 0x0D: "enter"}.get(main, chr(main).lower())
        keys.append((name, main))
    rows = []
    for name, main in keys:
        if main is None:
            label = "CAPS SHIFT" if name == "caps" else "SYMBOL SHIFT"
            rows.append((name, [label] * 11))
            continue
        if main in (0x20, 0x0D):
            plain = "SPACE" if main == 0x20 else "ENTER"
            capsed = "BREAK" if main == 0x20 else plain
            rows.append((name, [plain, plain, plain, capsed, capsed, plain, plain, capsed, plain, plain, capsed]))
            continue
        if main >= ord("A"):
            k = toks[main + 0xA5]
            low, up = chr(main), chr(main)  # the deck font has upper case only
            sym = text(rom[0x026A + main - ord("A")], toks)
            e = text(rom[0x022C + main - ord("A")], toks)
            es = text(rom[0x0246 + main - ord("A")], toks)
            g = text(main + 0x4F, toks)
            # K, L, C, K+caps, L/C+caps, sym, E, E+caps, E+sym, G, G+shift
            rows.append((name, [k.strip(), low, up, k.strip(), up, sym, e, es, es, g, g]))
            continue
        d = main - ord("0")
        digit = chr(main)
        caps = text(rom[0x0260 + d], toks)
        sd = main - 0x10
        sym = {0x22: "@", 0x20: "_"}.get(sd, chr(sd))
        sym = text(ord(sym), toks)
        if d <= 7:
            e, ec = f"PAPER {COLOURS[d]}", f"INK {COLOURS[d]}"
        else:
            e, ec = f"BRIGHT {d - 8}", f"FLASH {d - 8}"
        es = text(rom[0x0284 + d], toks)
        if d == 9:
            g = gs = "GRAPHICS"
        elif d == 0:
            g = gs = "DELETE"
        else:
            g, gs = f"BLOCK {d}", f"INV BLOCK {d}"  # $80 + (d & 7); a shift: XOR $0F (8: the blank one)
        rows.append((name, [digit, digit, digit, caps, caps, sym, e, ec, es, g, gs]))
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--rom", default=os.path.join(ROOT, "data", "rom", "48.rom"))
    ap.add_argument("--out", default=os.path.join(ROOT, "companions", "streamdeck", "lib", "src", "zxkeys_table.inc"))
    a = ap.parse_args()
    rom = open(a.rom, "rb").read()
    rows = decode(rom)
    order = ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "q", "w", "e", "r", "t", "y", "u", "i", "o", "p",
             "a", "s", "d", "f", "g", "h", "j", "k", "l", "enter", "caps", "z", "x", "c", "v", "b", "n", "m", "symbol",
             "space"]
    by = dict(rows)
    lines = ["// Generated by companions/streamdeck/tools/gen_zxkeys.py from the 48K ROM's key tables: do not edit.",
             "// {key, {K, L, C, K + CAPS, L / C + CAPS, SYMBOL, E, E + CAPS, E + SYMBOL, G, G + a shift}}"]
    for name in order:
        cells = ", ".join(f'"{c}"' for c in by[name])
        lines.append(f'{{"{name}", {{{cells}}}}},')
    with open(a.out, "w") as f:
        f.write("\n".join(lines) + "\n")
    print(a.out)


if __name__ == "__main__":
    main()
