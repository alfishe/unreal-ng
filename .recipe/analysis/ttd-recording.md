# Recipe: TTD — Turn Recording On/Off, Save/Load, Travel Through Time

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../../docs/emulator/design/debugger/time-travel-debug/README.md)

Time-Travel Debug records every frame (checkpoints + compressed dirty pages)
and every port read and write. You can then scrub, step and replay the
machine backward and forward. The write journal (every memory write, for
instant "who wrote this last") is off by default: switch it on when you need
it, or build it later for any span - [ttd-write-journal.md](ttd-write-journal.md).

Reverse *queries* (`find-last`, `reverse-step/continue`) live in
[ttd-reverse-debugging.md](ttd-reverse-debugging.md).

> **How to use the sections:** [MCP](#mcp-preferred) is preferred — the
> `time_travel` tool covers the whole TTD lifecycle (record, navigate,
> bookmarks, dump/load, coverage). Use [WebAPI](#webapi) only inside
> host-side Python/bash pipelines or when MCP is unavailable (policy:
> [_common/transports.md](../_common/transports.md)).

## MCP (preferred)

```text
# record
time_travel   {"action":"start"}                               # record (write journal off)
time_travel   {"action":"start","journal":true}                # or: also record the write journal
time_travel   {"action":"start","black_box":true,"minutes":2}  # or: the black box (last 2 min, turbo free)
time_travel   {"action":"status"}                              # state, journal size, coverage frames
inspect_state {"aspects":["ttd"]}                              # status + position alongside other aspects
time_travel   {"action":"stop"}                                # history retained → idle
time_travel   {"action":"invalidate","reason":"next scenario"} # drop history

# navigate (while recording this pauses the recording)
time_travel {"action":"position"}
time_travel {"action":"seek","frame":12000}                    # optional "tinframe"
time_travel {"action":"step_back_frame"}
time_travel {"action":"step_forward_frame"}
time_travel {"action":"step_back_instruction"}
time_travel {"action":"step_forward_instruction"}
time_travel {"action":"markers"}                               # replay barriers
time_travel {"action":"resume"}                                # needs detached (seek/step first); before the end a new branch forks there, the old future stays

# bookmarks
time_travel {"action":"bookmark_add","label":"before-crash"}   # at the current position
time_travel {"action":"bookmark_add","label":"menu","frame":5000,"note":"the menu loop","tags":["ui"],"watch":["#5C78:3"]}
time_travel {"action":"bookmark_list"}                         # → response_format json: bookmarks (note, tags, context)
time_travel {"action":"bookmark_note","label":"menu","add_tags":["loop"]}
time_travel {"action":"bookmark_export","format":"markdown"}   # all of them written up (profile, json)
time_travel {"action":"seek_bookmark","label":"before-crash"}
time_travel {"action":"bookmark_delete","label":"before-crash"}

# save / load
time_travel {"action":"dump","path":"scratch/session-001.ttd"}
time_travel {"action":"load","path":"scratch/session-001.ttd"} # same model only; idle afterwards → seek
time_travel {"action":"dump","path":"scratch/session-001.ttd","async":true}   # a long session: → Job 12 at once
jobs        {"action":"wait","job":12,"wait_ms":60000}         # its end (long-poll); action "status" / "cancel"

# coverage
time_travel {"action":"coverage_summary","kind":"executed"}    # activity heatmap buckets
time_travel {"action":"coverage_rare","kind":"executed","max_frames":3}   # code that ran in at most 3 frames

# does the replay reproduce the recording (each frame replayed, compared with the next checkpoint; the machine stays)
time_travel {"action":"replay_check"}                          # the whole history; "from_frame"/"to_frame", "stride"
#   replay check f100..f399: 299 checked, 299 match, 0 diverged; skipped 0 barrier, 0 cut, 0 no next checkpoint
#   a diverged frame lists what differs: cpu / chipset fields (recorded, replayed), "ram page N", "device <name>"
#   and engine "region"s with the bytes that differ and the first offset; stops after "limit" frames (default 8)
time_travel {"action":"seek_check_on"}                         # every seek then checks the frame it lands in
#   the seek's text ends "the frame's replay matches the recording" or "DIVERGED" with the check's text;
#   status counts seek_checks / seek_check_divergences; seek_check_off switches it off (off by default)
```

A divergence means every answer after it in that frame (screen, memory, cause chain, found events) may be wrong:
report it with the check's text (the machine, the frame, the parts that differ).

The target is resolved as usual (`"target"` argument, or `auto`).

## WebAPI

The curl walkthrough below — right choice when a Python/bash pipeline drives
these steps directly over HTTP.

### Turning recording on

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/start" \
     -H 'Content-Type: application/json' -d '{}' | jq .
```

Optional body:

```json
{}                     // record; the write journal is off
{"journal": true}      // also record the write journal (12 bytes per memory write)
{"black_box": true, "minutes": 2}   // the black box: keep the last 2 minutes (default 5)
```

The black box (the engine) is for "always on" recording: it keeps only the
last minutes and never holds the machine at real speed - turbo or a host
speed above 1x stops it first (history kept, `last_stop_reason:
"acceleration"`), and it starts a new session once nothing accelerates. No
acceleration lock below applies to it (only fast disk reads as off while it
records), and it refuses no load: inserting a
tape, a disk or another medium ends its session (the recording up to there
stays in its folder) and the next one starts at the next frame. The same
holds for the history DeZog starts for reverse debugging. Same on the other surfaces: CLI
`ttd start --black-box --minutes 2`, Lua `ttd_start(false, true, 2)`, Python
`emu.ttd_start(black_box=True, minutes=2)`; unreal-qt: Debug > Time Travel >
Always Record. `GET /ttd/status` shows `black_box: true` and the folder its
segment files go to (`recording_folder`, in unreal-qt and the automation app).
When the black box restarts (after turbo, a host speed, a machine change)
its previous recording stays in its folder: `POST /ttd/load {"path": "<folder>"}`
(or any `segment-NNNN.ttd` in it) loads it.

The write journal only speeds up "who wrote address X last": with it the
answer is instant, without it the search replays one frame (a few ms, same
answer). Switch it during the recording or build it afterwards:
[ttd-write-journal.md](ttd-write-journal.md).

StartRecording **auto-enables** the `timetravel` and `debugmode` runtime
features. On stop it turns `debugmode` back off if it was the one that
enabled it; `timetravel` stays on. Idempotent: starting twice is a no-op
(`already_active: true`). A start the recorder refuses answers `409` with the reason
(`"the recording did not start: device table: device uart (type 24) is registered twice"`,
`"... the machine reports no RAM pages to record"`), every surface alike.

While recording (and while the machine sits in `detached`) the
**acceleration lock** holds the host speed at 1x (`PUT /settings/speed`
other than 1 answers `409`) and fast disk off (it also compresses the FDC's
timing, which a replay cannot repeat). Turbo mode, turbo tape and fast tape
stay on while the engine records: turbo only drops the host's pacing, and the
tape trap is a recorded edit the replay applies. **Load a tape from
zero inside the recording at full speed**: `PUT /settings/turbo_mode true`
(or let turbo tape warp the load; the ROM loader's blocks load at once
through fast tape), then turbo off for the part you want to watch in real
time. A replay or the machine in `detached` reads the fast loaders as off. The
previous settings come back when the session returns to `idle`. Full
rules: [command-interface.md → TTD Session Rules](../../docs/emulator/design/control-interfaces/command-interface.md#ttd-session-rules).

### Watch it record

```bash
curl -s "$BASE/emulator/$EMU_ID/ttd/status" | jq '{
  state, session_start_frame, current_end_frame, checkpoint_count,
  page_store_used_bytes, write_journal_records, coverage_index_frames, ttd_available}'
```

| Field | Meaning |
|:--|:--|
| `state` | `idle` / `recording` / `detached` |
| `current_end_frame` | live head of the timeline |
| `checkpoint_count` | frames captured |
| `page_store_used_bytes` | compressed dirty-page budget in use |
| `write_journal_records` | write journal entries (0 when it was not recorded) |
| `write_journal_segments` | the spans the write journal covers |
| `history_limit_frames` / `history_limit_bytes` | the history limit (0 = none), see below |
| `history_bytes` / `evicted_checkpoints` | checkpoint data held now / oldest checkpoints released by the limit (no recording folder) |
| `evicted_to_disk_segments` / `read_back_*` | with a recording folder: segments on disk only (still seekable) / the read-back cache a seek into them fills |
| `ttd_available` | `false` → build lacks TTD (treat status as capability probe) |

MCP: `time_travel` `{"action":"status"}`.

### What ended the session, why a load was refused

The operation log names every reset, disk autostart, snapshot load, media change, ROM load, GS card switch, speed
change, state transfer, tool edit (memory, registers, ports, sectors) and TTD verb (start, stop, discard, seek, load,
resume), the mode the rules saw (`recording` = a recording you started, `black-box` = the background one) and what it
did to the session (`end-keep-history`, `media-changed`, `stop-then-media-changed`, `machine-changed`,
`timing-changed`) - refusals included, with the same sentence the refused call answered:

```bash
curl -s "$BASE/emulator/$ID/operations?limit=5" | jq '.entries[] | {seq, frame, kind, summary, source, status, mode, effect, detail}'
# poll for what is new: ?since=<last_seq of the previous answer>
```

`source` says who asked (`qt`, `webapi`, `mcp`, `cli`, `lua`, `python`, `gdb`, `dezog`): a session ended by a reset
from the UI while your script recorded shows up as `qt`.

MCP: `emulator_manage` `{"action":"operations","limit":5}`; CLI `ops 5`; Lua / Python `operations()`.

### Stop / resume / invalidate

```bash
# Stop capturing — history RETAINED, browsable (state -> "idle";
# it becomes "detached" once you seek or step into it)
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/stop" | jq '.state'

# Drop everything, back to "idle" (live machine untouched)
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/invalidate" | jq '.state'

# Keep only the newest history while recording (long sessions, big machines
# such as TSL-VDAC2 at ~0.6 MB per frame). With a recording folder (unreal-qt)
# older segments only leave memory: their files keep them and a seek reads one
# back. Without one the oldest frames are released, the session start moves
# forward, a file saved later replays what is left.
# 0 = no limit; a field left out is kept. MCP: time_travel action
# "history_limit" with history_frames / history_bytes (also on "start").
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/history-limit" \
  -H 'Content-Type: application/json' -d '{"bytes": 4294967296}' | jq

# From a past point (after a seek/step, state "detached"): continue recording
# there. Before the end of the active branch a new branch forks at that point
# and the old future stays on its parent (GET /ttd/branches). Refused
# (resumed:false) from "idle".
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/resume" | jq '.state'
```

Seek, step, find-last and reverse-* during `recording` pause the recording:
everything up to that instant is kept, the state is
`detached` and `/ttd/status` says `recording_paused: true`. Resume at the
paused point (`POST /ttd/resume` while there, or seek back to it first)
continues the same recording; running the machine forward through it
continues it too; `POST /ttd/stop` ends it.

`memory-at` at a frame start, `memory-diff` and `memory-series` do not pause:
they read the store, the machine runs on and the recording keeps recording
(no resume needed after them). With `tinframe` (a point inside a frame) they
pause like a seek.

### Traveling

```bash
# Where am I?
curl -s "$BASE/emulator/$EMU_ID/ttd/position" | jq '.'
# → {"current": {"frame": 12345, "tinframe": 0},
#    "session_end": {"frame": 12402, "tinframe": 0}, "state": "detached"}

# Seek to an absolute point (frame + optional intra-frame t-state). A frame
# alone is the frame's end on the engine: arrived_at {frame, <its length>},
# the state and picture of {frame+1, 0}; "tinframe": 0 is the frame's start
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/seek" \
     -H 'Content-Type: application/json' \
     -d '{"frame": 12000}' | jq '{reached, arrived_at, halt_reason}'

# Frame stepping
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/step-back"    | jq '.frame'
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/step-forward" | jq '.frame'

# Replay check and seek check (does the replay reproduce the recording)
curl -s "$BASE/emulator/$EMU_ID/ttd/replay-check?from_frame=12000&to_frame=12100&text=true" | jq -r .text
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/seek-check" \
     -H 'Content-Type: application/json' -d '{"enabled": true}'     # each seek's answer gains replay_check

# Instruction stepping (either direction)
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/step-instruction" \
     -H 'Content-Type: application/json' \
     -d '{"dir": "back"}' | jq '{stepped, frame, tinframe}'
```

`halt_reason` on seek: `target` (arrived), `external_event` (blocked by a
replay barrier — tape transport command, WD1793 sector/track write, or a
memory edit made by a tool (WebAPI, CLI, Lua, Python, DeZog) while
recording; the response carries `blocking_marker`, and
`GET /ttd/markers` lists them all), `out_of_range`. Keyboard and mouse input
are journaled and replayed, so they are not barriers. Tape commands, disk
writes and tool memory / register edits are replayed too and never block a
seek. A seek before the earliest kept position
answers `out_of_range` with `earliest` (also in `GET /ttd/status`).

Every scrub pauses the emulator first and leaves it paused at the new
position; the screen/UI repaint automatically. To continue live execution
from a past point: seek, then `POST /ttd/resume` (it resumes the emulator).

### Audio during a replay

The audio capture (`POST /audio/capture`, also `to_file`) keeps working while the machine replays; nothing blocks
its sample tap (measured on a Pentagon with a 2 kHz beeper loop: 2046 Hz replayed against 2043 Hz live). What gets
sound differs by move:

- `seek` (either direction) fast-forwards the frames from the nearest checkpoint without rendering sound: only the
  last frame of the jump reaches the capture (about 1 frame of samples for a 40-, 50- or 80-frame jump).
- `step-forward` renders the sound of every frame it replays (50 steps gave 51.2 frames of samples).

Short spans: seek to the start, arm a capture, step forward frame by frame. A long span, or the AY register
writes (the device histories write nothing during a replay): rewind, drop the TTD and free-run with the captures
armed - [audio-mixer-and-capture.md](../peripherals/audio-mixer-and-capture.md#sound-or-ay-writes-of-a-recorded-ttd-span-rewind-drop-the-ttd-free-run-with-a-capture).
The synthesizer phase after a `seek` (AY envelope / noise, FM) was not compared with the original on music, only the
tone; a free run does not have that question.

### Bookmarks (agent-friendly labels)

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/bookmarks" \
     -H 'Content-Type: application/json' \
     -d '{"label": "before-crash"}' | jq .          # defaults to current position
# or at a specific point:
#   {"label": "menu", "frame": 5000}

#   {"label": "menu", "frame": 5000, "note": "...", "tags": ["ui"], "watch": ["#5C78:3"]}
#   (the moment's registers, instruction and watched bytes are kept with it; "context": false skips them)

curl -s "$BASE/emulator/$EMU_ID/ttd/bookmarks?tag=ui" | jq '.bookmarks[]'
curl -s -X PUT "$BASE/emulator/$EMU_ID/ttd/bookmarks/menu" \
     -H 'Content-Type: application/json' -d '{"note": "the menu loop at #8A10", "add_tags": ["loop"]}' | jq .text
curl -s "$BASE/emulator/$EMU_ID/ttd/export-bookmarks?format=markdown" | jq -r .text   # or profile / json; path=...
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/seek" \
     -H 'Content-Type: application/json' \
     -d '{"bookmark": "before-crash"}' | jq '.arrived_at'
curl -s -X DELETE "$BASE/emulator/$EMU_ID/ttd/bookmarks/before-crash" | jq .
```

MCP: `time_travel` actions `bookmark_add` / `bookmark_list` / `bookmark_note` / `bookmark_export` /
`bookmark_delete` / `seek_bookmark`. Labels: non-empty, ≤ 63 chars; notes ≤ 4096; ≤ 8 tags; ≤ 8 watched ranges of
≤ 16 bytes. Notes, tags and context are saved in the `.ttd` file.
Bookmarks are advisory annotations — they never block replay.

### Save the session (.ttd) and load it back

```bash
# Serialize (read-only: does not invalidate the live timeline; pause first for a stable dump)
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/dump" \
     -H 'Content-Type: application/json' \
     -d '{"path": "scratch/session-001.ttd"}' | jq .

# Later (same or fresh instance): replace the session entirely
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/load" \
     -H 'Content-Type: application/json' \
     -d '{"path": "scratch/session-001.ttd"}' | jq .
```

A failed dump answers with the real reason (`reason`: `io` 409 with the system's words, `session` 409, `no_space`
507 only for a full disk, `too_large` 500) and removes its `<path>.partial` file (`partial_removed`). Long sessions
need no splitting: streams over the 1 GiB record limit are chunked.

### Long verbs as jobs

A dump or a load of a long session, `probe-frames`, `memory-series`, `find-event`, `replay-check`, `export-clip`,
`journal-build`, `branch-create`, and a `find-last` or `reverse-continue` over a long window can outlast a client's
HTTP timeout. With `async` the call answers the job's id
at once (HTTP 202) and the work runs in the emulator; wait for its end with a long-poll, not a `sleep` loop:

```bash
JOB=$(curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/dump" -H 'Content-Type: application/json' \
      -d '{"path": "scratch/session-001.ttd", "async": true}' | jq -r .job)
curl -s "$BASE/jobs/$JOB?wait_ms=60000" | jq '{state, error, text}'    # up to 60000 ms a call; repeat while not ended
curl -s "$BASE/emulator/$EMU_ID/jobs" | jq '.jobs[] | {job, kind, state}'   # this instance's jobs
curl -s -X DELETE "$BASE/jobs/$JOB"                                    # cancel
```

States: `queued`, `running`, `done`, `failed`, `cancelled`. The TTD jobs of one instance run one after another.
`probe-frames`, `memory-series`, `journal-build`, `find-last` and `reverse-continue` stop on a cancel with what they
got; the others answer 409.
MCP: `async: true` on `time_travel` `dump` / `load` / `probe_frames` / `memory_series` / `journal_build` /
`export_clip` / `find_last` / `reverse_continue`, then `jobs {"action":"wait","job":N}`; the other long verbs through `jobs {"action":"start",...}`.
CLI: `jobs start ttd dump path=...`, `jobs wait 12`. Lua / Python: `emu.jobs(...)`. Without `async` every verb
answers as before. Reference: [jobs.md](../../docs/emulator/design/control-interfaces/jobs.md).

The path is opened by the **emulator process** (relative paths resolve
against its working directory). A load only succeeds into an instance of
the same model the session was recorded on; otherwise it answers 400 with
`ok: false` and an `error` naming both model ids — provision a matching
instance and retry. After `load` the session is idle/browsable (use
`seek` to position the machine): `GET /ttd/status` now shows
`loaded_from_file: true`, `source_path`, `captured_at_unix_ms`, plus the
recording machine's `model_id`/`model_ram_pages`. The `.ttd` header pins a ROM signature:
replaying against a different ROM set is refused, not silently wrong.
The binary format is portable (the engine's session file, schema 2: Kaitai
schema `core/src/debugger/ttd/ttd.ksy`; Python analyzer in
`tools/verification/ttd-analyzer`), so captures outlive the process. Files of the deleted v1 recorder (schema 1)
are refused.

### Inspect a file, search port journals, export a clip

```bash
# Describe a .ttd without loading it (no emulator instance involved; MCP time_travel "file_info")
curl -s "$BASE/ttd/file-info?path=scratch/session-001.ttd" \
  | jq '{session_start_frame, session_end_frame, sections, machine}'
# 400/404 with ok:false + error when the path is not a readable .ttd

# "When did the program ...?" from the port journals, no replay (MCP time_travel "port_events")
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/port-events" -H 'Content-Type: application/json' \
     -d '{"event":"key","arg":"enter","newest":true,"limit":3}' | jq -c '.hits[] | {frame, tinframe, port, value, pc}'

# Lossless frame clip, written inside the core (one call instead of seek + capture per frame;
# MCP time_travel "export_clip")
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/export-clip" -H 'Content-Type: application/json' \
     -d '{"from":100,"to":200,"path":"scratch/clip1"}' | jq '{ok, frames, bytes, planeb, width, height, seconds}'
```

- `file-info` reports `path`, `file_bytes`, `schema_version`, the frame range, `checkpoint_count`, which
  `sections` are present (`write_journal`, `coverage_index`, `bookmarks`, `input_journal`, `port_journals`, ...)
  and the recorded `machine` (model, ROM signature, devices): provision a matching instance before `load`.
- `port-events` answers on a running recording too (the engine holds the CPU for the read; a long run that keeps
  it busy gets an error saying to pause), on a stopped or paused one, on a loaded file, or on a file on disk with
  `"file": "<path>"`. `event` is one of `key`, `ear`, `ay-read`, `ay-write`, `ay-select`, `border`, `beeper`,
  `in`, `out`; `arg` (MCP: `event_arg`) is the key name or AY register. `in`/`out` narrow with `port` /
  `port_mask` / `value` / `value_mask`; `newest` returns the last hits first. The reply has `event`,
  `direction`, `count`, `truncated`, `scanned` and `hits[]` (`index`, `frame`, `tinframe`, `port`, `value`,
  `pc`, plus `ay_register` for AY events, and `device` / `tags` / `what`: the port map's device, its tags and the
  access in words - "AY: select register 7 (mixer)", "FDC: command Read sector (#80)", "paging: RAM 3 at #C000,
  screen 5, ROM 1"). A keyboard read adds `rows` (the half-rows selected) and `keys` (the
  keys it saw down, one half-row only). `context` (default on, off while a recording runs; `true` pauses it) adds
  `registers` (`af` `bc` `de` `hl` `ix` `iy` `sp`) at the IN / OUT instruction and `stack_top` (the word at SP:
  the caller's return address when the key routine pushed nothing) - replayed, the machine put back.
- `export-clip` takes `from`, `to` (frames), `path` (an absolute directory, as seen by the emulator process) and
  optional `chunk` (frames per chunk). It is synchronous (`"async": true` runs it as a [job](#long-verbs-as-jobs)),
  pauses the emulator, and is refused while recording.
  The same export on the other surfaces: MCP `time_travel` action `export_clip` (`from_frame`, `to_frame`,
  `path`, `chunk`), CLI `ttd export-clip <from> <to> <dir> [--chunk N]`, Lua `ttd_export_clip(from, to, dir)`,
  Python `emu.ttd_export_clip(from_frame, to_frame, path)`.

### Coverage heatmap (when did my code run?)

With the coverage index enabled you get per-frame executed/written/read
bitmaps — queried via `time_travel` MCP actions `coverage_probe` /
`coverage_scan` / `coverage_rare` / `coverage_summary` or the WebAPI routes
`GET /ttd/coverage/{probe,scan,rare,summary}` (parameters in
[ttd-reverse-debugging.md](ttd-reverse-debugging.md)). "When did each
instruction first / last run" over the whole recording, or over several
recordings, is the L1 analysis ([reverse-engineering.md](reverse-engineering.md)).

## Pitfalls

- **Clean up after every scenario.** A TTD session holds its history until
  it is dropped: `POST /ttd/invalidate` (MCP `time_travel` action
  `invalidate`) when you no longer need it, and delete the `.ttd` files you
  dumped once you have read them (keep dumps under `scratch/`). From the
  session file onwards (TTD v2, Phase 4) every recording also writes a
  folder under `~/.unreal-ng/ttd/` (Windows `%USERPROFILE%\.unreal-ng\ttd\`)
  while it lives: invalidate removes it, a saved recording stays as a file
  there until you delete it. Startup cleanup only removes crashed leftovers
  after 7 days; a script that forgets to clean fills the disk (about 2 GB
  per hour of heavy content).
- **`seek` beyond `current_end_frame`** → `halt_reason: "out_of_range"`,
  machine stays where it was.
- **Memory budget**: development mode costs ~64 MB journal + page store;
  long captures grow — check `page_store_used_bytes` and dump+invalidate
  between scenarios.
- **Markers**: tape commands, disk writes and tool edits are replayed and do
  not stop a seek or a reverse search; a debugger edit without its bytes, a
  reset and an unclassified marker still do (list them with `GET /ttd/markers`
  before wondering why a seek halted early).
- **One rule: a reset, a snapshot load and a change of the machine END the
  session.** Nothing is refused: the recording stops cleanly and the operation
  runs. A reset and a snapshot load keep the ended session's history (browsable,
  `last_stop_reason` `reset` / `snapshot-load`); a ROM reload, model switch,
  GS card switch or slot change is another machine and drops it
  (`machine-change`). A snapshot load that is refused (wrong model, no such
  banks, not a snapshot) ends nothing: the session ends only when the load
  goes ahead. **No new session starts by itself**: turn the `ttdrestart`
  feature on (`feature ttdrestart on`, off by default) and one starts at the next
  frame boundary; the black box always starts one. Do not look for the old
  "snapshot is part of the recording": it was removed on purpose.
- **Other loads wipe the session.** Tape load, disk load/create and a host
  speed change on a stopped session drop the whole history. Dump first if you
  need the recording.
- **A media change while recording is an event of the recording.** Tape or
  disk load / eject, disk create, `media` insert / eject / discard (SD cards,
  CD too) land at the next frame boundary (`pending` meanwhile, also on a
  paused machine) and the recording goes on; a seek to before that frame
  shows the slot empty, from it on (and back live) the medium is there.
  `end_recording` ends the recording instead.
- **A seek sets every medium to what it held there** (engine). Sectors and
  floppy tracks the guest wrote later are set back, and set forward again
  on a later seek; a replay writes them again itself. A write-protect toggle
  while recording lands at the next frame boundary as an event, and a seek
  sets the switch too. The seek's `check.issues` names a medium
  (`media_version_differs`) only for another medium in the slot or a version
  past the slot's undo log (64 MB per slot). A write after a seek back drops
  the old future of that medium, as the recording's own.
- **Branch Here / Continue Rec (formerly Rec From Here) / `POST /ttd/resume`** sets every medium back too. One
  that cannot go back (another disk in the drive, past the undo log) is
  decided by `media`: `empty` (default) ejects it (an event of the
  recording), `keep` leaves it, `ask` resumes nothing and answers
  `needs_decision` with the slots (Qt shows a dialog). The decision is in
  the operation log as `timeline-cut`. A write-through disk set back turns
  into a session disk: its file keeps its content until you save.
- **Editing the past is refused.** While the machine replays or stands at a
  point of a stopped history, a memory, register, port or sector write from
  any surface is refused (WebAPI 409, a Lua / Python error, CLI `Error:`,
  GDB `E0D`): the next seek would set the point back and the edit would be
  lost. Resume the recording there first (`ttd resume`), then edit.
- **A machine change** (ROM load, model switch, GS card switch, slot
  change) is the same rule with another machine behind it: the history is
  dropped, `last_stop_reason: "machine-change"`.
- **A reset (or a disk autostart's quick reset)** ends the session and keeps
  what was captured; a machine sitting in history goes back to `idle`.
- **ZX-Evo / ATM3 SD card** activity is recorded (the card's state, the
  guest's writes): it no longer ends the recording.
