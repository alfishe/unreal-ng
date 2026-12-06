# TTD Studio live acceptance

`live_acceptance.py` checks the studio against a real emulator: acceptance A1, A2, A3, A6, A7, A8 and A9 of the
[TTD Studio plan](../../../docs/inprogress/2026-12-02-ttd-studio/README.md), and measures the timeline's repaint
(R7a).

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
4. Phase 2 (skipped with `--skip-session`): records a 50 000-frame trunk (`run_frames`, about 20 s on the Linux build
   host) and forks three branches from it: `a1-left` at frame 20 000 (2 000 frames), `a1-sub` from it at 21 000 (500),
   `a1-right` from the trunk at 35 000 (1 000); back on the trunk, prints the branch table and runs
   `--gtest_filter='TtdStudioLiveSession.*'`.
5. Phase 3 (only with `--soak SECONDS`): runs `--gtest_filter='TtdStudioLiveSoak.*'` with `UNREAL_STUDIO_SOAK_S`
   on the 50 000-frame session (see *Soak* below).
6. Stops the emulator and removes the folder (kept with `--scratch <dir>`; `--keep` leaves the emulator running).

The tests (`apps/ttd-studio/tests/live_test.cpp`) drive the studio's own models (`Session`, `Finder`, `CauseChain`,
`Watches`, `MemoryMap`, `TimelineView::BandSearches`) over a real `StudioConnection` and compare each answer with the
verb asked directly:

| Test | Checks |
|------|--------|
| A6 | Find *Memory becomes 0* from the first whole frame lands on the write (frame, T-state, PC equal to `find-event`'s hit, PC `#8032`), the playhead on it; Why after the write lists the links `cause-chain` gives at that moment |
| A9 | The Memory block (cpu, 64 bands, a column per frame) lights the copied bands in exactly the frames `coverage/scan kind=written` reports; the band's Find from the lit cell lands on the copy's write (PC `#8024`) |
| A7 | A watch track's changes equal the changes of `memory-at` at every frame start, its values equal them; Find *Memory changed* exact from the frame before the bad change lands on `#8032`; the list survives `ttd/dump` + `ttd/load` and `GET ttd/watches` lists it |

Phase 2's tests (`apps/ttd-studio/tests/live_session_test.cpp`) build a window's models (`Session`, `Thumbnails`,
`Activity`, `MemoryMap`, `Watches`, `TimelineView`) on a connection that writes down every call the models make:

| Test | Checks |
|------|--------|
| A1 | The branch table equals `GET ttd/branches` (parent, fork frame, end, length), a lane per branch (the trunk at depth 0 from the first frame, a fork from its fork frame); a direct seek moves the playhead within one `ttd.position` event |
| A8 | A collapsed window (1600x360) asks no block's verb (`timeline`, `activity`, `memory-series`, `find-event`, `cause-chain`), only what attaching reads (position, branches, bookmarks, input holds, markers, the watch list) and the filmstrip's `screen-at`; expanded, the Counters block's buckets equal a direct `GET` of the same window; hidden blocks and a zoom ask no `timeline` / `activity` |
| R7a | Prints the full repaint of an expanded 2560x900 timeline with every block filled (60 renders at device pixel ratio 1 and 2: median, p90, max); a measurement, no time asserted |
| A3 | Playing backward at 1x, 4x, 16x from the trunk's end moves the playhead; prints the frames moved and the UI thread's longest stall (a 1 ms timer) |
| A2 | With the machine recording at the trunk's live end, 30 zooms and pointer moves over the filmstrip ask no `screen-at`; `recording_paused` stays false, the machine's fps before and during is printed |

Phase 3, the soak (`apps/ttd-studio/tests/live_soak_test.cpp`): a whole `MainWindow` (2560x1400, expanded, every
block shown and open) worked for the given seconds in random cycles: a seek to a random frame or (every fifth cycle)
a switch to a random branch, a play at 1x / 4x / 16x forward or backward for 300 ms, a zoom (a fit every fourth), a
fold, the expanded state, a watch added and removed, a Find *All* and a Why, a repaint. Every 10 s it prints the
process's resident memory, the heap in use (glibc `mallinfo2`, macOS `mstats`, under ASan the sanitizer's allocated
bytes), the thumbnails kept, the last repaint and the cycles done; at the end the slowest seek or switch and the
memory after the window closed. It fails when a seek or switch never arrives (30 s) or when the heap's low point in
the last quarter is more than 25% + 16 MB above the second quarter's (a leak that grows with the work). Run it
under ASan with an ASan build of `unreal-ttd-studio-tests` (`tools/sanitize/configure.sh`; on Linux under
`setarch -R`) and a release `unreal-qt`.

A9 runs before A7: after A7's load the cpu space of the Memory block reads nothing (a session loaded from a file keeps
no CPU mapping).

Exit code: the tests' (0 all passed). Without `UNREAL_STUDIO_LIVE_URL` the live tests are skipped, so the plain
`unreal-ttd-studio-tests` run stays offline.
