"""Branch edits beside a recording (storage.md §4.2): the color in the branch record, meta records in branches.tdx,
the .meta sidecar of a file; read, shown and carried as the emulator does."""

import shutil

from test_tool import copy_folder, run

import ttdtool
from ttdlib import folder as fld
from ttdlib.session import (BranchMeta, META_TRUNK, apply_meta, compact_meta, encode_meta, meta_record, parse_meta)


def test_the_color_is_a_trailing_field():
    m = BranchMeta(guid=bytes(range(16)), name="boss", tags=["a", "b"], note="n", pinned=True, end_frame=9, color=18)
    assert parse_meta(encode_meta(m)) == m
    m.color = -1
    assert parse_meta(encode_meta(m)).color == -1
    # An older record ends before the color: none; out of the palette reads as none too
    older = encode_meta(m)[:-1]
    assert parse_meta(older).color == -1 and parse_meta(older).name == "boss"
    assert parse_meta(older + bytes([40])).color == -1


def test_the_last_record_per_branch_counts():
    a1 = meta_record(BranchMeta(guid=b"A" * 16, name="a", color=1), False)
    b1 = meta_record(BranchMeta(guid=b"B" * 16, name="b"), False)
    a2 = meta_record(BranchMeta(guid=b"A" * 16, name="a", color=2), False)
    t1 = meta_record(BranchMeta(guid=b"T" * 16, name="trunk"), True)
    t2 = meta_record(BranchMeta(guid=b"X" * 16, name="main"), True)   # the trunk by its flag, not its GUID
    assert compact_meta([a1, b1, t1, a2, b"\x05", t2]) == [b1, a2, t2]
    assert t2[1] & META_TRUNK


def test_a_file_edit_goes_to_its_sidecar(fixtures, tmp_path):
    f = tmp_path / "two.ttd"
    shutil.copy(fixtures / "two-branches.ttd", f)
    original = f.read_bytes()
    code, text = run("meta", f, "--branch", "1", "--color", "18", "--tags", "boss, bug", "--note", "door", "--pin")
    assert code == 0 and "dry run" in text and not fld.meta_path(f).exists(), text
    code, text = run("meta", f, "--branch", "1", "--color", "18", "--tags", "boss, bug", "--note", "door", "--pin",
                     "--apply")
    assert code == 0 and "validated" in text, text
    assert run("meta", f, "--branch", "main", "--name", "main", "--color", "4", "--apply")[0] == 0
    assert run("meta", f, "--branch", "1", "--remove-tag", "bug", "--add-tag", "final", "--apply")[0] == 0
    assert f.read_bytes() == original, "the .ttd is never written"
    s = ttdtool.load(f).session
    assert (s.lines[1].info.color, s.lines[1].info.tags, s.lines[1].info.note, s.lines[1].info.pinned) == \
        (18, ["boss", "final"], "door", True)
    assert (s.lines[0].info.name, s.lines[0].info.color) == ("main", 4)
    assert s.lines[1].saved_info.color == -1, "the file's own record unchanged"
    assert len(fld.file_meta(f)[0]) == 2, "compacted: the last per branch"
    code, text = run("tree", f)
    assert "trunk 'main'" in text and "color 4 soft teal" in text, text
    assert "tags boss,final" in text and 'note "door"' in text and "color 18 strong amber" in text and "PINNED" in text
    rows = {r["line"]: r for r in ttdtool.branch_stats(ttdtool.load(f))}
    assert rows[1]["color"] == 18 and rows[1]["tags"] == ["boss", "final"]


def test_bad_edits_are_refused(fixtures, tmp_path):
    f = tmp_path / "two.ttd"
    shutil.copy(fixtures / "two-branches.ttd", f)
    for argv in (("--color", "32"), ("--color", "red"), ("--name", " ")):
        code, text = run("meta", f, "--branch", "1", *argv, "--apply")
        assert code == 1, argv
    assert run("meta", f, "--branch", "1", "--name", "trunk", "--apply")[0] == 1, "names are unique"
    assert not fld.meta_path(f).exists()


def test_a_damaged_sidecar_is_not_fatal(fixtures, tmp_path):
    f = tmp_path / "two.ttd"
    shutil.copy(fixtures / "two-branches.ttd", f)
    fld.meta_path(f).write_bytes(b"not a container")
    ld = ttdtool.load(f)
    assert ld.meta_note and ld.session.lines[1].info == ld.session.lines[1].saved_info
    code, text = run("validate", f)
    assert code == 0 and "sound" in text and "note: the branch edits are not read" in text, text
    assert run("meta", f, "--branch", "1", "--color", "3", "--apply")[0] == 0, "an edit writes it anew"
    assert ttdtool.load(f).session.lines[1].info.color == 3


def test_a_folder_edit_is_a_meta_record_in_its_index(fixtures, tmp_path):
    folder = copy_folder(fixtures / "folder", tmp_path / "rec")
    before = fld.read_index((folder / fld.INDEX_FILE).read_bytes())
    assert run("meta", folder, "--branch", "1", "--color", "7", "--tags", "x", "--apply")[0] == 0
    assert run("meta", folder, "--branch", "trunk", "--note", "start", "--apply")[0] == 0
    index = fld.read_index((folder / fld.INDEX_FILE).read_bytes())
    assert len(index.metas) == 2 and index.segments == before.segments and index.creates == before.creates
    s = ttdtool.load(folder).session
    assert (s.lines[1].info.color, s.lines[1].info.tags, s.lines[0].info.note) == (7, ["x"], "start")
    assert run("validate", folder)[0] == 0
    # A rebuilt index keeps them; a lost one loses only them
    assert fld.read_index(fld.rebuilt_index(folder)).metas == compact_meta(index.metas)
    (folder / fld.INDEX_FILE).unlink()
    assert ttdtool.load(folder).session.lines[1].info.color == -1


def test_written_files_carry_the_edits(fixtures, tmp_path):
    folder = copy_folder(fixtures / "folder", tmp_path / "rec")
    assert run("meta", folder, "--branch", "1", "--color", "9", "--apply")[0] == 0
    assert run("meta", folder, "--branch", "2", "--color", "10", "--apply")[0] == 0
    out = tmp_path / "joined.ttd"
    code, text = run("join", folder, "-o", out, "--apply")
    assert code == 0 and "joined.ttd.meta with 2 branch edit(s)" in text, text
    s = ttdtool.load(out).session
    assert (s.lines[1].info.color, s.lines[2].info.color) == (9, 10)
    # An extract keeps the edits of the lines it keeps
    lineage = tmp_path / "lineage.ttd"
    assert run("extract", out, "--branch", "1", "-o", lineage, "--apply")[0] == 0
    assert [ttdtool.load(lineage).session.lines[1].info.color] == [9]
    assert len(fld.file_meta(lineage)[0]) == 1
    # A sidecar already there would give the new file another file's edits: refused
    again = tmp_path / "again.ttd"
    fld.meta_path(again).write_bytes(b"")
    assert run("extract", out, "--branch", "1", "-o", again, "--apply")[0] == 1 and not again.exists()


def test_apply_skips_branches_the_session_lacks(fixtures):
    s = ttdtool.load(fixtures / "two-branches.ttd").session
    stranger = meta_record(BranchMeta(guid=b"Z" * 16, name="gone", color=5), False)
    assert apply_meta(s, [stranger]) == 0 and all(line.edit is None for line in s.lines.values())
