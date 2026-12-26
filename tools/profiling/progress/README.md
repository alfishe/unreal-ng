# Progress compare

Two builds of a game that run the same input reach the same game state at different machine times when one of them
is faster. Over the same number of frames they run different parts of the game. Over the same span of the game's own
progress counter (a step counter, a timer, the pictures it showed) they did the same work. `progress.py` records
such counters while a build runs and compares recordings over the progress they share.

```bash
P=tools/profiling/progress/progress.py
BIN=cmake-build-agent-release/bin/unreal-qt.app/Contents/MacOS/unreal-qt
$P record --launch $BIN --model TSL-VDAC2 --sd scratch/sd/base --load scratch/sd/base/rtype_vdac2.spg \
    --counter steps=9:0x3345:2 --counter pictures=8:0x38CB --warmup 1500 --frames 6000 --out scratch/base.json
$P record ... --sd scratch/sd/light ... --out scratch/light.json
$P compare scratch/base.json scratch/light.json
```

```
steps 0..3815 (the span every recording covers)
            base: 5328 frames 109.12 s, steps 34.96/s, pictures 14.32/s
           light: 6000 frames 122.88 s, steps 31.05/s (-11.2%), pictures 24.82/s (+73.3%)
```

(R-Type VDAC2, two builds of the port, the demo after 1500 frames, 2026-12-25: `light` shows 73 % more pictures a
second and makes 11 % fewer game steps in that time.)

## record

| Option | Meaning |
|---|---|
| `--launch <unreal-qt>` / `--webapi-port N` | a machine on ports of its own (offscreen, muted, [mcplib](../../verification/mcp/mcplib.py)) or a running emulator |
| `--model` | the machine (default `TSL-VDAC2`) |
| `--sd <folder>`, `--load <file>` | the SD card folder (`sd.zc`) and the file loaded (`/snapshot/load`: an SPG, a snapshot) |
| `--warmup N`, `--key frame:key` | frames before the first sample; key taps at machine frames of the warm-up (`--tap-frames`, default 5) |
| `--counter name=page:offset[:size]` | a counter in physical RAM: 16K page, offset (an offset past `#3FFF` runs into the next page), 1, 2 or 4 bytes little-endian. Repeatable; the first is the default progress |
| `--every N`, `--frames N` | sample every N machine frames (default 10), N frames after the warm-up |
| `--out`, `--label` | the recording (JSON) and its name in the comparison |

Each sample keeps the machine frame, the raw value of each counter and its running total: a wrap of the counter's
width is undone (65535 to 3 moved by 4), so a 16-bit step counter counts on over a long run.

## compare

Over the range of the `--by` counter's total (default: the first counter) that every recording covers: the machine
frames each took to make that progress (linear inside a sample interval), the seconds (frames x the machine frame's
length, `frame_seconds` of `GET /frame_cost`: the same at any turbo), the progress per second and every other counter per second
over the same span, each against the first recording in percent. Exit code 0, 1 when the recordings share no
progress, 2 for a bad file or an unknown counter.

It assumes that the same input makes the same game per step: a build that changes the game's logic, not only its
speed, needs its own comparison.

## Running until a given progress

The same counters work in the condition language on every plane: `PM(page, offset)` is a byte and `PW(page, offset)`
a word of physical RAM ([conditional-breakpoints.md](../../../docs/features/conditional-breakpoints.md#operands)), so
`run_until {"condition": "PW(9, #3345) >= 5000"}` (MCP `control_execution`, CLI `run_until if=...`) stops at the frame
end where the game has made 5000 steps.

Tests: `python3 tools/profiling/progress/test_progress.py`.
