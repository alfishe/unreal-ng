# TTD Studio: a visual time-travel editor with branches

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../../emulator/design/debugger/time-travel-debug/README.md)

Status: S0-S4, S6-S10 landed (2026-12-04 / 05, `apps/ttd-studio`, off by default); the plan
was reviewed with the owner on 2026-12-04 (what was dropped: the owner decisions below).

A new standalone application, `unreal-ttd-studio`, that shows a TTD session the way a non-linear video editor shows
a sequence: a ruler, stacked tracks, a filmstrip, markers, a branch tree, and an input track.

Owner decisions (2026-12-02):

- A **new, separate interface**. The Qt panel (`unreal-qt/src/widgets/ttdwidget.*`) is not extended and not changed.
- A **standalone executable** (like `unreal-screen-viewer`) that talks to any emulator instance over WebSocket /
  WebAPI, not a window inside `unreal-qt` and not a mode of `unreal-debugger`.
- Version 1 covers **branches and a read-only input track**. Editing the input of the past (an earlier draft by an
  agent, TAS-style, recorded here as an owner decision without one) is dropped (owner, 2026-12-04): no use case for
  game, software or demo developers.
- Collapsed and expanded (owner, 2026-12-04): by default the timeline shows only the branch lanes and the
  filmstrip; expanding it shows blocks of tracks (input, find and why, watches, counters, memory activity), each
  optional. The memory activity map and the per-frame counters (ports and the rest) come back as such optional
  blocks: what changed in memory frame by frame is worth seeing, but not always (§7.0, 7.5, 7.6).
- Dropped in the plan review (owner, 2026-12-04), as imitation of other tools rather than a developer's need:
  comparing two branches by their screens (after a fork the screens differ almost everywhere), Branch Here (an empty branch
  that diverges in nothing), sibling / previous-branch keys and subtree collapse (tools for dozens of branches, a
  developer has two or three), hiding / soloing / resizing tracks, the UI spec's reverse-play key, scanline /
  instruction steps (the debugger does them and follows the machine) and A-B loop.

## 1. Charter

### Goals

1. See the whole history at once: every branch as a lane of a tree, where each one forks, how long it runs, what
   happens in it (phases, markers, input), with pictures.
2. Move through it like footage: scrub, skim without moving the machine, play forward and backward at any speed,
   step by frame (instructions and scanlines are the debugger's, which follows the machine).
3. Manage branches visually: switch, rename, tag, color, note, pin, delete.

### Requirements

- R1. Every action goes through a TTD verb (`ttd::TTDControl`) over WebSocket calls / REST. The studio never reads
  the `.ttd` format itself (POC 027 died because its reader was tied to the v1 format).
- R2. Every new capability the studio needs is a verb on every plane (CLI, WebAPI / WebSocket, MCP, Lua, Python),
  documented in [command-interface §8](../../emulator/design/control-interfaces/command-interface.md#8-time-travel-debugging-ttd)
  ([automation planes](../../guidelines/automation-planes-guidelines.md)). The studio is one more client of them,
  so an agent can do everything the studio does.
- R3. Reads never park the machine ([session rules](../../emulator/design/control-interfaces/command-interface.md#ttd-session-rules)): the
  studio may be open while a game runs and records; it reads `position`, `timeline`, `memory-series` and the
  published branch list, which do not move or pause the machine. `screen-at` and `timeline` do hold the CPU for their
  call: measured 2026-12-04 on a 1x play of a 3,000-frame tape load, one `screen-at` 40-50 ms, `timeline` with buckets
  over the lineage 265 ms without a new frame (longer on a bigger recording: the play froze for most of a second when
  the view paged and asked for the new window). The machine comes first (owner, 2026-12-04: "emulation has the
  highest priority and must not freeze"): `screen-at` and `timeline` are not asked while a recording runs, the
  machine runs or the history plays (either way), or a seek is on its way. The views keep updating anyway (owner,
  2026-12-04: nothing may stand still during a play): the filmstrip cells the playhead passes fill from the Program
  picture (the live `capture/screen`, free for the machine), and while the machine stands the strip and the counters
  also read the page after the view, the one a play turns to; the rest fills on the pause.
- R4. Changes are pushed, not polled at a high rate: the `ttd.position` and `ttd.branches` topics drive the
  playhead and the lane tree; a full re-read happens only on a topic event.
- R5. Reconnect is normal: the emulator may restart, the
  studio waits and re-attaches, never starts an emulator itself.
- R6. Machine timing comes from the session (`fps`, T per frame, T per line from `ttd position` / `status`), never a
  hard-coded 48K / Pentagon table.
- R7a. Native and fast: C++ / Qt Widgets only. The timeline, lanes, filmstrip and monitors are custom widgets painted with `QPainter` (dirty-rect repaints, cached pixmaps per lane, no per-item objects). No QML, no Qt WebEngine / webview, no `QGraphicsScene`. Target: a full timeline repaint under 4 ms at 2560 px width on the build hosts.
  **Measured (2026-12-05, `TtdStudioLiveSession.R7aRepaintAt2560Px`):** an expanded 2560x900 timeline with every block
  filled, offscreen, 60 renders. First measurement: median 3.75 ms on macOS and 11-13 ms on the Linux build host at
  device pixel ratio 1; 41 ms on macOS (spikes to 325 ms) and 28-34 ms on Linux at ratio 2. A profile (perf, then a
  breakdown with the variants interleaved on one pinned core) found the frame in four places, each fixed: the
  Counters block drew a `fillRect` per bucket and row (3 ms; the bars are now written into one image per row), the
  filmstrip scaled every picture smoothly on every paint (the pictures are now scaled to their cell once and kept
  while shown), the memory grid was scaled on every paint (now once per grid and zoom), and most of the widget was
  filled twice (the strip and the blocks fill their own background). After: 3.5-3.75 ms on macOS and 4.9-5.7 ms on
  the Linux host (load average 47-56 during the runs) at ratio 1; 8.2-9.2 ms (max 18 ms) on macOS and 15-16 ms on
  Linux at ratio 2. On the Linux host one fill of the whole widget costs 1.3 ms, so under 4 ms there needs the
  unchanged parts cached between paints.
  **Block cache (2026-12-06):** each block of the expanded timeline is kept as a picture in device pixels and blitted
  while nothing it shows changed (the models' answers, the geometry and zoom, theme, fold, the history's ends, the
  Input hover, the Watches drag and the values its header shows at the playhead, not the playhead's frame: a play
  redraws the block only when a value changes); a rotated, sheared or fractionally placed render draws straight.
  `TtdStudioTimelineBlocks` checks that after each kind of change the kept picture equals the blocks drawn again,
  pixel for pixel. macOS: median 0.99 ms at ratio 1 (was 3.5-3.75) and 3.25-4.03 ms at ratio 2 (was 8.2-9.2; 7.2 ms in one run started right after the MCP scripts). Linux
  build host, five pairs interleaved on one pinned core: 2.94-3.07 ms with the cache against 3.81-5.88 ms without at
  ratio 1 (the target met); at ratio 2 no difference (10.4-14.9 against 10.7-14.5 ms: the time there is outside the
  blocks, open).
- R7. Zero warnings on gcc / clang / MSVC / MinGW; runs on macOS, Linux, Windows. **Verified (2026-12-05):**
  `unreal-ttd-studio` and its tests build with zero warnings on MSVC and MinGW (as well as clang on macOS and gcc on
  Linux), and the offline tests pass on all four.

### Constraints

- No change to the emulation thread's cost when the studio is closed (it is a separate process).
- No change to `TtdWidget`, the Embedded debugger's TTD controls or eCat.
- Not in scope (owner decisions that stand, see the TTD index "Not planned"): merging branches, forks to other
  models, loads as branch points (D42), media in the stream (P4); editing the input of the past (owner, 2026-12-04).

### Acceptance criteria

- A1. Attach to a running instance with a recording: the lanes show the trunk and every branch with correct fork
  points and lengths; the playhead follows the machine within one topic event. **Accepted live (2026-12-05)** on a
  50k-frame trunk with three forks (one of them nested): the table equals `ttd/branches`, a lane per branch from its
  fork, each direct seek seen within one `ttd.position` event.
- A2. Skimming the filmstrip while a machine records sends no `screen-at` and does not pause the recording
  (`recording_paused` stays false, the machine's fps and `/ttd/position` latency unchanged; checked over WebAPI).
  **Accepted live (2026-12-05):** 30 zooms and pointer moves over the filmstrip while recording, no `screen-at`,
  `recording_paused` false, 48.5-49.1 fps before and 48.3-49.3 during. The first run found a bug: the Program
  monitor asked `screen-at` when a recording's position came before its `run.state` (the recording parked, 0 fps);
  the monitor now takes the live picture whenever the position says recording.
- A3. Scrub and play backward at 1x / 4x / 16x on a 50k-frame session without the studio's UI thread blocking on a
  call (every call is asynchronous). **Accepted live (2026-12-05):** -1x / -4x / -16x from the trunk's end move the
  playhead back about 146 / 585 / 2340 frames in 3 s; the UI thread's longest stall (a 1 ms timer's worst gap)
  12-18 ms on the Linux build host, 27-43 ms on macOS before the R7a fixes and 16-18 ms after (painting, no call
  waited on).
- A5. Every studio action has a verb an MCP test drives (`tools/verification/mcp/`). **Accepted (2026-12-06):** the
  studio's calls against `time_travel` actions: position, branches (list, info, switch, switch back, create, update,
  delete, prune) -> `branch_*`, seek, cause-chain, activity, timeline, pause / resume -> `control_execution`, start /
  stop / resume / invalidate, bookmarks (add, note with rename and color, delete), inputs, watches, memory-series,
  find-event, screen-at (`test_ttd_past_reads`), labels (`manage_symbols`, `test_symbols`), the live picture
  (`capture_media`). The four the scripts did not drive yet are in
  `test_time_travel.test_the_studio_verbs_markers_step_forward_bookmark_rename_lineage_dump`: `markers`,
  `step_forward_instruction`, a bookmark's rename and color, `dump` with `lineage` and its `load`.
- Soak (2026-12-06, `live_acceptance.py --soak 600`, `TtdStudioLiveSoak`): a whole window at 2560x1400 worked for 10
  minutes on the 50k-frame session (seeks, branch switches, plays at +-1/4/16x, zooms, folds, watches, Find All, Why,
  about 850 cycles). macOS release: no move waited (the slowest seek or switch 391 ms), the heap grew with the
  thumbnail cache (674 of its 1200 kept, 36 -> 107 MB; RGB32 at 96 px high, about 45 KB of pixels each) and fell to
  25 MB when the window closed, the resident memory peaked at 185 MB; a repaint 1-5 ms. The first runs found a deadlock
  in the core, not the studio: `screen-at` took the CPU before the TTD control lock while `find-event` held the lock
  and stepped frames; both waited for minutes and the studio dropped its connection (no pong in 30 s) and re-attached.
  Fixed (the lock first, then the CPU; `SwitchWriteJournal` had the same order). Sanitizers on the Linux build host:
  the offline tests under ASan + LSan and valgrind memcheck clean, under TSan only races inside uninstrumented Qt's
  raster threads; the live soak under ASan (release emulator) found two bugs of the tests (the fake connection
  freed the reply it was running; a random pick from a branch table being read again) and none of the studio.
  Why the drop could not reconnect: the short TTD verbs ran on the WebAPI's two HTTP workers, so a verb waiting for
  the control lock behind a search held its worker, and with both held nothing answered (no ping, no upgrade of the
  studio's new socket). Since 2026-12-06 they run on a serial queue per emulator off the workers; only the lock-free
  reads (`position`, `status`, the journal build's cancel) answer on a worker
  ([WebAPI TTD rules](../../emulator/design/control-interfaces/webapi-interface.md#time-travel-debugging)).
- A8. A new window shows the lanes and the filmstrip only and makes no calls but the branch table and thumbnails;
  expanding shows the blocks, a hidden block makes no calls; a counter's bars equal the `timeline` bucket values
  of the same window. **Accepted live (2026-12-05):** a new collapsed window asks only what attaching reads
  (position, branches, bookmarks, input holds, markers, the watch list) and the filmstrip's `screen-at`, no block's
  verb; expanded, the Counters' buckets equal a direct `timeline` call of the same window; hidden blocks ask nothing.
  Found on the way and fixed: the Watches block read `memory-series` while collapsed (the values are now read only
  while the block is open, a missed change read once on opening), and a view wider than 500 x 3 px asked the same
  `timeline` window again after each answer (the verb's 500-bucket cap never met the wanted resolution).
- A9. On a recording of a tape load, the memory block lights the loaded range in the frames the loader wrote it
  (checked against `coverage scan --kind written`), and a click on a lit cell lands on a write in that band.
  **Accepted live (2026-12-05)** with a scripted copy (`LDIR` of 2 KB in one frame) in place of a tape loader: the
  copied bands lit in exactly the scanned frames, the band's Find from the lit cell lands on the copy's write.
- A6. On a recording where a program variable gets a known bad value: Find *Memory becomes V* from the start puts
  the playhead on the write (frame, T-state, PC equal to the verb's hit), and Why from there lists the same links
  as `cause-chain` for that byte and moment. **Accepted live (2026-12-05).**
- A7. A watch track on that variable shows a change exactly at the frames `memory-series` reports, the header's
  value equals `memory-at` at the playhead on sampled frames, and a click on a change lands on the write; the list
  survives `ttd dump` + `ttd load` and an MCP `time_travel watches` sees what the studio added. **Accepted live
  (2026-12-05):** the changes against `memory-at` at every frame start, the list through `GET ttd/watches` (the verb
  MCP forwards to).
- Live acceptance of A1, A2, A3, A6, A7, A8, A9 and the R7a measurement: `tools/verification/ttd-studio/live_acceptance.py`
  records a scripted program on a Pentagon (offscreen `unreal-qt`) and runs `unreal-ttd-studio-tests
  --gtest_filter='TtdStudioLive.*'` against it, then records a 50k-frame trunk with three forks and runs
  `TtdStudioLiveSession.*`: the studio's models over a real WebSocket, each answer compared with the verb asked
  directly. Green on the Linux build host (three runs) and on macOS. The cpu space of the
  Memory block reads nothing on a session loaded from a file (no CPU mapping kept; *Automatic* shows the pages), so
  A9 runs before A7's load.

## 2. References and what we take

| Source | What we take |
|--------|--------------|
| unem recordings, 2026-09-29 and 2026-09-30 (not in the repository; the first is described in [reference-branched-ttd-ui.md](../2026-09-29-model-what-if/reference-branched-ttd-ui.md)) | Lanes per branch with the active one highlighted; a branch appears at the fork with zero length; a click on a lane switches; status in time (`position 19.4 s (-3.23 s to the branch end)`); the second recording adds: big time readout `0:16.03` + `frame 803 +4 T`, the transport `|< (rec< <| < || > |> >rec) >|`, a speed dial `-16 ... -1 1 ... 16 max`, a hover card with the picture of the moment under the cursor and its locator (`main · branch end · 0:15.82 frame 802 +65157 T line 285`), (its memory activity strip is not taken, owner 2026-12-04) |
| Owner's UI spec, 2026-08-03 (`UI-SPEC.md` with an HTML prototype and Qt sketches; not in the repository) | The palette tokens and marker hues, the lane geometry (ruler 26, parts 22, filmstrip 78, markers 30), the ruler LOD by T-states, the filmstrip cache rule (slots on a frame grid so panning keeps them), the interaction contract (drag seeks, wheel zooms about the cursor, dwell cards, follow margin 8 %), the keyboard + HUD table, the widget inventory around one `Session` object |
| FilmCraft (storytold, Rust / egui, MIT / Apache-2.0) | NLE layout: tracks with a header column, clips, a ruler with colored markers, a playhead through every track, a big timecode, the Program monitor; the command-registry rule (every panel action is a command the automation runs) |
| AniCraft (storytold, Rust / egui) | Layer rows with color chips, keyframe dots and span bars, the frame-number ruler with a red playhead tab, the bottom status line |
| POC 027 (retired) | The lesson: no own file reader |
| `TtdWidget` branch lanes | Not reused as code (new interface); the verbs it calls are the same |

Only behaviour and layout ideas are taken from FilmCraft / AniCraft; no code is copied (C++ / Qt here, Rust / egui
there).

## 3. Layout

![TTD Studio v3 mockup](mockups/ttd-studio-v3.png)

![v3 controls, 2x](mockups/ttd-studio-v3-controls.png)

The mockup ([mockups/](mockups/README.md), v3 current) and the schematic below show the same window. Icons are the
studio's own set ([mockups/icons/](mockups/icons/)): SVG, 24 x 24 grid, 1.75 px round strokes, `currentColor`; in the
app they are Qt resources drawn through `QSvgRenderer` into cached pixmaps per size and theme color (no per-paint SVG
parsing). Type: Inter for UI text, JetBrains Mono with tabular digits for every number (times, frames, addresses),
both bundled as application fonts ([mockups/fonts/](mockups/fonts/)).

```
+--------------------------------------------------------------------------------------------------+
| unreal-ttd-studio — Pentagon 128K · instance 0f3a… · recording           [Attach v] [Theme] [?]  |
+-------------------------------------------------------------+------------------------------------+
| PROGRAM (the machine, after seek)                           | INSPECTOR                          |
|                                                             |  Branch "resume 3" · fork F 802    |
|                                                             |  length 1 204 fr · by webapi       |
|                   [ 256x192 + border ]                      |  tags: speedrun   note: …          |
|                                                             |  [Switch] [Rename] [Pin] [Delete]  |
|  F 1 104 +7 T · line 0                                      |                                    |
|                                                             |                                    |
+-------------------------------------------------------------+------------------------------------+
| 0:21.84   frame 1104 +7 T    |<<  <|  <  ||  >  |>  >>| ▸rec   speed -16 ··· 1x ··· 16 max      |
+--------------+-----------------------------------------------------------------------------------+
| TRACKS       | 14 s    15 s    16 s    17 s    18 s    19 s    20 s    21 s    22 s              |
|              |  ◆PART        ◆IRQ            ◆USER "boss"                ▲ playhead              |
| ▾ trunk    ● |=====================================                                              |
|   ▾ resume 1 |                 \========================                                        |
|       try 2  |                           \=================================                      |
|   resume 3 ★ |                                  \=====================[active]                  |
| Filmstrip    | [img][img][img][img][img][img][img][img][img][img]                                |
| Phases       | [ menu     ][ loading   ][ level 1                  ]                             |
| Markers      |   ◆      ◆        ◆   ◆                                                          |
| Input        |   [Q][Q]      [SPACE ]     [O][O][O]   [joy.fire]                                 |
+--------------+-----------------------------------------------------------------------------------+
| position 21.84 s (-3.23 s to the branch end) · 1 299 frames · 9.9 MB · 4 branches · connected    |
+--------------------------------------------------------------------------------------------------+
```

- **One monitor**, PROGRAM: the machine where it stands (after a click / drag = `seek`). No second, skim monitor
  (owner, 2026-12-03): hovering the filmstrip shows the thumbnail under the pointer enlarged in a card on the
  timeline itself (nothing over the branch lanes; the card asks the emulator for nothing). The emulator's own window keeps showing the machine as well.
- **Branch tree** in the track header: indent = parent, ● the trunk, ★ pinned, the active branch highlighted in the
  accent color, the others muted.
- **Themes** (owner, 2026-12-03): dark (the default look) with an amber accent and the red record button; light with
  neutral near-white panels and a deep blue accent (`#2563d9`), the record red kept apart from it
  (`apps/ttd-studio/src/widgets/theme.cpp`).
- **Tracks below the lanes** follow the active branch's lineage; a track with nothing to show takes no room. The
  timeline opens collapsed (lanes and filmstrip); the blocks of tracks are shown on expanding it (§7.0).

## 4. Client architecture

Built only with `-DUNREAL_TTD_STUDIO=ON` (root `CMakeLists.txt`, off by default until it lands; it also needs
`BUILD_QT_APPS`), which adds the program `unreal-ttd-studio` and its tests `unreal-ttd-studio-tests`.

```
apps/ttd-studio/
  src/net/        StudioConnection: WebSocket calls + topic subscriptions, REST fallback, reconnect
  src/model/      Session (one per attached instance): position, branches, timeline, markers, inputs,
                  view window, selection, playback; emits positionChanged, branchesChanged, viewChanged, …
                  Thumbnails (frame-grid keyed, LRU, filled asynchronously)
  src/widgets/    TimelineView (ruler + lanes + tracks, one QWidget painting with QPainter, no QGraphicsScene),
                  BranchTreeHeader, Monitor (program), TransportBar, TimeReadout, Inspector, HudOverlay
  tests/          QTest units for the model and the cache against a fake connection
```

- One `Session` owns the state; every view observes it (the UI spec's model). Calls are asynchronous with request
  ids; a newer skim request cancels an older pending one (only the latest frame under the mouse matters).
- WebSocket client (S0, owner 2026-12-02): `studio::WsClient` on `QTcpSocket`, with the RFC 6455 framing of the
  Stream Deck daemon moved unchanged into `shared/websocket` (`unreal-wsframe`, standard library only), which both
  link. Qt WebSockets is not installed on the build hosts or in CI: no new dependency.
- Access (S0, owner 2026-12-02): from loopback the read topics `run.state`, `ttd.position`, `ttd.branches` and
  `ttd.status` need no companion token ([WebSocket interface §1](../../emulator/design/control-interfaces/websocket-interface.md));
  other hosts still need one. Calls never needed it.
- Look (S0): Inter for text and JetBrains Mono for numbers are bundled (`resources/fonts`, OFL); the icon set
  (`resources/icons`, 24 x 24 SVG in `currentColor`) is rasterised by `QSvgRenderer` once per name, size, color and
  pixel ratio.
- Every user action maps to one verb call; the studio keeps no shadow state the emulator does not have.

## 5. Tracks and their sources

| Track | Source verb | Exists | Notes |
|-------|-------------|--------|-------|
| Ruler, playhead | `position`, `ttd.position` topic | yes | LOD per UI spec §5, units frame / time / T |
| Branch lanes | `branches` (published, never parks), `ttd.branches` topic, `branch-info` | yes | fork frame, length, creator, tags, pinned |
| Filmstrip, hover card | `screen-at` (png, `shown`) | yes, one frame per call | a batch form (G3) dropped by measurement |
| Phases | `timeline` (phases, tags `tape disk input net sound …`, buckets) | yes | `--file` reads a `.ttd` without loading it |
| Markers | `bookmark list`, `markers` (replay barriers) | yes | user markers = bookmarks with notes and tags |
| Input | `inputs` (G1: events and held spans of a lineage) | yes | reads while recording |
| Found (hits of a search) | `find-event` | yes | 7.2; pauses a live recording |
| Why (links of a cause chain) | `cause-chain` | yes | 7.3; pauses a live recording |
| Counters (bars per frame) | `timeline` buckets | yes | 7.5; optional block, visible window only |
| Memory activity (address x time) | `activity` (G4, the coverage index) | yes | 7.6; optional block, visible window only |
| Watch (a variable per row) | `memory-series` (`changes_only`), `labels` | yes | 7.4; reads while recording |

## 6. Interaction

From the UI spec: drag seeks, wheel zooms about the cursor, Shift+wheel pans, hover cards at once (no dwell), the
follow margin, `space` play, `J` `K` `L` shuttle, arrows step a frame, `M` a mark. The keyboard and mouse card
(`?` / `F1`) lists exactly what is bound. Added for branches and input:

| Gesture | Result | Verb |
|---------|--------|------|
| hover the filmstrip | a card on the timeline shows the thumbnail under the pointer enlarged (nothing over the lanes) | none (the strip's own `screen-at`) |
| click / drag a lane | that branch becomes active and the machine goes there | `branch-switch` (frame, tinframe) |
| click / drag the timeline while playing | the playhead moves, the mode stays (owner, 2026-12-03): paused stays paused, a play goes on from the new frame at its speed; at 1x the machine pauses, seeks, and resumes once the seek has landed (the play is the studio's own mode, not the lagging `run.state`) | `pause`, `seek`, `resume` (or `branch-switch` first) |
| `?` / `F1` / the header's ? | the keyboard and mouse card over the window (any key or a click closes it; the window's keys stay quiet meanwhile) | none |
| right-click a branch's name in the tree, or the branch rows of the inspector | switch to it; rename, tags, note, color (the tag palette, or none: main one color, every other branch another), pin / unpin; delete it with its forks (with confirm); switch back; a new branch at the playhead; save this lineage or every branch; prune by made-by, tag, name prefix, length (a dry run lists what goes, then confirm) | `branch-switch` (also `to=previous`), `branch-create`, `branch-update` (name, tags, note, pinned, color), `branch-delete`, `branch-prune`, `dump` (`lineage`) |
| click a diamond on the ruler, `[` / `]` | the playhead goes to that barrier (a moment a replay stops at: tape, disk write, debugger edit, reset), its hover names it | `markers`, `seek` (frame, tinframe) |
| `B` / `Shift+B` | a new branch at the playhead (asks a name) / switch back to the branch left last | `branch-create`, `branch-switch to=previous` |
| click the Tags row of the inspector, or Tags… in a branch's or mark's menu | edit the tags as chips: typing then Enter, space or comma adds one (letters, digits, `_ . -`), its × or Backspace on the empty input removes one, Enter applies, a click outside applies, Esc drops the edits; the same painted look on every platform | `branch-update tags`, `bookmark-note tags` |
| `Ctrl+F` / `/`, then `Enter` / `F3`, `Shift+F3` | find the next / previous hit from the playhead; hits as ticks and a list, a click goes there (7.2) | `find-event` |
| `Ctrl+Shift+F`, or *Why?* on a watch, a hit or an address | the cause chain of the value at the playhead as a tree and as dots on the timeline; a click goes to a link's moment (7.3) | `cause-chain` |
| `Ctrl+W`, *Add watch…*, *Watch this* (Found, Why, a Memory cell) | add a watch track (the address a number or a label); right-click its name to edit, remove, reorder, or drag it to another row (7.4) | `memory-series`, `labels`, G5 |
| `Delete` / `Backspace` on the selected branch (a click in the tree or on a lane selects it; framed in the tree; nothing selected: the active branch) | asks, naming what goes (the branch, its forks, how many are pinned, the frames), then deletes them; on the machine's lineage the machine first goes to the parent at the fork (the emulator keeps the machine's own line). The root, shown as `main` (the emulator calls it `trunk`; owner, 2026-12-04; a single branch shows as a narrow column with its name only): the whole history is cleared (the recording stops, `invalidate`), the machine stays where it is and Record starts a new recording (owner, 2026-12-04) | `branch-switch`, `DELETE branches/{id}?force=true`; trunk: `stop`, `invalidate` |

## 7. Tracks and panels in detail

### 7.0 Collapsed and expanded

Mockups: [collapsed](mockups/ttd-studio-v5-collapsed.png), [expanded](mockups/ttd-studio-v5-expanded.png).

- **Collapsed** (the default, and what a new window shows): the ruler with the markers, the branch lanes and the
  filmstrip. Enough to see the history, pick a branch and a moment; nothing is asked of the emulator beyond the
  branch table and the thumbnails.
- **Expanded**: a disclosure on the active branch's row in the header column (`▸` / `▾`, or `E`) opens the blocks
  under the filmstrip. They all follow the active lineage, top to bottom:

  | Block | Rows | Source | Shown by default when expanded |
  |-------|------|--------|-------------------------------|
  | Input | one per control used (7.1) | `inputs` | yes |
  | Phases | one (the phase bars) | `timeline` | yes |
  | Find | Found, Why (7.2, 7.3) | `find-event`, `cause-chain` | while a search or a chain is open |
  | Watches | one per variable (7.4) | `memory-series`, G5 | yes, when the list is not empty |
  | Counters | one per chosen counter (7.5) | `timeline` buckets | no |
  | Memory | the activity map (7.6) | G4 | no |

- **A block's header** (a row in the header column) folds the block to one line (`▸ Counters 3`) and has a menu:
  hide the block, and the block's own choices (which counters, which memory space). The *Tracks* button in the
  header column lists every block with a check to show or hide it.
- **Cost**: a hidden or folded block makes no calls; Counters and Memory ask only for the visible window, at the
  resolution of the pixels, again after a zoom or pan settles (as the thumbnails do).
- **Kept**: which blocks are shown and folded is a view setting of the studio (QSettings), not of the recording; the
  watch list itself is kept with the recording (7.4).


### 7.1 The input track (read-only)

The recorded input of the active lineage (`inputs`, G1) as clips from press to release, on a row per device that was
used (the ZX keyboard first, then the joystick, mouse, pad, ...; past 8 rows the rest share one; owner 2026-12-04: a
row per key was too much). Holds that overlap, and clips a few pixels apart at the zoom, are one clip naming its
controls ("CAPS L", "L O A D"). A hold still down runs to the lineage's end; a hover lists every hold under the
pointer: the control, its press and release. It reads the
past only: nothing on it is edited (owner, 2026-12-04).

### 7.2 Find: when did it happen

Mockups: [find](mockups/ttd-studio-v4-find.png), [why](mockups/ttd-studio-v4-why.png), [watch](mockups/ttd-studio-v4-watch.png)
(drawn in the built app's dark theme; numbers illustrative).

The question a developer brings to a recording is "when did this go wrong": a variable took a bad value, the code
reached a place it should not, the screen got cleared, a port got written. Find answers it on the timeline with
`find-event` (no new verb).

- **The find bar** (`Ctrl+F`, `/`): one line over the timeline. A kind and its fields, as the verb takes them:
  - *Memory*: an address or a label (completed from `GET /labels`, resolved by `/labels/resolve`), byte or word, a
    condition (`changed`, `becomes V`, `equals V`, `increased`, `decreased`, `bit set B`, `bit clear B`);
  - *Code*: an address, a range or a label (`exec`: when it ran);
  - *Port*: in / out, port, mask, value;
  - *Border*: any change or a colour;
  - *Key*: a key, pressed or released (the input track's hold and when the program read it);
  - *Screen*: changed by at least N %, or cleared.
- **Where it looks**: the active lineage. `Enter` / `F3` finds the next hit after the playhead, `Shift+F3` the one
  before it (`order=last` in the window that ends at the playhead); *All* lists every hit of the lineage.
- **Hits** are ticks on a *Found* row under the ruler (one hue, the selected hit brighter) and a list in the
  inspector's *Found* tab: frame:T, PC and its label, the instruction, before -> after, and why. A click on either
  moves the playhead to the hit's frame and T-state; the emulator's debugger windows follow the machine there.
- **Calls**: the verb answers at most 100 hits per call with `more` / `next_from_frame`; the studio walks the lineage
  in windows of a few thousand frames, the newest window first after the playhead, one call in flight, and shows
  the progress in the bar; `Esc` stops after the window in flight (a `find-event` job cannot be cancelled, so
  windows stay short). A new search drops the old hits; the last ten searches are kept in the bar's history.
- **While recording**: `find-event` pauses a live recording (D8). As with the filmstrip ("while recording, just
  wait", owner 2026-12-03) the bar stays usable but says *pause to search*; a search starts once the machine stops.
- **From other places**: a key clip on the input track (*When was this read?*), a watch track's change (7.4), a
  cause link (7.3): each fills the bar and runs it.

### 7.3 Why: where did this value come from

A hit says *when*; the next question is *why that value*. Why runs `cause-chain` at the playhead (no new verb).

- **The target**: a byte or a word (an address or a label) or a register. It comes from the place asked: a watch
  track at the playhead (*Why is lives = 0 here?*), a Found hit (the byte it wrote, at the moment after the write),
  or typed into the find bar's *Why* mode (`Ctrl+Shift+F`).
- **The Why panel** (a tab of the inspector): the chain as a tree, one row per link, the way the verb gives it
  (depth first): the kind as a short badge (`store`, `load`, `copy`, `computed`, `constant`, `port`, `block`,
  `modify`, `return`, `interrupt`, `initial`, `rom`, `device`), the name (address with its label or register), the
  value, frame:T, PC with its label and the instruction. A link that stopped says why (`depth`, `max_links`,
  `max_frames`, `barrier`, `seen`) and offers *Follow* (a new call at that link's name and moment, its answer
  grafted under it).
- **On the timeline**: a *Why* row under the ruler draws each link as a dot at its moment and joins a link to its
  inputs, older to the left, so it is seen at once whether the cause is two instructions back or two minutes.
  Hovering a dot lights its row and the reverse; a click moves the playhead to that moment.
- **Lifetime**: a chain is read once (the history it reads does not change); a branch switch or a new target
  replaces it. `cause-chain` replays the frames it needs and pauses a live recording: the same *pause to ask*
  rule as Find.

### 7.4 Watch tracks: a variable over time

A watch track is one memory variable of the program (lives, score, a level number, a pointer, a state byte) drawn
along the active lineage, a row per variable under the input track. It shows at a glance *when* a value changed;
with Find and Why it closes the loop: see the step -> click it -> the write -> Why.

- **Look**: the header column shows the name (the label, or the address) and the value at the playhead. The row
  draws the value in one of two forms, chosen per track:
  - *Values* (the default): a logic analyzer's bus view: a segment per stretch of an unchanged value with the value
    written inside when it fits (decimal, hex or binary), a slanted edge at each change; zoomed out, a tight run of
    changes reads as a hatched block;
  - *Graph*: a step line scaled to the value's range over the lineage, for coordinates, counters, timers.
- **Data**: `memory-series` (no new verb) over the active lineage with `changes_only`: one row per frame where any
  watched range changed, the value at the frame's start; up to 16 ranges in one call, one walk of the checkpoints,
  the machine does not move and a recording goes on. Read again as the input track is: a branch switch, a branch
  table change, a recording that pauses or ends, every 50 frames while recording. A change inside one frame that is
  undone before its end is not seen (frame-start values); Find with *exact* sees it.
- **Precision on demand**: a click on a change moves the playhead to that frame and runs Find *Memory changed* for
  that frame only, so the playhead lands on the write itself (its T-state, PC and instruction in the Found tab);
  *Why* from there is one key.
- **Adding**: `+` in the tracks header, `Ctrl+W`, or *Watch this* on an address in the Found or Why list. A small
  form: address or label (completed from the labels), byte / word, signed or not, decimal / hex / binary, *Values*
  or *Graph*, a name (default: the label).
- **Managing**: right-click a watch's name: edit, remove, move up / down (or drag in the header); at most 16 (one
  `memory-series` call).
- **Kept with the recording** (owner, 2026-12-04): the watch list is session metadata like the branch names and
  colors, appended next to the recording (the `.ttd` is never rewritten) and travelling with it, so a tester's
  recording opens with the variables they watched. The studio reads and writes it through G5 only; another client
  (an agent over MCP, a second studio) sees the same list, and a `ttd.watches` topic revision says when to read it
  again.

### 7.5 Counters: what the frame did

A counter row draws one number per frame (per bucket of frames when zoomed out) as bars, scaled to its own maximum
in the view, the value under the pointer in the hover card. The numbers come from `timeline` buckets, which the
session already holds (no new verb): the counters a developer asks "when did the loader start", "where does the
music stop", "when does it page" with.

- **The menu of counters**: OUT and IN (total, or per device: #FE, AY, #7FFD, a disk controller, as the port map
  names them), border changes, beeper toggles, AY writes, sectors read, paging changes, RAM pieces changed, frames
  that wrote the screen, frames that started halted, key events, interrupt vectors taken.
- **Default set** when the block is first shown: OUT per device used, RAM pieces changed, screen-writing frames.
- **Missing data** (a loaded file with no port journal, frames not indexed): the row says so in place of bars, as
  `missing[]` gives it.
- A click on a bar seeks to the start of its bucket; *Find…* on a bar fills the find bar (7.2) with the matching
  search (a port, the border) over that bucket.

### 7.6 Memory activity: what changed where

The map draws the address space (rows: 64 KB as the CPU sees it, or one physical page / bank) against time (the
view's columns): a cell is lit where a byte of that row's address range was written (magenta), read (green) or
executed (white) in that column's frames, brighter for more. It shows at once a loader filling memory, code moving
from one area to another, a buffer cleared every frame, the screen drawn, a bank switched in.

- **Rows**: 16 to 256 address bands (zoom on the address axis with Ctrl+wheel over the map); the header column
  shows the band addresses and the labels that fall in them.
- **Choices** (the block's menu): the space (CPU view, a page, VRAM), which of write / read / exec are drawn.
- **Data**: G4 below, from the coverage index (built on first use; the block says *indexing* with the progress).
- **Precision on demand**: a click on a cell seeks to its first frame and opens Find (7.2) *Memory changed* /
  *Code ran* over that band and those frames, so the next step lands on the instruction; *Watch this* on a band adds
  its first byte as a watch (7.4).

## 8. Core work (new verbs, every plane)

| Id | Verb | What | Why the existing verbs do not do it |
|----|------|------|-------------------------------------|
| G4 | **Landed (2026-12-05).** `ttd activity [--from F] [--to G] [--columns N] [--rows R] [--page-rows P] [--space auto\|cpu\|ram] [--kinds executed,written,read]` | An address x time grid over the active lineage: per cell the count of distinct addresses of the band written / read / executed, from the coverage index (recorded while capturing, on by default; `covered` and `covered_from` / `covered_to` say what is indexed). Space cpu: the 64 KB through the checkpoint's window map (a live recording; a loaded session has no map, so `auto` answers ram there); ram: per physical page touched. VRAM and the other spaces' virtual pages and a single page view are left out until asked. 15,000 frames of a disk demo in 0.3 s, a 750-frame window in 4 ms with the machine standing; during a play the machine is held 5 ms at a time with 1 ms between (owner: the play comes first), so the whole history takes about 0.5 s and the play keeps 48 fps | `coverage scan` answers per address, `coverage summary` per time, neither a grid for drawing |
| G5 | **Landed (2026-12-05).** `ttd watches [list \| set JSON \| add NAME ADDR [--space S] [--size 1\|2] [--signed] [--format dec\|hex\|bin] [--view values\|graph] [--position P] \| update NAME [--name NEW] [fields] \| remove NAME \| move NAME POS \| clear]` | The session's watch list (7.4): at most 16 entries `{name, space, address \| offset, page?, size, signed, format, view}` (space `cpu` or a memory's name, `ram7` naming the page too), names unique (1..64 bytes); every answer is the list with each entry's `memory-series` range and a `revision`. Kept with the recording's metadata: each edit appends a record where the branch edits go (the recording folder's index, a loaded file's `.ttd.meta` sidecar), a saved `.ttd` carries it as holder stream 20, a load replaces the list with the file's (none: empty); an invalidate or a new recording keeps it (a new recording's folder gets it at the next edit). The `ttd.watches` topic: `{available, count, revision}`. Code: `core/src/debugger/ttd/ttdwatches.*`, `ttdcontrol.cpp` (`Watches`); tests `ttdwatches_test.cpp` | nothing holds per-session UI metadata other than branches and bookmarks; bookmarks' `--watch` is a list per mark, not one for the session |
| G1 | **Landed (2026-12-04).** `ttd inputs [--from F] [--to G] [--branch B] [--kinds K] [--limit N]` | The recorded input events of a frame range on a branch's lineage: frame, tinframe, device, key / button, down / up, plus held spans paired | `explain-frame` gives one frame; `port-events key` sees port reads, not the input the user gave |

Each lands with its tests (`core/tests/debugger/ttd/`), the OpenAPI entry, MCP `time_travel` action and a live MCP
script. **G3 (several frames' pictures in one call) dropped by measurement (2026-12-03):** one `screen-at` per frame
is a few ms, a strip of 50 fills in well under a second coarse-first, and `/ttd/position` polls stay a few ms
meanwhile. **G2 dropped (owner, 2026-12-04); G4 back as an optional block (owner, 2026-12-04)**, see the owner decisions.

## 9. Phases

| Phase | Content | Done when |
|-------|---------|-----------|
| S0 | **Landed a1fe2b1f4 (2026-12-03), built with `-DUNREAL_TTD_STUDIO=ON`.** App skeleton: CMake target `unreal-ttd-studio` (Qt app like `unreal-screen-viewer`), connection (WebSocket calls + topics, reconnect), instance picker, `Session` model, fake connection for tests | attaches to an instance, shows `position` and `branches` text, survives an emulator restart |
| S1 | **Landed a1fe2b1f4 (2026-12-03).** Also real-time 1x play with sound, the preview cropped to the overscan viewport. TimelineView: ruler + LOD, zoom / pan, playhead, branch lanes as a tree, switch by click, transport + speed dial, time readout, status line, Program monitor | A1, A3 |
| S2 | **Landed (2026-12-03).** Filmstrip + hover card on the timeline, no skim monitor (owner) (`screen-at`, one call in flight, coarse-first fill, nearest the pointer first; cache keyed by the holding branch and the frame, 1200 thumbnails; waits while recording / seeking, fills while the history plays: `screen-at` off a recording holds the CPU for its replay only, the machine goes on; a run-control refusal retries after 1 s). A click or a branch switch keeps the play mode. G3 dropped by measurement | A2 |
| S3 | **Landed (2026-12-05).** Marks (a1fe2b1f4: M, rename, tags, color, delete; `ttd.bookmarks` topic). Branch management: delete (tree context menu, `Delete` / `Backspace` with confirm; deleting `main` clears the history for a new recording); branch colors (main navy by default, the forks dark gray, a palette color per branch, shown as a bar left of the name in the tree and the inspector; the machine's branch full strength and thicker), rename, tags (chips: add, remove), note, pin from the branch menu (tree and inspector); every edit is appended next to the recording at once (the `.ttd` is never rewritten; losing that metadata is not fatal). The barriers track: `ttd/markers` of the active lineage (read with the input track: attach, branch switch, table change, a recording pausing or ending, every 50 frames while recording) as diamonds on the ruler colored by kind (tape, disk, debugger edit, reset, other) with a dashed guide down the lanes, the hover naming kind, reason and moment, a click and `[` / `]` seeking to one at its T-state. Every branch verb reachable from the UI: switch back (`to=previous`, `Shift+B`), a new branch at the playhead (`B`, the active branch's menu, the lanes' menu; `created_by` ttd-studio), *Save this lineage as…* / *Save all branches as…* (`dump` with / without `lineage`, the path on the emulator's machine), *Prune branches…* (made by, tagged, name prefix, shorter than; pinned=false so an empty form is still a filter; a dry run lists what would go, a second confirm deletes). Phases: S10 | every branch verb reachable from the UI |
| S4 | **Landed (2026-12-04).** G1 + input track read-only: one row per control the active lineage used, a clip per hold from press to release (since 2026-12-04 a row per device, overlapping or adjacent holds one clip naming its controls), a hold still down runs to the lineage's end; a hover names the control, its press and release. Read again on a branch switch, a branch-table change, a recording that pauses or ends, and every 50 frames while recording | input clips match `explain-frame input` on sampled frames (core test `TTDInputsSession_Test`: the verb's holds equal `explain-frame`'s held keys on every frame) |
| S8 | **Landed (2026-12-05).** Find and Why: the find bar (`Ctrl+F` / `/`, `Ctrl+Shift+F` for Why; Memory, Code, Port, Border, Key, Screen with the verb's fields; Previous / Next / All, `F3` / `Shift+F3`, Stop and `Esc` after the window in flight, the last ten searches), the lineage walked in windows of 3000 frames from the playhead, one `find-event` call in flight; the Find block's Found and Why rows; the Found and Why tabs beside the inspector (shown while a search or a chain is open; a click goes to the hit's or link's frame and T-state); *Why this value?* on a hit (the machine steps the hit's instruction, the chain is asked after the write); Follow on a link stopped for depth or the link limit (a call per input it did not follow, grafted under it); *pause to search* while a recording runs; another branch drops the hits and the chain. Labels in the find bar's address fields (Memory, Code, Why: completed from `GET /labels`, the query sends the address) and an optional page (`phys_page`) for Memory and Code (2026-12-05). Find from a cell of the Memory block came with S6's leftovers, *Watch this* on a hit and a link with S9. *When was it read?* on a ZX key's hold of the Input track: the playhead just before the press, Find *Key pressed* from there, the bar filled (2026-12-05; other devices' holds have no search, `find-event key` reads the ZX keyboard) | A6 |
| S9 | **Landed (2026-12-05).** G5 + watch tracks: the Watches block (shown while the list is not empty; a row per watch, the header the name and the value at the playhead's frame start), *Values* (a segment per run with the value inside when it fits, slanted edges, runs under 4 px hatched) or *Graph* (a step line scaled to the values read); one `memory-series` call for every watch (`changes_only`, 20,000 rows a page, at most 20 pages followed by `next_from_frame`), read again on a branch switch, a branch-table change, a recording that pauses or ends, every 50 frames while recording, a change of the ranges (not of the look); the list read on attach and when the `ttd.watches` revision moves. Add (`Ctrl+W`, *Tracks* -> *Add watch…*, the block's menu, *Watch this…* on a Memory hit in the Found tab or a memory link of the Why tab, *Watch this band…* on a cell of the Memory block), edit (a double click on the name), remove, move up / down or a drag of the name to another row, values / graph and the format from the name's right-click menu, all through G5. *Why is lives = 3 here?* in the same menu asks `cause-chain` for the watch's byte at the playhead (each byte of a word; CPU watches only: the chain names a byte by its CPU address, so a memory page's watch has none; 2026-12-05). The address field takes a label (`GET /labels` read as the form opens, a completer; the name defaults to the label, also for a number at a label's address; a label is a Z80 address, refused with a page space). A click on a change: the playhead to the start of the frame before it and Find *Memory changed* exact from there, so it lands on the write (cpu watches; a memory page's watch goes to the frame the value is new in). | A7 |
| S10 | **Landed (2026-12-04).** Collapsed (the default: lanes and a large filmstrip) and expanded timeline (`E`, the chevron on the active branch's row, the *Tracks* list): a smaller filmstrip and the Input, Phases and Counters blocks, each shown / hidden in *Tracks*, folded by its title, its menu on the title's `⋯` or a right click; the choice kept in the settings. Phases: the lineage's `timeline` phases once per lineage, a bar per phase in the block's title row, colored by its regime tags. Counters: the visible window's `timeline` buckets (asked once the window is still for 150 ms, one call in flight, width / 3 columns, at most 500), a bar per bucket; default OUT per device used, RAM changed, screen frames; any fixed fact or OUT / IN per device from the block's menu, device rows with short labels (full names in the menu and the tooltip). Hidden or folded blocks and a recording make no calls. The window's splitter fits the timeline to its blocks (at most 60% of the column) until the person drags it | A8 |
| S6 | **Landed (2026-12-05).** G4 + the Memory block: a pixel per cell scaled to the rows (about 160 px), the kinds as colors over the background, labels at each window (cpu) or page (ram), a hover per cell, the menu's space, bands and kinds (remembered); it reads on during a play (the next page asked before the turn), not while recording. A right click on a cell: *Find when it changes…* (the band's first byte, a RAM page's band with its `phys_page`), *Find code run in it…* (CPU and ROM bands), the find bar filled in (2026-12-05); *Watch this band…* came with S9. `Ctrl+wheel` over the map doubles or halves the bands (16..256 over 64 KB, 2..32 per page, remembered; 2026-12-05) | A9 |
| S7 | **Landed (2026-12-04).** Themes (dark / light / system, since S1); the keyboard and mouse card (`?` / `F1` / the header's ? button) filled from the same table that binds the keys, so it lists exactly what works; accessibility: every panel has a name and a live description, the painted controls (transport buttons, readout, speed bar, theme switch, ?) are child elements with name, role, state, place, shortcut and a press action; built and tested on macOS (clang), Linux (gcc) and Windows (MSVC) | A5, Qt tests green on Linux |

Each phase: build, its tests, the live MCP scripts for any new verb; land per phase on owner request.

## 10. Tests

- Model and cache units against a fake connection (no emulator): branch tree from a `branches` answer, LOD steps,
  frame-grid thumbnail keys, input clip pairing, find windows and paging (the newest window first, one call in
  flight, `Esc` after the window), the cause tree from a `cause-chain` answer and Follow grafting, watch rows from
  `memory-series` answers (changes, truncation and `next_from_frame`), the header value at the playhead.
- Core: each new verb's tests on synthetic sessions (`core/tests/_helpers/ttd*`).
- Live: an MCP script per new verb; one studio smoke run offscreen on the Linux host (attach, read; S8 / S9: a
  recording with a scripted bad value, a search, a Why and a watch, checked against the verbs' own answers):
  `tools/verification/ttd-studio/live_acceptance.py` (A6, A7, A9; A1, A2, A3, A8 and the R7a measurement since
  2026-12-05; `--soak SECONDS`: memory, speed and stalls of a whole window over a long session, since 2026-12-06).
- No pixel compares across platforms ([test rules](../../../core/tests/README.md)): count calls, thumbnails, rows.

## 11. Open questions (for the owner, when the phase comes)

- Name of the executable and window (`unreal-ttd-studio` used here).
- Whether `unreal-qt` gets a menu item "Open in TTD Studio" (launches the studio attached to that instance) — a
  one-line change outside the panel.
