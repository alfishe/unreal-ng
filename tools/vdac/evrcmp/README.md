# evrcmp: two FT812 bus captures, picture by picture

Two builds of a VDAC2 / VDAC4 game that should draw the same thing (an optimization, a refactoring) are compared
by what they send the chip, not by screenshots: two `.evr` captures of the same scene
([how to capture](../../../docs/emulator/analysis/display-log.md#a-picture-of-frame-n)), then

```bash
tools/vdac/evrcmp/evrcmp.py scratch/base.evr scratch/light.evr
```

```text
hz1_b11.evr vs hz1_b18.evr: offset 4 (a's picture i is b's i-4), 180 compared, 180 equal, 0 different (list 0, coprocessor 0, RAM_G 0)
  coprocessor stream over the span: 293772 / 301740 bytes, same bytes in the same order
```

A **picture** is what the host sent between two display list swaps (a host write of `REG_DLSWAP`): the list as
`RAM_DL` holds it at the swap, up to its `DISPLAY`; the coprocessor bytes queued since the swap before (`RAM_CMD`,
`REG_CMDB_WRITE`); the `RAM_G` bytes written since then (the last byte per address). Pictures are compared part by
part, and a differing one is described:

```text
  picture a#35 (frame 95) b#35 (frame 95): list
    list 46 / 46 words, 1 differ: [6] 2B01F555/2B01F540
  picture a#1 (frame 1) b#1 (frame 2): list, ram_g
    RAM_G 0 / 102 bytes written, 102 addresses differ: 003420-00345F 003640-00365F 099BC2-099BC5 099BE4-099BE5
```

- **Alignment.** The captures rarely start at the same picture: the offset in `-window..window` (60) with the most
  equal pictures wins, ties to the smallest. Each capture's first picture is left out: a capture started on a
  running chip holds only the part of that list the host wrote since.
- **The coprocessor stream.** A build may queue a picture's commands before or after its swap: the bytes over the
  compared span are then the same in the same order even when the pictures' parts differ, and the second line says
  so.
- **A `RAM_G` write on the other side of a swap** shows as two differing pictures (one has it, the next lacks it).
- **Exit code** 0: every compared picture equal; 1: some differ; 2: a file that is not a capture.

| Option | Meaning |
|:--|:--|
| `--cut swap` / `--cut frame` | a picture ends at each `REG_DLSWAP` write (default) or at each frame record (a game that swaps through the coprocessor's `CMD_SWAP` has no host swaps) |
| `--window N` | the offsets tried, `-N..N` pictures (60) |
| `--show N` | the differing pictures described (5) |
| `--json` | the result as JSON: `offset`, `pictures`, `different_by_part`, `coprocessor_stream`, `described` |

Only the host's side of the bus is in a capture: a list the coprocessor built, the bytes it wrote into `RAM_G`, are
not seen here (`eve-replay` replays the chip for those). `evr.py` is the reader (records, the host's writes,
pictures) for other scripts; its format is in
[vdac2-test-corpus.md §4.1](../../../docs/inprogress/2026-10-01-tsconf-vdac2/vdac2-test-corpus.md).

Tests: `python3 -m pytest tools/vdac/evrcmp` (synthetic streams; with `TMPDIR` in the project's `scratch/`).
