# TTD Studio live acceptance

`live_acceptance.py` checks the studio against a real emulator: acceptance A6, A7 and A9 of the
[TTD Studio plan](../../../docs/inprogress/2026-12-02-ttd-studio/README.md).

```bash
tools/build/build.sh unreal-qt && tools/build/build.sh unreal-ttd-studio-tests
tools/verification/ttd-studio/live_acceptance.py \
    --qt cmake-build-agent-release/bin/unreal-qt \
    --studio-tests cmake-build-agent-release/bin/unreal-ttd-studio-tests
```

On macOS `--qt` is `.../bin/unreal-qt.app/Contents/MacOS/unreal-qt`.

What it does:

1. Starts `unreal-qt` offscreen on ports of its own (`mcplib.launch`, `--port-base auto`; muted).
2. Takes run control, writes a small program (a prologue at `#7FE0`: interrupts off, its own stack, the 48 ROM, IM 1;
   the program at `#8000`), records 150 frames, stops the recording and gives control back.
   - `#9000` "lives" is 5 at the start. In the frame the counter `#9002` reaches 100, `#8032 LD (#9000),A` stores 0.
   - In the frame the counter reaches 60, `#8024 LDIR` copies `#0000-#07FF` to `#6000-#67FF`.
3. Runs `unreal-ttd-studio-tests --gtest_filter='TtdStudioLive*'` with `UNREAL_STUDIO_LIVE_URL` (the emulator's
   WebSocket), `UNREAL_STUDIO_LIVE_INSTANCE` and `UNREAL_STUDIO_LIVE_SCRATCH` (a folder for the dump).
4. Stops the emulator and removes the folder (kept with `--scratch <dir>`; `--keep` leaves the emulator running).

The tests (`apps/ttd-studio/tests/live_test.cpp`) drive the studio's own models (`Session`, `Finder`, `CauseChain`,
`Watches`, `MemoryMap`, `TimelineView::BandSearches`) over a real `StudioConnection` and compare each answer with the
verb asked directly:

| Test | Checks |
|------|--------|
| A6 | Find *Memory becomes 0* from the first whole frame lands on the write (frame, T-state, PC equal to `find-event`'s hit, PC `#8032`), the playhead on it; Why after the write lists the links `cause-chain` gives at that moment |
| A9 | The Memory block (cpu, 64 bands, a column per frame) lights the copied bands in exactly the frames `coverage/scan kind=written` reports; the band's Find from the lit cell lands on the copy's write (PC `#8024`) |
| A7 | A watch track's changes equal the changes of `memory-at` at every frame start, its values equal them; Find *Memory changed* exact from the frame before the bad change lands on `#8032`; the list survives `ttd/dump` + `ttd/load` and `GET ttd/watches` lists it |

A9 runs before A7: after A7's load the cpu space of the Memory block reads nothing (a session loaded from a file keeps
no CPU mapping).

Exit code: the tests' (0 all passed). Without `UNREAL_STUDIO_LIVE_URL` the live tests are skipped, so the plain
`unreal-ttd-studio-tests` run stays offline.
