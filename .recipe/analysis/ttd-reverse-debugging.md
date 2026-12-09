# Recipe: TTD Reverse Debugging — find-last, reverse-step, reverse-continue, coverage

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../../docs/emulator/design/debugger/time-travel-debug/README.md)

Precondition: a recorded session — see [ttd-recording.md](ttd-recording.md).
`find-last`, `reverse-step` and `reverse-continue` while recording pause the
recording and answer. The coverage queries answer at any time. Session rules
(states, what wipes history, markers):
[command-interface.md → TTD Session Rules](../../docs/emulator/design/control-interfaces/command-interface.md#ttd-session-rules).

These are the "answer the question backwards" primitives:

- *Who wrote this memory?* → `find-last`
- *Why does this byte / register hold this value?* → `cause-chain` (MCP `cause_chain`: the writer, its source, that
  source's writer... back to a constant, a port read or the initial memory, in one call; no `find_last` +
  `disassemble` + `reverse_step` loop)
- *How did the program get here?* (who called this routine, through which calls, inside an interrupt?) → `backtrace`
  (MCP `backtrace`: the return addresses above SP, innermost first, each with the CALL / RST / interrupt that pushed
  it, when, and the routine it entered; no `reverse_step` + `reverse_continue` loop per caller)
- *When did it happen?* (a counter went down, the scene changed, a routine first ran, fire was pressed, the border
  turned red) → `find-event` (MCP `find_event`: the first or last hits in a window, each with frame+t, PC, the
  instruction and before -> after, in one call; no `memory_at` / screen diff / `coverage_scan` + step loop)
- *What did this frame do?* (where its time went, what it wrote, which ports it used) → `explain-frame` (MCP
  `explain_frame`: the time split, the routines by time, the interrupt, paging, ports per device, memory changed with
  its writers, screen, border, input and markers from one replay; no `seek` + `memory_diff` + `find_last` per range +
  `port_events` + stepping loop)
- *What did the player press, and when?* (which keys over a level, how long fire was held, the input of a branch) →
  `inputs` (MCP `inputs`: every recorded event with the controls it pressed and released, and the holds paired from
  press to release over the lineage, held ones marked; no `explain_frame input` per frame)
- *Where in memory did this part of the run work?* (a loader filling memory, code moving to another area, a buffer
  cleared every frame, a bank switched in) → `activity` (MCP `activity`: the address x time grid from the coverage
  index, the busiest bands per kind and when; `space ram` per physical page, `cpu` the 64 KB as the CPU saw it)
- *Follow these variables over the run, and show them to the person* (lives, a score, a level byte) → `watches`
  (MCP `watches`: `watch_op add` with `name`, `addr`, `space`, `size`; the list is kept with the recording and TTD
  Studio draws a track per watch, so what the agent adds the person sees, and the other way round); the values over the
  history with one `memory_series` (`changes_only`) over the ranges the answer names; no `memory_at` per frame
- *What differs between these two moments?* (before and after the player died, the title and the first level, either
  side of an OUT) → `diff` (MCP `diff`: the registers, latches and 8K slots that differ, the memory ranges with their
  bytes and last writers, screen, border, the devices changed, the keys and markers in between; any T inside a frame;
  no `seek` + `inspect_state` at each moment + `memory_diff` + `memory_at` / `find_last` per range + seek back)
- *Keep what I found and write it up* (a WALKTHROUGH step, a game profile's header) → `bookmark_add` with `note`,
  `tags` and `watch` at each finding (the moment's PC, instruction, registers and watched bytes are taken once), then
  one `bookmark_export` (`format` markdown / profile / json, `tag`, `path`); the notes live in the session and its
  `.ttd` file, not in the agent's context. No `seek_bookmark` + `inspect_state` + `disassemble` + memory reads per
  bookmark
- *What ran just before the crash?* → `reverse-step` / `reverse-continue`
- *What did the sound card's CPU do before this?* (the General Sound / NeoGS or the MultiSound's GS) → `card_step`
  with a negative count, `card_reverse_step_over` back past a card routine, `card_step_over` / `card_step_out`
  forward through the history, `card_run_to_cursor` to the card's next instruction at an address, `card_reverse_continue` to its breakpoint's previous hit, `card_seek` to an instruction
  count ([TTD on a sound card's CPU](../../docs/emulator/design/control-interfaces/command-interface.md#ttd-on-a-sound-cards-cpu))
- *What happened in this recording, and where?* → `timeline` first (MCP `timeline`: the phases with their tags and
  busiest frames, one call, no replay), then the queries below on a phase
- *Which frames touched this address range?* → coverage probe/scan/summary; *which code ran in only a few frames?*
  → coverage rare
- *What did the program do over the whole recording* (routines, calls, loops, the first / last frame each
  instruction ran in), *or over several recordings?* → not a frame query: the L1 analysis, `analysis build`
  ([reverse-engineering.md](reverse-engineering.md)); `explain-frame` is one frame
- *In which frames did a game profile's probe fire?* → `probe-frames` (MCP `probe_frames`: the probes as the profile
  writes them, `if:` included; a replay of the window, the machine stays)

> **How to use the sections:** [MCP](#mcp-preferred) is preferred — the
> `time_travel` tool covers find-last, reverse-step/continue and the coverage
> queries. Use [WebAPI](#webapi) only inside host-side Python/bash pipelines
> or when MCP is unavailable (policy:
> [_common/transports.md](../_common/transports.md)).

## MCP (preferred)

```text
# coverage queries are first-class time_travel actions:
time_travel {"action":"coverage_probe","frame":11782,"kind":"executed",
             "addr_from":"0x4000","addr_to":"0x7FFF"}
time_travel {"action":"coverage_scan","from_frame":11000,"to_frame":12000,"kind":"written",
             "addr_from":"0x8000","addr_to":"0xBFFF","phys_page":5,"limit":200}
time_travel {"action":"coverage_summary","kind":"executed"}
time_travel {"action":"coverage_rare","from_frame":11000,"to_frame":12000,"kind":"executed",
             "addr_from":"0x8000","addr_to":"0xFFFF","phys_page":2,"max_frames":3}   # rare code, rarest first
# the recording cut into phases (start here on an unknown session):
time_travel {"action":"timeline"}   # min_phase_ms (default 200); buckets=true adds an overview
#   each phase: tags (screen = bytes the renderer shows were written, on every video family; tape only with a tape in;
#   disk, sound, burst, paging, halt), the devices it used ({device,in,out} ports, {slot,sectors} host-read media,
#   {region,frames} card / video memory), its busiest frame: seek there next; `missing` says what the session lacks
# a profile's probes over the history ("shot" and "died" of a haptic profile):
time_travel {"action":"probe_frames","from_frame":11000,"to_frame":12000,
             "probes":[{"probe":"exec","address":"0x8A14"},
                       {"probe":"write","address":"0x5F20","if":"VAL < MDT"}]}

# reverse travel (pauses a running recording):
time_travel {"action":"find_last","addr":16384,"access":"write"}
time_travel {"action":"find_last","addr_from":"0x4000","addr_to":"0x57FF","access":"write",
             "pc_from":"0x8000","pc_to":"0x8FFF","phys_page":5,"before_frame":11800}
time_travel {"action":"reverse_step","count":50}               # or {"tstates":2000} — exactly one
time_travel {"action":"reverse_continue","pcs":[33156,"0x82F0"]}

# on the sound card's CPU (gs / neogs, ms / multisound): every move is a replay, the main CPU follows and stands at
# its last completed instruction ("+7 T into its next instruction" when the card's moment is inside one)
time_travel {"action":"card_position"}                          # Card gs: instruction N, PC ...
time_travel {"action":"card_step","cpu":"gs","count":-5}        # 5 card instructions back (positive: forward)
time_travel {"action":"card_seek","cpu":"gs","instruction":123456}
time_travel {"action":"card_reverse_step_over","cpu":"gs"}      # back past the card routine that just returned
time_travel {"action":"card_step_over","cpu":"gs"}              # over a card CALL, through the history
time_travel {"action":"card_step_out","cpu":"gs"}               # out of the card routine, through the history
time_travel {"action":"card_run_to_cursor","cpu":"gs","addr":"0x0A3C"}   # the card's next time at #0A3C (no_hit: never)
control_execution {"action":"bp_add","address":"0x0A3C","cpu":"gs"}
time_travel {"action":"card_reverse_continue","cpu":"gs","max_frames":200}   # the card breakpoint's previous hit

# why a value: the chain back from it (store <- A <- load <- (IX+3) <- block copy <- ... <- initial / port / constant)
time_travel {"action":"cause_chain","addr":"0x5C78"}            # the byte at the current position
time_travel {"action":"cause_chain","reg":"HL","frame":11800,"tinframe":20000,"depth":6}
#   one line per link: name = value, kind, f<frame>+<t>, PC, instruction, <- inputs; [stop: depth] = ask deeper there

# how the program got here: the call stack (each stack word named by its last writer)
time_travel {"action":"backtrace"}                                # at the current position
time_travel {"action":"backtrace","frame":11782,"tinframe":2941}
#   #0 pc and the routine it is in; #1.. caller PC, CALL / RST / interrupt, return address, f<frame>+<t> of the push;
#   stop: before_session = the stack's base (or frames older than the session), max_depth = ask with a larger depth

# when did it happen (frames filtered from the stored history, only hit frames replayed):
time_travel {"action":"find_event","find":"mem","addr":"0xA130","cond":"decreased"}      # lives went down
time_travel {"action":"find_event","find":"mem","addr":"0xA130","cond":"becomes","value":"0"}
time_travel {"action":"find_event","find":"screen","min_changed":60,"limit":10}            # scene changes
time_travel {"action":"find_event","find":"exec","addr":"0x8A14","order":"last"}            # its last run
time_travel {"action":"find_event","find":"key","key":"SPACE"}                              # fire pressed
time_travel {"action":"find_event","find":"border","value":2}                               # border turned red
#   one line per hit: f<frame>+<t> PC instruction  why (before -> after); "more from frame N": from_frame=N goes on
#   a value changed and back within one frame: "exact":true; a mem hit marked device: no CPU write explains it

# what one frame did (one replay; the machine stays):
time_travel {"action":"explain_frame"}                                   # the current position's frame
time_travel {"action":"explain_frame","frame":1204,"sections":"routines,memory","limit":4}
#   frame N (T, instructions): ISR x %, HALT y %, code z %; routines by time (isr / start marked), the interrupt,
#   paging, ports per device (keys down on ULA reads), memory ranges with writers, screen %, border, input, markers
#   a typical chain: find_event names the frame -> explain_frame says what ran in it -> cause_chain on one byte

# what differs between two moments (two silent seeks; the machine stays):
time_travel {"action":"diff","from_frame":1201}                          # moment 1201 -> the current position
time_travel {"action":"diff","from_frame":1201,"from_tinframe":20000,"to_frame":1204,"sections":"cpu,memory"}
#   diff f1201+20000 -> f1204+0: frames and T between; cpu: the registers that changed; latches and 8K slots;
#   memory ranges (screen pixels / attributes / RAM page + address) with bytes and "last write f+t pc instruction";
#   screen, border, devices changed, keys and markers between. writers=false skips the write search

# follow-ups once find-last names a writer PC:
debug_code  {"action":"disassemble","address":"0x8174","count":12}   # pc-16 window (= /disasm)
time_travel {"action":"bookmark_add","label":"writer"}               # pin the finding

# keep the finding with the bookmark, then write all of them up in one call (the machine stays):
time_travel {"action":"bookmark_add","label":"lives-dec","frame":212,"tinframe":31540,
             "note":"the life counter drops on contact","tags":["lives"],"watch":["#A13C","#A140:4"]}
#   Bookmark 'lives-dec' f212+31540 [lives]: PC #A1F3 dec (hl); #A13C=03, #A140..#A143=.. - the life counter ...
time_travel {"action":"bookmark_note","label":"lives-dec","note":"also on a bullet","append":true}
time_travel {"action":"bookmark_export","format":"markdown","title":"Green Beret"}   # a WALKTHROUGH section
time_travel {"action":"bookmark_export","format":"profile","tag":"lives"}            # a game profile's header comment
#   path = a file on the emulator's machine: written there too
```

## WebAPI

The curl walkthrough below — right choice when scripting the
reverse-continue "previous N hits" loop in bash.

### find-last — the last access matching a query

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/find-last" \
     -H 'Content-Type: application/json' \
     -d '{"addr": 16384, "access": "write"}' | jq .
```

Query fields (combine freely; at least one criterion required):

| Field | Meaning |
|:--|:--|
| `addr` | exact Z80 address |
| `addr_from` / `addr_to` | address range (use instead of `addr`) |
| `access` | `"write"` (default) / `"read"` / `"execute"` / `"io"` |
| `value` | the byte written/read, 0..255 |
| `pc_from` / `pc_to` | restrict by the PC that performed the access |
| `phys_page` | 0..255 or `"rom"`: only accesses to this physical RAM page (or the ROM) |
| `space` | `ram` (default) / `vram` / `cache`: the Sprinter's video RAM or fast RAM, the address fields then offsets in it (inside one 16 KB page) |
| `before_frame` / `before_tin` | search at or before this point instead of the current position (`before_tin` without `before_frame` is a 400) |
| `before` | the same bound as a machine time (`t` of a hit, `next_before` of a cut list) |
| `from_frame` | do not look older than this frame |
| `all` | `true`: every match newest first (up to `limit`, default 100, at most 10000), the machine does not move |
| `changes_only` | `true` (writes only): skip writes that stored the byte already there; each hit has `old_value` |

At least one of `addr`, `addr_from`, `addr_to`, `pc_from`, `pc_to`, `value`
is required. Address, value and PC fields may be JSON numbers or strings
(`"0x4000"`, `"#4000"`, `"$4000"`, `"16384"`).

Result — the most recent match in recorded history:

```json
{
  "found": true,
  "frame": 11782, "tinframe": 2941,
  "pc": 33156, "value": 66, "phys_page": 5, "access": "write"
}
```

`phys_page` is `null` when the access had no RAM page (ROM, I/O).
The answer also carries `space` and `addr` - or, for `space: "vram"` /
`"cache"`, `offset`.

**Who drew this pixel on the Sprinter?** Its byte lives in the video RAM, not
at a Z80 address (a graphics window shows it at `PORT_Y * 1024 + (addr & 0x3FF)`).
Ask by the video RAM offset; the writer may be the CPU through the window or
the accelerator, both answer with the instruction's PC:

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/find-last" -H 'Content-Type: application/json' \
     -d '{"addr":"0x4805","space":"vram"}'
# {"found":true,..,"pc":32781,"space":"vram","offset":18437,"phys_page":null,"access":"write"}
```

The fast RAM (`space: "cache"`, offsets 0..0xFFFF) works the same way.
`found: false` ⇒ nobody touched it in the recorded window, or a replay
barrier blocked the search — then the response also carries
`"blocked": true` and `marker_frame`, `marker_tinframe`, `marker_kind`,
`marker_reason`.

**Every change of a variable** (a speed byte, a lives counter), with the
value before and after, in one call - no dedupe loop:

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/find-last" -H 'Content-Type: application/json' \
     -d '{"addr":"0x5B00","access":"write","changes_only":true,"all":true,"limit":1000}' \
  | jq -c '.hits[] | {frame, tinframe, pc, old_value, value}'
```

A cut list (`truncated: true`) goes on with `"before": <next_before>`.

Classic triage chain: value went bad at address X →
`find-last {addr:X, access:"write"}` gives the writing `pc` →
`GET /disasm?address=<pc-16>` shows the code →
`find-last {addr:X, access:"write", pc_from:<pc>, pc_to:<pc>}` counts
predecessors.

### reverse-step — walk backward deterministically

```bash
# Back 1 instruction, 50 instructions, or 2000 t-states (exactly one of the two):
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/reverse-step" \
     -H 'Content-Type: application/json' -d '{"count": 50}' | jq .
#   → {"reached": true, "mode": "count", "frame": 11770, "tinframe": 12345}

curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/reverse-step" \
     -H 'Content-Type: application/json' -d '{"tstates": 2000}' | jq .
```

`tstates` lands on the nearest instruction boundary ≤ target. Specifying
both `count` and `tstates` (or neither) is a 400.

### reverse-step-over — back over a routine

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/reverse-step-over" -H 'Content-Type: application/json' -d '{}' | jq .
#   → {"stepped": true, "over_call": true, "skipped": 214, "pc": 32772, "frame": 11770, "tinframe": 12000,
#      "text": "Stepped back over a routine (214 instructions) to #8004"}
```

When the instruction before is a routine's return, the machine goes back to the CALL / RST that entered it (or to
the instruction an interrupt came after) in one call; otherwise it is one instruction back. MCP:
`time_travel {"action":"reverse_step_over"}`. `call_out_of_reach: true`: the routine started before the history
(or behind a barrier), the machine stays on the return.

### reverse-continue — run backward to a breakpoint

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/reverse-continue" \
     -H 'Content-Type: application/json' \
     -d '{"pcs": [33156, 33500]}' | jq .
#   → {"matched": true, "pc": 33156, "frame": 11753, "tinframe": 4001}
```

Non-empty `pcs` array required; execution rewinds until any PC matches.
Blocked by replay barriers like any backward travel
(`blocked_by_marker: {kind, reason, frame, tinframe}` in the response).

Every hit at once, newest first, without moving the machine (`all`), and only
the runs from one page (`phys_page`, 0..255 or `"rom"`) - one Z80 address on
two banks is two different routines:

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/reverse-continue" \
     -H 'Content-Type: application/json' \
     -d '{"pcs": [49152], "phys_page": 3, "all": true, "limit": 1000}' \
  | jq -c '{count, truncated, next_before, hits: [.hits[] | {frame, tinframe, phys_page}]}'
```

A cut list (`truncated: true`) goes on with `"before": <next_before>`.
Bounds in both modes: `before_frame` [+ `before_tin`] or `before` (machine T,
at or before), `from_frame` (not older). Without `all` it seeks to the newest
hit, as before.

For "when did the program read a key / write the AY / touch a port" without
replaying, see `POST /ttd/port-events` (MCP `time_travel` `port_events`) in
[ttd-recording.md](ttd-recording.md#inspect-a-file-search-port-journals-export-a-clip).

### Coverage index — which frames touched a range

Four GET endpoints (`probe`, `scan`, `summary` below; `rare`, the code or data touched in at most `max_frames`
frames of a window, in [ttd-gameplay-automation.md](ttd-gameplay-automation.md#3-find-the-event-five-moves)):

```bash
# Did frame 11782 execute anything in $4000-$7FFF?
curl -s "$BASE/emulator/$EMU_ID/ttd/coverage/probe?frame=11782&kind=executed&addr_from=16384&addr_to=32767" | jq .
#   → {"touched": true, "index_available": true, ...}

# Which frames in [11000, 12000] wrote to page 5 of that range?
curl -s "$BASE/emulator/$EMU_ID/ttd/coverage/scan?from_frame=11000&to_frame=12000&kind=written&addr_from=32768&addr_to=49151&phys_page=5&limit=200" \
  | jq '{matching_frames, first_match, last_match, truncated}'

# The newest 50 frames that ran a routine on page 3, as runs; follow next_to_frame for more
curl -s "$BASE/emulator/$EMU_ID/ttd/coverage/scan?kind=executed&addr_from=49152&addr_to=49200&phys_page=3&order=newest&ranges=true&limit=50" \
  | jq -c '{ranges, truncated, next_to_frame, exact}'

# Activity heatmap over the whole session (auto bucketing)
curl -s "$BASE/emulator/$EMU_ID/ttd/coverage/summary?kind=executed" \
  | jq '.buckets[:5]'
```

- `kind`: `executed` / `written` / `read`
- `phys_page` optional (0–255, or `rom` for the bucket all ROM shares). Without
  it on RAM the offset matches on every page and 16 KB window: `exact: false`,
  a listed frame may hold another page's access
- `limit` up to 10000; `first_match` / `last_match` are the true ends of the
  window even when the list is cut; the cursor `next_from_frame` (oldest
  order) / `next_to_frame` (newest) continues it
- frames outside the indexed window answer `index_available: false` — not
  "no", just "unknown"
- Use scan to shortlist frames, then `seek` to them and inspect

### memory-at / memory-diff — any memory at a past checkpoint, without seeking

The engine stores every recorded memory at every checkpoint. These two read that store; the machine stays where it is, and a running machine or a recording goes on after the call (a frame-start read pauses nothing; `tinframe`, or `space: "cpu"` where the checkpoint stores no mapping, parks the machine and pauses a recording like a seek). Use them when the question is "what was in it then" rather than "who wrote it":

- `space` is `ram`, `ramN` (machine RAM page N), or any memory the session records, by name or alias: `vram` / `sprinter.vram`, `cache` / `sprinter.fastram`, `neogs.ram`, `neogs.flash`, `gs.ram`, `moonsound.wave`, `evo.flash`, and so on. `GET /memory/regions` lists them.
- Both read checkpoint boundaries (frame starts) by default. `at_frame` names the checkpoint read, the newest at or before the frame asked.
- `ram` / `ramN` offsets are physical: on a Pentagon in 48K mode Z80 `0xC000` is page 0, not `ram` offset `0xC000` (page 3). For what the CPU saw, use `space: "cpu"`: `offset` is a Z80 address (offset + length at most 65536), the bytes are those at `frame` / `tinframe` through the paging then, and `banks` names the page in each 16 KB window. It replays to the point silently and restores the machine.
- memory-at takes `tinframe` for a point inside the frame, on `ram`, `ramN`, `vram` and `cache`. It applies the frame's writes up to that point from the write journal; without the journal it builds the journal for that one frame by replay. The bytes are what a seek to frame:tinframe shows, and the machine does not move. Other memories refuse `tinframe` (their writes are not journaled): seek there.

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/memory-at" -H 'Content-Type: application/json' \
     -d '{"space":"ram5","offset":"0x1C78","length":2,"frame":150}'
# {"space":"ram","offset":89208,"length":2,"frame":150,"at_frame":150,"exact":true,"hex":"6500"}
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/memory-diff" -H 'Content-Type: application/json' \
     -d '{"space":"neogs.ram","from_frame":150,"to_frame":600,"limit":20}'
# {"changed_bytes":812,"ranges":[{"offset":4096,"length":64},...],"truncated":false,...}
```

A typical chain: memory-diff narrows "what changed between two frames" to a few ranges. find-last (`space` for video / fast RAM) or reverse-continue then names the instruction behind one of them. MCP: `time_travel` `memory_at` / `memory_diff`. CLI: `ttd memory-at` / `ttd memory-diff`. Lua: `ttd_memory_at{...}`. Python: `emu.ttd_memory_at(...)`.

Every memory-at answer names the moment it read: `moment` `frame_start` ("the start of frame F, before its first instruction"; `at_tinframe` is where the checkpoint's CPU stood, a few T past the boundary, past the instruction that crossed it; the bytes are as the boundary left them, so a write that instruction made after the boundary counts in frame F and shows only in a seek to F or in frame F + 1), `inside_frame` (at `tinframe`) or `now`, and `moment_text` in words.

### memory-series — memory over a frame range in one call

A variable's history (lives, a score, a pointer table) is one call, not a memory-at loop: up to 16 ranges at the start of every frame asked, read in one forward walk of the checkpoints. Each row equals memory-at at that frame. `changes_only` keeps the frames where a range changed; `limit` and `max_bytes` bound the answer, and `next_from_frame` says where to go on.

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/memory-series" -H 'Content-Type: application/json' \
     -d '{"ranges":"0x5C78:2, ram5:0x1B00:32","from_frame":100,"to_frame":400,"changes_only":true,"format":"hex"}'
# {"rows":[{"frame":100,"exact":true,"at_tinframe":7,"data":["6500","..."]},{"frame":101,"changed":[0],...}],
#  "frames_read":301,"pieces_decoded":...,"truncated":false,...}
```

Space `cpu` (the default) reads Z80 addresses through the paging stored with each checkpoint. A session loaded from a file stores none, so each such frame is read by restoring its checkpoint, the machine put back (`restored_frames`). MCP: `time_travel` `memory_series` (`memory_ranges`, hex by default). CLI: `ttd memory-series --ranges R`. Lua: `ttd_memory_series{ranges = ...}`. Python: `emu.ttd_memory_series(ranges, ...)`.

### screen-at — a past frame's screen

`screen-at` gives the frame's final picture as positioning there shows it (`which: shown`, PNG): the frame is replayed in a sandbox and the machine is put back. `which: normal` / `shadow` gives RAM page 5 / 7 at the frame's end, as a PNG or as bytes (`bitmap`, `attributes`, `raw`). The answer names the screen shown at the frame's start and end and where inside the frame it flipped (`#7FFD` bit 3, sampled at 312 points): a double-buffered game's back buffer is the other screen. The last recorded frame has not ended and is refused. MCP: `time_travel` `screen_at` (an image block). CLI: `ttd screen-at --frame F [--save FILE]`. Lua: `ttd_screen_at{frame = F}`. Python: `emu.ttd_screen_at(F)`.

### Long windows

`probe-frames`, `memory-series`, `find-event` and `replay-check` over a long window can outlast a client's timeout:
`"async": true` answers a job id at once and `GET /jobs/{job}?wait_ms=` waits for the result (MCP: `async` on
`probe_frames` / `memory_series`, then the `jobs` tool) - [ttd-recording.md](ttd-recording.md#long-verbs-as-jobs).

`find-last` and `reverse-continue` usually answer in 5 to 70 ms: the coverage index rules most frames out. They
replay every frame it cannot rule out, about 1 ms each: a `value` or `condition` that rarely holds, a rarely
touched address, many PCs. Over a long history (4 to 6 s per 5,000 frames) run them as a job:

```bash
JOB=$(curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/reverse-continue" -H 'Content-Type: application/json' \
      -d '{"pcs": "0x8F00", "all": true, "condition": "A == 0", "async": true}' | jq -r .job)
curl -s "$BASE/jobs/$JOB" | jq .progress          # {done, total, unit: "frames", percent, hits}
curl -s "$BASE/jobs/$JOB?wait_ms=60000" | jq '{state, result}'   # the answer of the call without async
curl -s -X DELETE "$BASE/jobs/$JOB"               # stops before the next frame
```

A cancelled search ends `cancelled` with the hits of the frames it walked (`cancelled: true`, `covered_from`,
`next_before`: pass it as `before` to go on); the machine stays where it stood. A bad request is refused at once
(400), no job. While the job runs `status` and `position` answer; other TTD verbs wait for it. `from_frame` bounds
the window when you know where to look. MCP: `time_travel {"action":"find_last", ..., "async":true}`, then
`jobs {"action":"wait","job":N}`; a synchronous MCP call over a long window holds every other MCP call until it
ends, the job does not.

## Workflow: crash post-mortem (summary)

1. Record through the crash ([ttd-recording.md](ttd-recording.md)); stop.
2. Bookmark the crash position: `POST /ttd/bookmarks {"label":"crash"}`.
3. `find-last` the corrupted address → writer PC.
4. `reverse-continue {"pcs":[writer]}` → the call site that set it up.
5. `coverage/scan` the routine's range → which frames to replay.
6. `seek` to the earliest hit, `resume` (this records on a new branch
   from there; the recorded future is kept on the old one, see
   `branches`), watch it happen again with a breakpoint armed.

Full worked example: [articles/bug-hunt-ttd.md](../articles/bug-hunt-ttd.md).

## Pitfalls

- **Without the write journal** a write `find-last` still answers, the same
  way: the coverage index finds the newest frame that wrote the address and
  that frame is replayed (a few ms; a never-written address walks the whole
  index). For instant answers over a span, record or build the journal there:
  [ttd-write-journal.md](ttd-write-journal.md).
- **`find-last` `access:"io"`** matches port writes (value = byte out); it
  answers from the port journal, no replay.
- **Z80 vs physical addresses**: `find-last` works in Z80 space, reports
  `phys_page` in the result, and takes an optional `phys_page` filter;
  coverage endpoints likewise take Z80 ranges plus an optional `phys_page`.
- **Reverse travel across a marker** (tape transport command, WD1793
  sector/track write, debugger memory edit): the engine replays them and
  crosses.
  Keyboard/mouse input is journaled and is not a barrier.
