"""Reads an .evr FT812 / EVE bus capture (the format: docs/inprogress/2026-10-01-tsconf-vdac2/vdac2-test-corpus.md §4.1)
into the host's memory writes, and cuts the stream into pictures: what the host sent the chip between two display
list swaps (or two frame records).

Only the host side of the bus is in a capture: the list a picture has is the one the host wrote into RAM_DL, the
coprocessor's bytes are the ones the host queued (RAM_CMD, REG_CMDB_WRITE), the RAM_G bytes the ones the host wrote.
"""

import hashlib
import struct

MAGIC = b"EVR1"

RAM_G_END = 0x200000        # below the ROM: RAM_G (the VDAC4's larger memory too)
RAM_DL = 0x300000
RAM_DL_SIZE = 8192
REG_DLSWAP = 0x302054
REG_CMD_WRITE = 0x3020FC
REG_CMDB_WRITE = 0x302578
RAM_CMD = 0x308000
RAM_CMD_SIZE = 4096

KIND_SELECT, KIND_BYTE, KIND_FRAME, KIND_POWER_ON, KIND_END, KIND_STATE = 1, 2, 3, 4, 5, 6


class EvrError(Exception):
    pass


class Header:
    def __init__(self, data):
        if len(data) < 64 or data[:4] != MAGIC:
            raise EvrError("not an .evr capture (no EVR1 magic)")
        (self.size, self.model, self.clock_hz) = struct.unpack_from("<III", data, 4)
        (self.flags,) = struct.unpack_from("<I", data, 40)
        (self.start_clock,) = struct.unpack_from("<Q", data, 44)
        self.from_power_on = bool(self.flags & 1)


def _leb(data, p):
    value = shift = 0
    while True:
        if p >= len(data):
            raise EvrError("a record cut off at the end")
        b = data[p]
        p += 1
        value |= (b & 0x7F) << shift
        shift += 7
        if b < 0x80:
            return value, p


def records(data):
    """(kind, clock, payload) per record; payload: SELECT the level, BYTE (mosi, miso), FRAME (count, drawn, width,
    height, hash), STATE {region name: bytes}, others None"""
    header = Header(data)
    clock = header.start_clock
    p = header.size
    n = len(data)
    while p < n:
        kind = data[p]
        delta, p = _leb(data, p + 1)
        clock += delta
        if kind == KIND_SELECT:
            yield kind, clock, data[p]
            p += 1
        elif kind == KIND_BYTE:
            yield kind, clock, (data[p], data[p + 1])
            p += 2
        elif kind == KIND_FRAME:
            yield kind, clock, struct.unpack_from("<QBHHQ", data, p)
            p += 21
        elif kind == KIND_POWER_ON:
            yield kind, clock, None
        elif kind == KIND_END:
            yield kind, clock, None
            return
        elif kind == KIND_STATE:
            (size,) = struct.unpack_from("<I", data, p)
            p += 4 + size
            (count,) = struct.unpack_from("<I", data, p)
            p += 4
            regions = {}
            for _ in range(count):
                length = data[p]
                name = data[p + 1:p + 1 + length].decode("ascii", "replace")
                p += 1 + length
                (size,) = struct.unpack_from("<I", data, p)
                p += 4
                regions[name] = bytes(data[p:p + size])
                p += size
            yield kind, clock, regions
        else:
            raise EvrError("unknown record kind %d at byte %d" % (kind, p - 1))


def writes(data):
    """The host's memory writes in order: (clock, address, bytes), and ('frame', clock, count) at each frame record.
    A write is one chip select: the 3-byte address (top bits 10) and the data; reads and host commands are skipped"""
    tx = []
    selected_at = 0
    for kind, clock, payload in records(data):
        if kind == KIND_SELECT:
            if payload:
                tx = []
                selected_at = clock
            else:
                if len(tx) > 3 and (tx[0] & 0xC0) == 0x80:
                    address = ((tx[0] & 0x3F) << 16) | (tx[1] << 8) | tx[2]
                    yield selected_at, address, bytes(tx[3:])
                tx = []
        elif kind == KIND_BYTE:
            tx.append(payload[0])
        elif kind == KIND_FRAME:
            yield "frame", clock, payload[0]


def _digest(data):
    return hashlib.md5(data).hexdigest()[:16]


class Picture:
    """What the host sent between two cuts"""

    def __init__(self, index, clock, frame):
        self.index = index      # 0-based in its capture
        self.clock = clock      # the cut that ended it (the swap write, the frame record)
        self.frame = frame      # frame records before its cut
        self.dl = b""           # the list up to its DISPLAY (inclusive), as RAM_DL held it at the cut
        self.cmd = b""          # the coprocessor bytes queued since the cut before
        self.ramg = {}          # RAM_G address -> the last byte written since the cut before
        self.ramg_bytes = 0     # RAM_G bytes written (repeats counted)
        self.ramg_writes = []   # (address, length) per write, in order
        self.keys = ()

    def seal(self):
        ramg = bytearray()
        for address in sorted(self.ramg):
            ramg += struct.pack("<IB", address, self.ramg[address])
        self.keys = (_digest(self.dl), _digest(self.cmd), _digest(bytes(ramg)))

    def dl_words(self):
        return [w for (w,) in struct.iter_unpack("<I", self.dl)]


def display_end(dl):
    """Bytes of the list up to and with its DISPLAY (word 0): what the chip draws"""
    for offset in range(0, len(dl) - 3, 4):
        if dl[offset:offset + 4] == b"\0\0\0\0":
            return offset + 4
    return len(dl)


def pictures(data, cut="swap"):
    """The capture cut into pictures: `swap` at each host write of REG_DLSWAP (a list made visible), `frame` at each
    frame record. The part after the last cut is not a picture"""
    if cut not in ("swap", "frame"):
        raise EvrError("cut is 'swap' or 'frame'")
    # A capture started on a running chip: the host's list starts empty (which of the state's two list buffers the
    # host writes is not in the record), so the first picture may hold only what the host wrote since
    dl = bytearray(RAM_DL_SIZE)
    out = []
    frames = 0
    current = Picture(0, 0, 0)
    cmd = bytearray()

    def close(clock):
        nonlocal current, cmd
        current.clock = clock
        current.frame = frames
        current.dl = bytes(dl[:display_end(dl)])
        current.cmd = bytes(cmd)
        current.seal()
        out.append(current)
        current = Picture(len(out), 0, frames)
        cmd = bytearray()

    for item in writes(data):
        if item[0] == "frame":
            frames += 1
            if cut == "frame":
                close(item[1])
            continue
        clock, address, payload = item
        end = address + len(payload)
        if address < RAM_G_END:
            for i, b in enumerate(payload):
                current.ramg[address + i] = b
            current.ramg_bytes += len(payload)
            current.ramg_writes.append((address, len(payload)))
        elif RAM_DL <= address < RAM_DL + RAM_DL_SIZE:
            offset = address - RAM_DL
            chunk = payload[:RAM_DL_SIZE - offset]
            dl[offset:offset + len(chunk)] = chunk
        elif RAM_CMD <= address < RAM_CMD + RAM_CMD_SIZE or address == REG_CMDB_WRITE:
            cmd += payload
        elif cut == "swap" and address <= REG_DLSWAP < end and payload[REG_DLSWAP - address]:
            close(clock)
    return out
