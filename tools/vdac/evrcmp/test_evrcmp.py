"""python3 -m pytest tools/vdac/evrcmp: synthetic .evr streams through the reader and the compare"""

import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import evr  # noqa: E402
import evrcmp  # noqa: E402

DISPLAY = 0


def leb(value):
    out = bytearray()
    while True:
        b = value & 0x7F
        value >>= 7
        out.append(b | (0x80 if value else 0))
        if not value:
            return bytes(out)


class Stream:
    """An .evr writer: host writes (select, address, data, deselect) and frame records"""

    def __init__(self):
        self.body = bytearray()
        self.frames = 0

    def record(self, kind, payload=b""):
        self.body += bytes([kind]) + leb(10) + payload

    def write(self, address, data):
        self.record(evr.KIND_SELECT, b"\x01")
        for b in bytes([0x80 | (address >> 16), (address >> 8) & 0xFF, address & 0xFF]) + data:
            self.record(evr.KIND_BYTE, bytes([b, 0]))
        self.record(evr.KIND_SELECT, b"\x00")

    def read(self, address):
        self.record(evr.KIND_SELECT, b"\x01")
        for b in (address >> 16, (address >> 8) & 0xFF, address & 0xFF, 0, 0):
            self.record(evr.KIND_BYTE, bytes([b, 0x55]))
        self.record(evr.KIND_SELECT, b"\x00")

    def frame(self):
        self.frames += 1
        self.record(evr.KIND_FRAME, struct.pack("<QBHHQ", self.frames, 1, 800, 480, 0))

    def picture(self, words, cmd=b"", ramg=()):
        """A list, its coprocessor bytes and RAM_G writes, then the swap and a frame"""
        for address, data in ramg:
            self.write(address, data)
        if cmd:
            self.write(evr.REG_CMDB_WRITE, cmd)
        self.write(evr.RAM_DL, b"".join(struct.pack("<I", w) for w in words))
        self.write(evr.REG_DLSWAP, b"\x02")
        self.frame()

    def bytes(self):
        header = bytearray(64)
        header[0:4] = evr.MAGIC
        struct.pack_into("<III", header, 4, 64, 812, 8000000)
        struct.pack_into("<I", header, 40, 1)
        self.record(evr.KIND_END)
        return bytes(header) + bytes(self.body)


def game(pictures, start=0, change=None):
    """Pictures `start`.. of a made-up game: picture n draws n, every third writes RAM_G, every fifth queues a
    coprocessor command; `change(n, words, cmd, ramg)` edits picture n"""
    s = Stream()
    for n in range(start, start + pictures):
        words = [0x1F000001, 0x40000000 | n, 0x21000000, DISPLAY, 0xDEADBEEF]  # past DISPLAY: not drawn
        cmd = struct.pack("<I", 0xFFFFFF00 | (n & 0xFF)) if n % 5 == 0 else b""
        ramg = [(0x1000 + 4 * n, struct.pack("<I", n))] if n % 3 == 0 else []
        if change:
            words, cmd, ramg = change(n, words, cmd, ramg)
        s.picture(words, cmd, ramg)
        s.read(0x302000)  # a read between: not a write
    return s.bytes()


def test_the_reader_cuts_at_swaps_and_keeps_the_list_up_to_display():
    pictures = evr.pictures(game(6))
    assert len(pictures) == 6
    p = pictures[3]
    assert p.dl_words() == [0x1F000001, 0x40000003, 0x21000000, DISPLAY]
    assert p.ramg == {0x100C + i: b for i, b in enumerate(struct.pack("<I", 3))}
    assert pictures[5].cmd == struct.pack("<I", 0xFFFFFF05)
    assert pictures[4].cmd == b"" and pictures[4].ramg == {}
    assert [p.frame for p in pictures] == [0, 1, 2, 3, 4, 5]
    by_frame = evr.pictures(game(6), cut="frame")
    assert len(by_frame) == 6 and [p.frame for p in by_frame] == [1, 2, 3, 4, 5, 6]


def test_the_same_capture_is_equal_everywhere():
    data = game(20)
    result = evrcmp.compare(evr.pictures(data), evr.pictures(data))
    assert result["offset"] == 0
    assert result["pictures"]["different"] == 0
    assert result["pictures"]["compared"] == 19  # without the first picture
    assert result["coprocessor_stream"]["same_order"]


def test_captures_started_at_other_pictures_are_aligned():
    a = evr.pictures(game(30, start=0))
    b = evr.pictures(game(30, start=7))
    result = evrcmp.compare(a, b)
    assert result["offset"] == 7  # a's picture i is b's i - 7
    assert result["pictures"]["different"] == 0
    assert result["pictures"]["compared"] == 22


def test_each_part_that_differs_is_named():
    def change(n, words, cmd, ramg):
        if n == 10:
            words = words[:1] + [0x40000999] + words[2:]
        if n == 15:
            cmd = b"\x01\x02\x03\x04"
        if n == 12:
            ramg = [(0x2000, b"\x07")]
        return words, cmd, ramg

    a = evr.pictures(game(25, start=2))
    b = evr.pictures(game(25, start=0, change=change))
    result = evrcmp.compare(a, b)
    assert result["offset"] == -2
    described = [evrcmp.describe(x, y, parts) for x, y, parts in result["differences"]]
    by_b = {d["b"]: d for d in described}
    assert sorted(by_b) == [10, 12, 15]
    assert by_b[10]["parts"] == ["list"]
    assert by_b[10]["list"]["first"] == [{"index": 1, "a": "4000000A", "b": "40000999"}]
    assert by_b[15]["parts"] == ["coprocessor"]
    assert by_b[12]["parts"] == ["ram_g"]
    assert by_b[12]["ram_g"]["first"] == ["001030-001033", "002000-002000"]
    assert not result["coprocessor_stream"]["same_order"]


def test_the_command_line_answers_and_exits_by_the_result(tmp_path, capsys):
    same = tmp_path / "a.evr"
    same.write_bytes(game(12))
    other = tmp_path / "b.evr"
    other.write_bytes(game(12, change=lambda n, w, c, r: (w if n != 6 else w[:3] + [0x22000000, DISPLAY], c, r)))
    assert evrcmp.main([str(same), str(same)]) == 0
    assert "0 different" in capsys.readouterr().out
    assert evrcmp.main([str(same), str(other), "--show", "1"]) == 1
    out = capsys.readouterr().out
    assert "1 different (list 1" in out and "picture a#6" in out
    assert evrcmp.main([str(same), str(other), "--json"]) == 1
    assert '"different": 1' in capsys.readouterr().out
    bad = tmp_path / "bad.evr"
    bad.write_bytes(b"nope")
    assert evrcmp.main([str(bad), str(same)]) == 2
