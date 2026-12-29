#!/usr/bin/env python3
"""make_disk.py read|write OUT.trd : a TR-DOS disk whose boot program keeps the controller busy (POC 058).

read:  reads every track of the disk through TR-DOS (#3D13, 16 sectors a call), again and again
write: reads a track, inverts it, writes it back; the next pass reads what was written
The byte sum of all data read and the number of finished passes are shown as bits in the top line of the screen, so two
runs that moved the same data give the same picture there.
"""
import struct
import sys

TRACKS = 160
FIRST = 2  # logical track 0 holds the catalogue, track 1 the boot program


def program(write):
    c = bytearray()
    c += bytes([0x21, 0, 0, 0x22, 0x00, 0x40, 0x22, 0x02, 0x40])  # LD HL,0 / LD (#4000),HL / LD (#4002),HL
    again = len(c)
    c += bytes([0x16, FIRST])                                        # LD D,FIRST
    track = len(c)
    c += bytes([0x7A, 0xE6, 7, 0xD3, 0xFE, 0xD5])                    # LD A,D / AND 7 / OUT (#FE),A / PUSH DE

    def dos(function):
        return bytes([0x1E, 0, 0x21, 0x00, 0x80, 0x01, function, 0x10, 0xCD, 0x13, 0x3D])  # E=0 HL=#8000 BC CALL #3D13

    c += dos(5)
    c += bytes([0x21, 0x00, 0x80, 0xED, 0x5B, 0x00, 0x40, 0x01, 0x00, 0x10])  # HL=#8000 DE=(#4000) BC=4096
    loop = len(c)
    c += bytes([0x7E, 0x83, 0x5F, 0x30, 1, 0x14])                    # LD A,(HL) / ADD A,E / LD E,A / JR NC,+1 / INC D
    if write:
        c += bytes([0x7E, 0x2F, 0x77])                               # LD A,(HL) / CPL / LD (HL),A
    c += bytes([0x23, 0x0B, 0x78, 0xB1])                             # INC HL / DEC BC / LD A,B / OR C
    c += bytes([0x20, (loop - len(c) - 2) & 255])                    # JR NZ,loop
    c += bytes([0xED, 0x53, 0x00, 0x40])                             # LD (#4000),DE
    if write:
        c += bytes([0xD1, 0xD5]) + dos(6)                            # POP DE / PUSH DE / write
    c += bytes([0xD1, 0x14, 0x7A, 0xFE, TRACKS])                     # POP DE / INC D / LD A,D / CP TRACKS
    c += bytes([0x20, (track - len(c) - 2) & 255])                   # JR NZ,track
    c += bytes([0x21, 0x02, 0x40, 0x34])                             # LD HL,#4002 / INC (HL)
    c += bytes([0x18, (again - len(c) - 2) & 255])                   # JR again
    return bytes(c)


def number(n):
    return str(n).encode() + bytes([0x0E, 0, 0]) + struct.pack("<H", n) + b"\0"


def basic(code):
    def line(n, body):
        return struct.pack(">H", n) + struct.pack("<H", len(body) + 1) + body + b"\r"
    start = b"\xF9\xC0(\xBE" + number(23635) + b"+" + number(256) + b"*\xBE" + number(23636) + b"+" + number(5) + b")"
    return line(1, b"\xEA" + code) + line(2, start)  # 1 REM <code> / 2 RANDOMIZE USR (PROG + 5)


def main():
    kind, out = sys.argv[1:]
    image = bytearray((n // 256 * 131 + n % 256 * 7 + 0x35) & 255 for n in range(TRACKS * 4096))
    image[:4096] = bytes(4096)
    text = basic(program(kind == "write"))
    data = text + b"\x80\xAA" + struct.pack("<H", 1)
    sectors = (len(data) + 255) // 256
    image[4096:8192] = data.ljust(4096, b"\0")
    image[:16] = b"boot    B" + struct.pack("<HHBBB", len(text), len(text), sectors, 0, 1)
    info = bytearray(256)
    info[0xE1:0xE8] = bytes([0, 2, 0x16, 1]) + struct.pack("<H", (TRACKS - 2) * 16) + b"\x10"
    info[0xEA:0xF3] = b" " * 9
    info[0xF5:0xFD] = b"poc058  "
    image[8 * 256:9 * 256] = info
    open(out, "wb").write(image)


main()
