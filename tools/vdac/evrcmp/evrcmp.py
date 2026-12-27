#!/usr/bin/env python3
"""evrcmp.py: two .evr FT812 / EVE bus captures compared picture by picture (README.md).

A picture is what the host sent between two display list swaps: the list up to its DISPLAY, the coprocessor bytes
queued, the RAM_G bytes written. The two captures are aligned by the offset with the most equal pictures (two builds
of a game rarely start their captures at the same picture), then every aligned pair is compared part by part.
"""

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import evr  # noqa: E402

PARTS = ("list", "coprocessor", "ram_g")


def span(a, b, o):
    """a's pictures that pair with one of b's at offset o, without either capture's first picture (a capture started
    on a running chip has only the part of that list the host wrote since)"""
    return range(max(1, o + 1), min(len(a), len(b) + o))


def best_offset(a, b, window):
    """The offset o (b's picture i - o pairs with a's picture i) in -window..window with the most equal pictures; ties:
    the smallest |o|. Returns (offset, equal pictures)"""
    best = (0, -1)
    for o in sorted(range(-window, window + 1), key=abs):
        equal = sum(1 for i in span(a, b, o) if a[i].keys == b[i - o].keys)
        if equal > best[1]:
            best = (o, equal)
    return best


def list_difference(x, y, limit=8):
    """The words of two lists that differ: [(index, a word, b word)] up to limit, and the count"""
    wx, wy = x.dl_words(), y.dl_words()
    rows = [(i, wx[i] if i < len(wx) else None, wy[i] if i < len(wy) else None)
            for i in range(max(len(wx), len(wy))) if (wx[i] if i < len(wx) else None) != (wy[i] if i < len(wy) else None)]
    return rows[:limit], len(rows)


def ram_g_difference(x, y, limit=8):
    """RAM_G addresses written on one side only or with other bytes, as runs: [(first, last)] up to limit, and the
    byte count"""
    addresses = sorted(a for a in set(x.ramg) | set(y.ramg) if x.ramg.get(a) != y.ramg.get(a))
    runs = []
    for a in addresses:
        if runs and runs[-1][1] == a - 1:
            runs[-1][1] = a
        else:
            runs.append([a, a])
    return [tuple(r) for r in runs[:limit]], len(addresses)


def compare(a, b, window=60):
    offset, equal = best_offset(a, b, window)
    pairs = [(a[i], b[i - offset]) for i in span(a, b, offset)]
    differences = []
    for x, y in pairs:
        parts = [name for name, kx, ky in zip(PARTS, x.keys, y.keys) if kx != ky]
        if parts:
            differences.append((x, y, parts))
    # The coprocessor queue of a picture may be written before or after its swap: the stream over the compared span
    # must still be the same bytes in the same order (a's inner span inside b's whole span)
    stream = None
    if pairs:
        inner = pairs[4:-4] if len(pairs) > 8 else pairs
        sa = b"".join(x.cmd for x, _ in inner)
        sb = b"".join(y.cmd for _, y in pairs)
        stream = {"a_bytes": len(sa), "b_bytes": len(sb), "same_order": sa in sb}
    return {
        "offset": offset,
        "pictures": {"a": len(a), "b": len(b), "compared": len(pairs), "equal": equal, "different": len(differences)},
        "different_by_part": {p: sum(1 for *_, parts in differences if p in parts) for p in PARTS},
        "coprocessor_stream": stream,
        "differences": differences,
    }


def describe(x, y, parts):
    out = {"a": x.index, "b": y.index, "a_frame": x.frame, "b_frame": y.frame, "a_clock": x.clock, "b_clock": y.clock,
           "parts": parts}
    if "list" in parts:
        rows, count = list_difference(x, y)
        out["list"] = {"a_words": len(x.dl) // 4, "b_words": len(y.dl) // 4, "words_different": count,
                       "first": [{"index": i, "a": None if p is None else "%08X" % p, "b": None if q is None else "%08X" % q}
                                 for i, p, q in rows]}
    if "coprocessor" in parts:
        out["coprocessor"] = {"a_bytes": len(x.cmd), "b_bytes": len(y.cmd)}
    if "ram_g" in parts:
        runs, count = ram_g_difference(x, y)
        out["ram_g"] = {"a_bytes": x.ramg_bytes, "b_bytes": y.ramg_bytes, "addresses_different": count,
                        "first": ["%06X-%06X" % r for r in runs]}
    return out


def text(result, names, show):
    p = result["pictures"]
    lines = ["%s vs %s: offset %d (a's picture i is b's i%+d), %d compared, %d equal, %d different "
             "(list %d, coprocessor %d, RAM_G %d)" % (
                 names[0], names[1], result["offset"], -result["offset"], p["compared"], p["equal"], p["different"],
                 result["different_by_part"]["list"], result["different_by_part"]["coprocessor"],
                 result["different_by_part"]["ram_g"])]
    s = result["coprocessor_stream"]
    if s:
        lines.append("  coprocessor stream over the span: %d / %d bytes, %s" % (
            s["a_bytes"], s["b_bytes"], "same bytes in the same order" if s["same_order"] else "DIFFERENT"))
    for d in result["described"][:show]:
        lines.append("  picture a#%d (frame %d) b#%d (frame %d): %s" % (d["a"], d["a_frame"], d["b"], d["b_frame"],
                                                                        ", ".join(d["parts"])))
        if "list" in d:
            l = d["list"]
            words = " ".join("[%d] %s/%s" % (w["index"], w["a"] or "-", w["b"] or "-") for w in l["first"])
            lines.append("    list %d / %d words, %d differ: %s" % (l["a_words"], l["b_words"], l["words_different"], words))
        if "coprocessor" in d:
            lines.append("    coprocessor %d / %d bytes" % (d["coprocessor"]["a_bytes"], d["coprocessor"]["b_bytes"]))
        if "ram_g" in d:
            r = d["ram_g"]
            lines.append("    RAM_G %d / %d bytes written, %d addresses differ: %s" % (
                r["a_bytes"], r["b_bytes"], r["addresses_different"], " ".join(r["first"])))
    if len(result["described"]) > show:
        lines.append("  ... %d more (--show N)" % (len(result["described"]) - show))
    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description="Compare two .evr captures picture by picture")
    parser.add_argument("a")
    parser.add_argument("b")
    parser.add_argument("--cut", choices=("swap", "frame"), default="swap",
                        help="a picture ends at each REG_DLSWAP write (default) or at each frame record")
    parser.add_argument("--window", type=int, default=60, help="the offsets tried: -N..N pictures (default 60)")
    parser.add_argument("--show", type=int, default=5, help="differing pictures described (default 5)")
    parser.add_argument("--json", action="store_true", help="the result as JSON")
    args = parser.parse_args(argv)
    try:
        a = evr.pictures(open(args.a, "rb").read(), args.cut)
        b = evr.pictures(open(args.b, "rb").read(), args.cut)
    except (OSError, evr.EvrError) as error:
        print("evrcmp: %s" % error, file=sys.stderr)
        return 2
    result = compare(a, b, max(0, args.window))
    result["described"] = [describe(x, y, parts) for x, y, parts in result.pop("differences")]
    names = (os.path.basename(args.a), os.path.basename(args.b))
    if args.json:
        print(json.dumps(result, indent=1))
    else:
        print(text(result, names, max(0, args.show)))
    return 1 if result["pictures"]["different"] else 0


if __name__ == "__main__":
    sys.exit(main())
