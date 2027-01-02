#!/usr/bin/env python3
"""A VGM for an OPL4 from the register writes of a MoonSound the emulator recorded.

    history2vgm.py WRITES.JSONL -o OUT.VGM [--frame-tacts 71680] [--clock 3500000]

WRITES.JSONL is the stream of the chip's history: `history zxbus.1 mode ring stream=writes.jsonl` (CLI), or
POST /api/v1/emulator/{id}/history/{device}/config {"mode": "ring", "stream": "writes.jsonl"}; `history` names the
device ("OPL4 register writes"). --frame-tacts: the machine's T-states in a frame (71680 is the Pentagon's).
"""
import argparse
import json
import struct

RATE = 44100
HEADER = 0x100


def convert(records, frame_tacts, clock):
    """(the VGM's bytes, writes, seconds)"""
    body, first, at, writes = bytearray(), None, 0, 0
    for r in records:
        if r["chip"] not in ("opl4", "opl4wave"):
            continue
        now = (r["frame"] * frame_tacts + r["tacts"]) * RATE // clock
        first = now if first is None else first
        wait, at = now - first - at, now - first
        while wait > 0:
            step = min(wait, 0xFFFF)
            body += b"\x61" + struct.pack("<H", step)
            wait -= step
        port = 2 if r["chip"] == "opl4wave" else r["reg"] >> 8
        body += bytes((0xD0, port, r["reg"] & 0xFF, r["value"]))
        writes += 1
    body += b"\x66"
    header = bytearray(HEADER)
    header[:4] = b"Vgm "
    for offset, value in ((0x04, HEADER + len(body) - 4), (0x08, 0x161), (0x18, at), (0x34, HEADER - 0x34),
                          (0x60, 33868800)):
        struct.pack_into("<I", header, offset, value)
    return bytes(header + body), writes, at / RATE


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("writes")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--frame-tacts", type=int, default=71680)
    ap.add_argument("--clock", type=int, default=3500000)
    args = ap.parse_args()
    with open(args.writes) as f:
        data, writes, seconds = convert((json.loads(line) for line in f if line.strip()), args.frame_tacts, args.clock)
    if not writes:
        raise SystemExit(f"{args.writes}: no OPL4 writes")
    with open(args.output, "wb") as f:
        f.write(data)
    print(f"{args.output}: {writes} writes, {seconds:.1f} s, {len(data)} bytes")


if __name__ == "__main__":
    main()
