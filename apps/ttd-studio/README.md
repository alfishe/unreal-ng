# TTD Studio (`unreal-ttd-studio`)

The visual editor of a time-travel recording: a timeline with the branch tree, a transport and the machine's picture at
the cursor. A separate program, a client of a running emulator over its WebSocket (`/api/v1/ws`); it does not link the
core. Design, phases and acceptance: [docs/inprogress/2026-12-02-ttd-studio](../docs/inprogress/2026-12-02-ttd-studio/README.md).

## Run

```bash
unreal-ttd-studio                                   # ws://127.0.0.1:8090/api/v1/ws, the first instance
unreal-ttd-studio --url ws://127.0.0.1:8090/api/v1/ws --instance <id or symbolic id>
unreal-ttd-studio -platform offscreen --screenshot shot.png --size 1600x1000   # render once and quit
```

It attaches when the emulator answers, follows `ttd.position`, `ttd.branches` and `run.state`, and attaches again after
the emulator restarts. From this host no token is needed; from another host the topics need the companion token.

## Keys

| Key | Action |
|-----|--------|
| Space | play forward / pause (also while playing backward: it plays forward; at the live end: run the machine) |
| ← / → (Shift: 50 frames) | step a frame |
| Home / End | first / last frame |
| J / K / L | shuttle backward / stop / forward (each press doubles, up to 16x) |
| R | record from here (continues a paused recording at the cursor, or starts one) |
| F, double click on the ruler | fit the history |
| E | expand / collapse the blocks under the filmstrip (input, phases, counters) |
| + / − | zoom around the playhead |
| Ctrl+F, / | the find bar: when did it happen (memory, code, port, border, key, screen) |
| Enter, F3 / Shift+Enter, Shift+F3 | the next / previous hit from the playhead |
| Ctrl+Shift+F | the find bar in Why mode: where the value of a byte or a register at the playhead came from |
| Esc | stop the search after the window in flight; again: close the bar |
| Ctrl+W | add a watch track (a memory variable over time) |
| [ / ] | the previous / next barrier (a moment a replay stops at) |
| B | a new branch at the playhead (asks a name; empty: the emulator names it) |
| Shift+B | switch back to the branch left last (again: further back along the trail) |
| M | add / remove a mark at the playhead |
| Delete, Backspace | delete the selected branch with its forks (asks first) |

Timeline: wheel or pinch zooms around the pointer, Shift + wheel or a horizontal swipe pans, a right or middle drag
pans, a press or drag on the ruler or the active lane scrubs, a press on another branch's lane switches to it at that
frame, a press on a row of the tree switches to that branch, a press on a diamond of the ruler goes to that barrier. Under the lanes a scroll bar shows how much of the history is in view while it
is wider than the view: drag its thumb, press its track, or turn a plain mouse wheel over it to pan.

The window has two parts with a handle between them: above the Program monitor and the inspector, below the transport
and the timeline. Drag the handle to size them; the lower part's height is kept (one for the collapsed timeline, one
for the expanded, across runs) and a window resize goes to the upper part. Until it is dragged the lower part fits
its content.

Barriers (`ttd/markers`) are the moments of the active lineage a replay cannot cross: the tape started or stopped, a
disk was written, a debugger edited the machine, a reset. Each is a diamond on the ruler in its kind's color (tape
amber, disk blue, debugger edit red, reset violet, other gray) with a faint dashed guide down the lanes; the hover names
the kind, the emulator's reason and the moment. They are read on attach, on a branch switch, a branch-table change, a
recording that pauses or ends and every 50 frames while recording.

The branch menu (a right click on a name in the tree or on the inspector) reaches every branch verb: switch to, switch
back (`to=previous`), a new branch at the playhead (the active branch's menu, the lanes' menu, `B`), rename, tags, note,
color, pin, *Save this lineage as…* (`ttd/dump` with `lineage`: one linear history) and *Save all branches as…* (the
emulator writes the file, so the path is on its machine), *Prune branches…* (made by, tagged, name prefix, shorter
than: a dry run lists what would go, a second confirm deletes; the active lineage and pinned branches stay) and
delete.

Collapsed (the default) the timeline shows the ruler with the barriers, the branch lanes and a large filmstrip. Expanded (`E`, the *Blocks* button under the
filmstrip's name, the chevron button on the active branch's row, or the Tracks menu in the column's corner) a smaller filmstrip and the blocks under it: Input,
Phases, Find, Watches, Counters, Memory, each shown or hidden in the Tracks menu, folded by a click on its title, its own menu on the title's
`⋯` or a right click (the Counters menu picks the counters). A hidden or folded block asks the emulator nothing;
Phases and Counters read `ttd/timeline` (the counters for the visible window only), never while recording.

Find (`Ctrl+F`) searches the active branch with `ttd/find-event`: Next and Previous from the playhead, All for every hit,
in windows of 3000 frames, one call at a time (Stop or `Esc` ends after the window in flight). The hits are ticks on the
Find block's Found row and rows of the Found tab beside the inspector; a click on either moves the playhead to the hit's
frame and T-state, and *Why this value?* in a hit's menu steps its instruction and asks the cause chain of the byte it
wrote. Why (`Ctrl+Shift+F`, an address or a register) asks `ttd/cause-chain` at the playhead: the Why tab shows the chain
as a tree, the Why row its links as dots joined to the link they explain; *Follow* on a link that stopped for depth or the
link limit asks on from its inputs and grafts the answers under it. While a recording runs nothing is asked: the bar
says *pause to search*. Another branch drops the hits and the chain.
A right click on a ZX key's hold on the Input track offers *When was it read?*: the playhead goes just before the
press and Find *Key pressed* runs from there, the hit naming when the program read the key (find-event reads the ZX
keyboard's journal, so other devices' holds have no search).

The Memory block is the address x time map of the visible window (`ttd/activity`, the coverage index): a row per
address band, a cell lit where its frames wrote (magenta), read (green) or executed (white; dark in the light theme)
a byte of the band, stronger for more bytes; the hover names the band, the frames and the bytes per kind. Its menu
picks the address space (*Automatic*: the CPU's 64 KB when the frames carry the CPU's mapping, a live recording; else
the physical pages, a session loaded from a file keeps no mapping), the bands (over 64 KB, or per page) and the kinds
drawn; `Ctrl+wheel` over the map doubles or halves the bands (16 to 256 over 64 KB, 2 to 32 per page; remembered). It reads the view and the page after it, not while recording; during a play it goes on (a few ms per call),
asking for the page the play turns to before the view gets there.
A right click on a cell offers *Watch this band…*, *Find when it changes…* (every write of the band's first byte, so
the hit is the write with its instruction; a RAM page's band in that page wherever it is mapped) and *Find code run in it…* (the band's addresses; not for a RAM page's band, code is
found by the CPU address): the find bar opens filled in.

The find bar's address fields (Memory, Code, Why) take a number or a label (the same `GET /labels` list, read as the
bar opens, completed as you type; the query sends the label's address), and Memory and Code an optional page
(`phys_page`: 0..255 or rom, the address's offset in that page wherever it is mapped).

The Watches block draws the session's watch list (`ttd/watches`, kept with the recording, so a list set over MCP or
in another studio shows here and the other way round), a row per variable while the list is not empty: the header the
name and the value at the playhead's frame start, the row *Values* (a segment per value, the value inside when it
fits, a slanted edge at each change, runs too narrow to tell apart hatched) or *Graph* (a step line over the values
read). One `ttd/memory-series` call reads every watch (`changes_only`, its pages followed), again on a branch switch,
a branch-table change, a recording that pauses or ends and every 50 frames while recording, only while the block is
open (a collapsed timeline, the block hidden or folded: no reads; a change missed meanwhile is read once on opening); the `ttd.watches`
topic's revision says when to read the list. Add one with `Ctrl+W`, *Add watch…* in the Tracks menu or the block's
menu, *Watch this…* on a Memory hit in the Found tab or on a memory link in the Why tab, or *Watch this band…* on a
cell of the Memory block (the band's first byte; in the physical pages its RAM page and offset). The form's address
field takes a number or a label of the emulator's symbols (`GET /labels`, read as the form opens, completed as you
type; the name defaults to the label, also for a number at a label's address). A double click on a name edits it, a
drag moves it to another row, a right click offers *Why is lives = 3 here?* (the cause chain of its byte at the playhead, each byte of a word; a CPU watch only, the chain names a byte by its CPU address), edit, values / graph, the format, move up / down, remove. A click on a change lands on the write: the playhead goes
to the start of the frame before it and Find *Memory changed* (exact) runs from there, the write's T-state, PC and
instruction in the Found tab (a watch on a memory page: the playhead goes to the frame the value is new in).

## Code

| Folder | What |
|--------|------|
| `src/net` | `WsClient` (QTcpSocket + `shared/websocket` framing, reconnect with backoff, pings), `StudioConnection` (calls with request ids, topics re-sent on every open) |
| `src/model` | `Session` (one attached instance: cursor, branches, run state, picture; latest-wins seek and picture), `ParseBranches` / `LayoutLanes`, `Thumbnails`, `Activity` (phases and counters from `ttd/timeline`), `Finder` (`ttd/find-event` walked in windows), `CauseChain` (`ttd/cause-chain`, Follow grafting), `MemoryMap` (`ttd/activity`), `Watches` (`ttd/watches` and their `ttd/memory-series` values), `ParseBarriers` (`ttd/markers`) |
| `src/widgets` | `TimelineView`, `TransportBar`, `Monitor`, `Inspector`, `HeaderStrip`, `StatusLine`, `theme` (colors, fonts, icons): all painted with QPainter; `FindBar`, `FindPanel` (the Found and Why tabs) , `WatchDialog` (the add / edit form) and `PruneDialog` use stock Qt controls in the studio palette |
| `resources` | Inter + JetBrains Mono (OFL), the icon set |
| `tests` | `unreal-ttd-studio-tests` (gtest, offscreen): model against a fake connection, the WebSocket client against a local server; `TtdStudioLive*` against a running emulator (skipped unless `UNREAL_STUDIO_LIVE_URL` is set) |

Tests: `tools/build/build.sh unreal-ttd-studio-tests`, then `build/bin/unreal-ttd-studio-tests`; `test-parallel` runs
them beside `core-tests`. Live acceptance (A1, A2, A3, A6, A7, A8, A9 of the plan, the R7a repaint measured) against a real emulator:
[`tools/verification/ttd-studio/live_acceptance.py`](../../tools/verification/ttd-studio/README.md) (needs `unreal-qt`
built; offscreen, ports of its own, about a minute: the second phase records a 50k-frame trunk with forks).
