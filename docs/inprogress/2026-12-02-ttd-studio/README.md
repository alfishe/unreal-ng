# TTD Studio: a visual time-travel editor with branches

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../../emulator/design/debugger/time-travel-debug/README.md)

Status: design, 2026-12-02. Nothing built yet.

A new standalone application, `unreal-ttd-studio`, that shows a TTD session the way a non-linear video editor shows
a sequence: a ruler, stacked tracks, a filmstrip, markers, a branch tree, and an input track that can be edited.
Editing the past forks a new branch; nothing recorded is ever lost.

Owner decisions (2026-12-02):

- A **new, separate interface**. The Qt panel (`unreal-qt/src/widgets/ttdwidget.*`) is not extended and not changed.
- A **standalone executable** (like `unreal-screen-viewer`) that talks to any emulator instance over WebSocket /
  WebAPI, not a window inside `unreal-qt` and not a mode of `unreal-debugger`.
- Version 1 covers **branches and an editable input track** (TAS-style: change the presses in the past, the history
  is recomputed into a new branch).

## 1. Charter

### Goals

1. See the whole history at once: every branch as a lane of a tree, where each one forks, how long it runs, what
   happens in it (phases, markers, input, ports, memory activity), with pictures.
2. Move through it like footage: scrub, skim without moving the machine, play forward and backward at any speed,
   step by frame / scanline / instruction.
3. Manage branches visually: create, switch, rename, tag, note, pin, delete, compare two branches side by side.
4. Edit the input of the past: move, stretch, delete and insert key and joystick presses on a track; the edit
   becomes a new branch recomputed from the first changed frame.

### Requirements

- R1. Every action goes through a TTD verb (`ttd::TTDControl`) over WebSocket calls / REST. The studio never reads
  the `.ttd` format itself (POC 027 died because its reader was tied to the v1 format).
- R2. Every new capability the studio needs is a verb on every plane (CLI, WebAPI / WebSocket, MCP, Lua, Python),
  documented in [command-interface §8](../../emulator/design/control-interfaces/command-interface.md#8-time-travel-debugging-ttd)
  ([automation planes](../../guidelines/automation-planes-guidelines.md)). The studio is one more client of them,
  so an agent can do everything the studio does.
- R3. Reads never park the machine ([session rules](../../emulator/design/control-interfaces/command-interface.md#ttd-session-rules)): the
  studio may be open while a game runs and records; it reads `position`, `timeline`, `memory-series` and the
  published branch list, which do not move or pause the machine. `screen-at` holds the CPU for one replay (a few ms)
  and the machine goes on: a 1x play keeps its frame rate with `screen-at` back to back (measured 2026-12-03, about
  110 calls/s). It pauses a running recording for browsing (D8), so the filmstrip and its hover card wait while a
  recording runs or a seek is on its way and show what they have (owner, 2026-12-03: "while recording, just wait");
  while the history plays they fill.
- R4. Changes are pushed, not polled at a high rate: the `ttd.position` and `ttd.branches` topics drive the
  playhead and the lane tree; a full re-read happens only on a topic event.
- R5. Reconnect is normal: the emulator may restart, the
  studio waits and re-attaches, never starts an emulator itself.
- R6. Machine timing comes from the session (`fps`, T per frame, T per line from `ttd position` / `status`), never a
  hard-coded 48K / Pentagon table.
- R7a. Native and fast: C++ / Qt Widgets only. The timeline, lanes, filmstrip and monitors are custom widgets painted with `QPainter` (dirty-rect repaints, cached pixmaps per lane, no per-item objects). No QML, no Qt WebEngine / webview, no `QGraphicsScene`. Target: a full timeline repaint under 4 ms at 2560 px width on the build hosts.
- R7. Zero warnings on gcc / clang / MSVC / MinGW; runs on macOS, Linux, Windows.

### Constraints

- No change to the emulation thread's cost when the studio is closed (it is a separate process).
- No change to `TtdWidget`, the Embedded debugger's TTD controls or eCat.
- Not in scope (owner decisions that stand, see the TTD index "Not planned"): merging branches, forks to other
  models, loads as branch points (D42), media in the stream (P4).

### Acceptance criteria

- A1. Attach to a running instance with a recording: the lanes show the trunk and every branch with correct fork
  points and lengths; the playhead follows the machine within one topic event.
- A2. Skimming the filmstrip while a machine records sends no `screen-at` and does not pause the recording
  (`recording_paused` stays false, the machine's fps and `/ttd/position` latency unchanged; checked over WebAPI).
- A3. Scrub and play backward at 1x / 4x / 16x on a 50k-frame session without the studio's UI thread blocking on a
  call (every call is asynchronous).
- A4. Delete one key press on the input track, apply: a new branch forks at that press's frame, its remaining
  input equals the parent's minus that press, and a `replay-check` of the new branch passes.
- A5. Every studio action has a verb an MCP test drives (`tools/verification/mcp/`).

## 2. References and what we take

| Source | What we take |
|--------|--------------|
| unem recordings, 2026-09-29 and 2026-09-30 (not in the repository; the first is described in [reference-branched-ttd-ui.md](../2026-09-29-model-what-if/reference-branched-ttd-ui.md)) | Lanes per branch with the active one highlighted; a branch appears at the fork with zero length; a click on a lane switches; status in time (`position 19.4 s (-3.23 s to the branch end)`); the second recording adds: big time readout `0:16.03` + `frame 803 +4 T`, the transport `|< (rec< <| < || > |> >rec) >|`, a speed dial `-16 ... -1 1 ... 16 max`, a hover card with the picture of the moment under the cursor and its locator (`main · branch end · 0:15.82 frame 802 +65157 T line 285`), and a **memory activity strip** under the lanes: address (`#0000 .. #C000`) by time, reads green, writes magenta, the visible effect of the program over time |
| Owner's UI spec, 2026-08-03 (`UI-SPEC.md` with an HTML prototype and Qt sketches; not in the repository) | The palette tokens and marker hues, the lane geometry (ruler 26, parts 22, filmstrip 78, markers 30), the ruler LOD by T-states, the filmstrip cache rule (slots on a frame grid so panning keeps them), the interaction contract (drag seeks, wheel zooms about the cursor, dwell cards, follow margin 8 %), the keyboard + HUD table, the widget inventory around one `Session` object |
| FilmCraft (storytold, Rust / egui, MIT / Apache-2.0) | NLE layout: tracks with a header column (name, lock, eye, solo), clips with thumbnails, a ruler with colored markers and work-area bars, a playhead through every track, a zoom scroll bar with two handles, a big blue timecode, the Source / Program monitor pair; the command-registry rule (every panel action is a command the automation runs) |
| AniCraft (storytold, Rust / egui) | Layer rows with color chips, keyframe dots and span bars, the frame-number ruler with a red playhead tab, the bottom status line with render / cache numbers, onion skin (here: ghosting a neighbour frame or the same frame of the sibling branch) |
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
|  F 1 104 +7 T · line 0                                      |  -------------------------------   |
|                                                             |  Selection: 3 presses F1180..1196  |
+-------------------------------------------------------------+  [Apply as branch] [Revert]       |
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
| Ports        |   ▂▂▅▂  ▂▇▂ (AY, #FE, #7FFD density)                                                 |
| Memory       |   address x time heat map: reads green, writes magenta, exec white                |
+--------------+-----------------------------------------------------------------------------------+
| position 21.84 s (-3.23 s to the branch end) · 1 299 frames · 9.9 MB · 4 branches · connected    |
+--------------------------------------------------------------------------------------------------+
```

- **One monitor**, PROGRAM: the machine where it stands (after a click / drag = `seek`). No second, skim monitor
  (owner, 2026-12-03): hovering the filmstrip shows the thumbnail under the pointer enlarged in a card on the
  timeline itself (nothing over the branch lanes; the card asks the emulator for nothing). The emulator's own window keeps showing the machine as well.
- **Branch tree** in the track header: indent = parent, ● the trunk, ★ pinned, the active branch highlighted in the
  accent color, the others muted; collapse a subtree to one summary lane.
- **Themes** (owner, 2026-12-03): dark (the default look) with an amber accent and the red record button; light with
  neutral near-white panels and a deep blue accent (`#2563d9`), the record red kept apart from it
  (`apps/ttd-studio/src/widgets/theme.cpp`).
- **Tracks below the lanes** follow the active branch's lineage (what `timeline` returns for it). A track can be
  hidden or soloed; heights are draggable.
- **Compare**: select two branches -> the hover card shows the same frame offset from the fork on each; a diff band on
  the ruler marks the frames where their screens differ (`diff` / `screen-at` hashes).

## 4. Client architecture

Built only with `-DUNREAL_TTD_STUDIO=ON` (root `CMakeLists.txt`, off by default until it lands; it also needs
`BUILD_QT_APPS`), which adds the program `unreal-ttd-studio` and its tests `unreal-ttd-studio-tests`.

```
apps/ttd-studio/
  src/net/        StudioConnection: WebSocket calls + topic subscriptions, REST fallback, reconnect
  src/model/      Session (one per attached instance): position, branches, timeline, markers, inputs,
                  view window, selection, playback; emits positionChanged, branchesChanged, viewChanged, …
                  ThumbnailCache, ActivityCache (frame-grid keyed, LRU, filled asynchronously)
  src/widgets/    TimelineView (ruler + lanes + tracks, one QWidget painting with QPainter, no QGraphicsScene),
                  BranchTreeHeader, Monitor (program), TransportBar, TimeReadout, Inspector, HudOverlay
  src/edit/       InputTrackModel (the parent's presses + pending edits), EditCommand (undo stack)
  tests/          QTest units for the model, the cache and the edit model against a fake connection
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
- Every user action maps to one verb call; the studio keeps no shadow state the emulator does not have, except
  unapplied input edits (they are the studio's document until applied).

## 5. Tracks and their sources

| Track | Source verb | Exists | Notes |
|-------|-------------|--------|-------|
| Ruler, playhead | `position`, `ttd.position` topic | yes | LOD per UI spec §5, units frame / time / T |
| Branch lanes | `branches` (published, never parks), `ttd.branches` topic, `branch-info` | yes | fork frame, length, creator, tags, pinned |
| Filmstrip, hover card | `screen-at` (png, `shown`) | yes, one frame per call | **G3**: a batch form for a strip |
| Phases | `timeline` (phases, tags `tape disk input net sound …`, buckets) | yes | `--file` reads a `.ttd` without loading it |
| Markers | `bookmark list`, `markers` (replay barriers) | yes | user markers = bookmarks with notes and tags |
| Ports | `port-events`, `timeline` buckets | yes | density per bucket |
| Input | `inputs` (G1: events and held spans of a lineage) | yes | reads while recording |
| Memory activity | `coverage` (`scan`, `summary`) per frame range | partly | **G4**: address x time buckets read / write / exec |
| Compare band | `diff`, `screen-at` | yes | |

## 6. Interaction

The UI spec's §7 and §8 tables stand (drag seeks, wheel zooms about the cursor, Shift+wheel pans, hover cards (at once, no dwell),
follow margin, `space` play, `Shift+space` reverse, arrows / Shift / Alt step frame / scanline / instruction, `,` `.`
markers, `M` marker, `A` `B` `L` loop). Added for branches and input:

| Gesture | Result | Verb |
|---------|--------|------|
| hover the filmstrip | a card on the timeline shows the thumbnail under the pointer enlarged (nothing over the lanes) | none (the strip's own `screen-at`) |
| click / drag a lane | that branch becomes active and the machine goes there | `branch-switch` (frame, tinframe) |
| click / drag the timeline while playing | the playhead moves, the mode stays (owner, 2026-12-03): paused stays paused, a play goes on from the new frame at its speed; at 1x the machine pauses, seeks, and resumes once the seek has landed (the play is the studio's own mode, not the lagging `run.state`) | `pause`, `seek`, `resume` (or `branch-switch` first) |
| double-click the gap after a fork | Branch Here (an empty branch at the playhead) | `branch-create` |
| `Ctrl+Alt+B` | previous branch | `branch-switch {to: previous}` |
| `?` / `F1` / the header's ? | the keyboard and mouse card over the window (any key or a click closes it; the window's keys stay quiet meanwhile) | none |
| `[` / `]` | previous / next sibling at the nearest fork | `branch-switch {to: prev_sibling / next_sibling}` |
| right-click a branch's name in the tree, or the branch rows of the inspector | switch to it; rename, tags, note, color (the tag palette, or none: main one color, every other branch another), pin / unpin; delete it with its forks (with confirm); later save lineage | `branch-switch`, `branch-update` (name, tags, note, pinned, color), `branch-delete`, `dump --lineage` |
| click the Tags row of the inspector, or Tags… in a branch's or mark's menu | edit the tags as chips: typing then Enter, space or comma adds one (letters, digits, `_ . -`), its × or Backspace on the empty input removes one, Enter applies, a click outside applies, Esc drops the edits; the same painted look on every platform | `branch-update tags`, `bookmark-note tags` |
| `Delete` / `Backspace` on the selected branch (a click in the tree or on a lane selects it; framed in the tree; nothing selected: the active branch) | asks, naming what goes (the branch, its forks, how many are pinned, the frames), then deletes them; on the machine's lineage the machine first goes to the parent at the fork (the emulator keeps the machine's own line). The root, shown as `main` (the emulator calls it `trunk`; owner, 2026-12-04; a single branch shows as a narrow column with its name only): the whole history is cleared (the recording stops, `invalidate`), the machine stays where it is and Record starts a new recording (owner, 2026-12-04) | `branch-switch`, `DELETE branches/{id}?force=true`; trunk: `stop`, `invalidate` |
| select two lanes, `C` | compare | `screen-at`, `diff` |
| drag a press on the input track | move it in time (snaps to frames) | studio edit |
| drag a press's edge | hold longer / shorter | studio edit |
| `Delete` on presses | remove | studio edit |
| `I` at the playhead | insert a press (key picker / joystick button) | studio edit |
| `Enter` / Apply | the pending edits become a new branch | **G2** |
| `Esc` / Revert | drop the pending edits | studio edit |

## 7. Editing the input

The recorded input of the active lineage is shown as clips: one clip per key or joystick button held, from press to
release, on a sub-row per key (only keys that were used get a row). Edits are kept by the studio as a pending
document (undo / redo) and drawn over the recorded clips (moved = outline at the old place, new = accent, removed =
struck through).

Apply:

1. The first frame `F` touched by any edit is the fork point.
2. The new branch forks at the start of `F` on the active branch (D13: a frame is its end, so the fork is the end of
   `F - 1`).
3. It replays the parent's recorded input from `F` to the parent's end with the edits applied, frame by frame,
   recording as it goes (the machine is a clone of the parent at `F`; external events after `F` that are not input -
   a tape that was playing, a disk - follow the `media` rule of `resume`).
4. The studio switches to the new branch at the same frame offset the playhead had, so the edited moment is in view.

The run is long for long histories, so it is a job (`async=true`, [jobs.md](../../emulator/design/control-interfaces/jobs.md)):
progress in frames, cancel keeps the frames run so far as the branch.

Limits: input is what the session records as input events (keyboard, joystick, Kempston mouse, General Sound host
stimuli); a replay barrier (a load) inside the range ends the replay there (D42), the answer says where.

## 8. Core work (new verbs, every plane)

| Id | Verb | What | Why the existing verbs do not do it |
|----|------|------|-------------------------------------|
| G1 | **Landed (2026-12-04).** `ttd inputs [--from F] [--to G] [--branch B] [--kinds K] [--limit N]` | The recorded input events of a frame range on a branch's lineage: frame, tinframe, device, key / button, down / up, plus held spans paired | `explain-frame` gives one frame; `port-events key` sees port reads, not the input the user gave |
| G2 | `ttd branch create … --replay-input [--edits JSON]` | Fork at F and replay the parent's input from F with edits (move / delete / insert / hold) to the parent's end or `--frames N`; a job | `branch create --input` runs only the presses given, and at most 10000 frames, without the parent's recorded input |
| G3 | `ttd screen-at --frames F,F,… --scale S` | Several frames' pictures in one call, small (thumbnail scale), one forward replay walk | one call per frame replays each frame in a sandbox: a strip of 30 is 30 replays |
| G4 | `ttd activity --from F --to G --buckets N --rows R` | Address x time grid of reads / writes / executes over the lineage (from the coverage index; built on first use) | `coverage scan` answers per address, not a grid for drawing |

Each lands with its tests (`core/tests/debugger/ttd/`), the OpenAPI entry, MCP `time_travel` action and a live MCP
script. G3 and G4 are measured before they are built: if `screen-at` per frame stays under a budget the UI can hide
(a cache plus coarse-first fill), G3 is dropped. **G3 dropped (2026-12-03):** one `screen-at` per frame is a few ms,
a strip of 50 fills in well under a second coarse-first, and `/ttd/position` polls stay a few ms meanwhile.

## 9. Phases

| Phase | Content | Done when |
|-------|---------|-----------|
| S0 | **Landed a1fe2b1f4 (2026-12-03), built with `-DUNREAL_TTD_STUDIO=ON`.** App skeleton: CMake target `unreal-ttd-studio` (Qt app like `unreal-screen-viewer`), connection (WebSocket calls + topics, reconnect), instance picker, `Session` model, fake connection for tests | attaches to an instance, shows `position` and `branches` text, survives an emulator restart |
| S1 | **Landed a1fe2b1f4 (2026-12-03).** Also real-time 1x play with sound, the preview cropped to the overscan viewport. TimelineView: ruler + LOD, zoom / pan, playhead, branch lanes as a tree, switch by click, transport + speed dial, time readout, status line, Program monitor | A1, A3 |
| S2 | **Landed (2026-12-03).** Filmstrip + hover card on the timeline, no skim monitor (owner) (`screen-at`, one call in flight, coarse-first fill, nearest the pointer first; cache keyed by the holding branch and the frame, 1200 thumbnails; waits while recording / seeking, fills while the history plays: `screen-at` off a recording holds the CPU for its replay only, the machine goes on; a run-control refusal retries after 1 s). A click or a branch switch keeps the play mode. G3 dropped by measurement | A2 |
| S3 | **Partly landed a1fe2b1f4:** marks (M, rename, tags, color, delete; `ttd.bookmarks` topic). Branch management landed: delete (tree context menu, `Delete` / `Backspace` with confirm; deleting `main` clears the history for a new recording); branch colors (main navy by default, the forks dark gray, a palette color per branch, shown as a bar left of the name in the tree and the inspector; the machine's branch full strength and thicker), rename, tags (chips: add, remove), note, pin from the branch menu (tree and inspector); every edit is appended next to the recording at once (the `.ttd` is never rewritten; losing that metadata is not fatal). Open: phases, barriers, ports track; compare | every branch verb reachable from the UI |
| S4 | **Landed (2026-12-04).** G1 + input track read-only: under the lanes one row per control the active lineage used (the ZX keys first, then the other devices; past 8 rows the rest share a "+N more" row), a clip per hold from press to release, a hold still down runs to the lineage's end; a hover names the control, its press and release. Read again on a branch switch, a branch-table change, a recording that pauses or ends, and every 50 frames while recording | input clips match `explain-frame input` on sampled frames (core test `TTDInputsSession_Test`: the verb's holds equal `explain-frame`'s held keys on every frame) |
| S5 | G2 + input editing, undo, apply as a job, switch to the result | A4 |
| S6 | G4 + memory activity track | the strip of the unem recording reproduced on a demo session |
| S7 | **Landed (2026-12-04).** Themes (dark / light / system, since S1); the keyboard and mouse card (`?` / `F1` / the header's ? button) filled from the same table that binds the keys, so it lists exactly what works; accessibility: every panel has a name and a live description, the painted controls (transport buttons, readout, speed bar, theme switch, ?) are child elements with name, role, state, place, shortcut and a press action; built and tested on macOS (clang), Linux (gcc) and Windows (MSVC) | A5, Qt tests green on Linux |

Each phase: build, its tests, the live MCP scripts for any new verb; land per phase on owner request.

## 10. Tests

- Model and cache units against a fake connection (no emulator): branch tree from a `branches` answer, LOD steps,
  frame-grid thumbnail keys, input clip pairing, edit document undo / redo, edit -> `--edits` JSON.
- Core: each new verb's tests on synthetic sessions (`core/tests/_helpers/ttd*`), G2 with `replay-check` of the
  result.
- Live: an MCP script per new verb; one studio smoke run offscreen on the Linux host (attach, read, apply one edit).
- No pixel compares across platforms ([test rules](../../../core/tests/README.md)): count calls, thumbnails, rows.

## 11. Open questions (for the owner, when the phase comes)

- Name of the executable and window (`unreal-ttd-studio` used here).
- Whether `unreal-qt` gets a menu item "Open in TTD Studio" (launches the studio attached to that instance) — a
  one-line change outside the panel.
- G2 edits of non-input events (pokes, register edits already exist as `--poke` / `--regs`) on the same track or a
  separate one.
