# WebSocket Interface

| | |
|---|---|
| **Status** | 🔧 In progress. Calls (§2) and auth (§1) are implemented (2026-10-20, `core/automation/webapi/src/api-websocket.cpp`); the topic mechanism with the state topics `run.state`, `ttd.position`, `surfaces.context` and the `surface` topic (§3) are implemented (2026-10-20, control surfaces S4, `ws-hub.*`, `surface-hub.*`); the `instances` and `debug.*` topics (§3.2, §3.3) and backpressure (§4.1) too (2026-10-21); the `surface` topic's Stream Deck additions (several surfaces per connection, `features` with `activity` and `catalogue`, the whole readout vocabulary) too (2026-10-21, SD5). Views and `pin` on the `surface` topic: every `join` is a `TargetState` session (2026-10-27). |
| **Endpoint** | `GET /api/v1/ws` (WebSocket upgrade on the WebAPI port) |
| **Rules** | [automation-planes-guidelines.md](../../../guidelines/automation-planes-guidelines.md) |
| **Design** | [Stream Deck integration protocol §0](../../../inprogress/2026-10-19-streamdeck-integration/protocol.md#0-transport-one-websocket) |

One socket for every client. It **adds to REST** and replaces nothing. Every REST route can also be called on the
socket, and the socket also pushes state changes, so clients never poll.

## 1. Connection and auth

- The companion token on the handshake (`Authorization: Bearer unc_…`), or the first message `{"op":"auth","token":…}`
  for clients that cannot set headers.
- Without a token: calls (each passes the REST gates, as a request without a token does) and, from this host (a
  loopback peer), the `debug.*` topics, as `/api/v1/websocket`, and the read topics `run.state`, `ttd.position`,
  `ttd.branches`, `ttd.bookmarks`, `ttd.watches`, `ttd.status` and `video.viewport` (published state only; TTD Studio and other local tools follow the machine with
  them). The other topics and the `surface` topic need the
  token (`companion_required` otherwise; the `debug.*` topics from another host too).
- A token on the handshake passes the HTTP gates like any request with it: an unknown or revoked one is refused
  before the upgrade (401 `companion_unknown`), one with `X-Unreal-Source: mcp` too (403 `companion_not_for_agents`).
  A token sent by `auth` is checked when a topic or `join` first needs it: unknown or revoked is answered
  `companion_unknown` and the socket is closed (as the events socket); on an agent's socket (`X-Unreal-Source: mcp`)
  `companion_not_for_agents`. When the user revokes the companion, the socket is told `revoked` and closed.
- JSON objects, one per text frame. Every message has an `op`. Messages from the server also carry their topic `t`.
- Ping and pong are WebSocket control frames.

## 2. Calls

```json
→ {"op":"call","rid":7,"method":"POST","path":"/api/v1/emulator/{id}/tape/play"}
← {"op":"result","rid":7,"status":200,"body":{…}}
```

The same handler as the REST route: same scopes, body and errors. Calls with different `rid` may be answered out of
order. The sound card CPU's registers, memory and code are the REST routes with `?cpu=gs`
(`{"op":"call","method":"GET","path":"/api/v1/emulator/{id}/registers?cpu=gs"}`;
[the sound card CPU](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)), its steps `POST /step?cpu=gs`
and the others, its runs to a moment `POST /card_run_to {cpu, until, value}`; the `debug` topic's `paused` event after one has `reason` `step`, `cpu`, `cpu_pc` and `main` (where
the main CPU parked with the card: `pc`, `t_in_instruction`, `gap_t`, `frame_end`, `on_boundary`, and its
instruction's progress `elapsed_t`, `total_t`, `total_t_alt`, `bus_cycles`, `bus_cycle`, `bus_cycle_index`,
`contended`; [instruction progress](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)).
The CPU list, the card's snapshot, find, assemble and page reads are the REST routes with `cpu` too (`GET
/debug/targets`, `GET /debug/snapshot?cpu=gs`, ...). A refused call's `body` carries the error `code` as REST's does
(the forward adds it where the handler gave none).
An answer budget works the same way: `?max_chars=2000` in the path fits the result's `body` (a JSON object gets
`truncated`; [answer budgets](webapi-interface.md#answer-budgets-max_chars)).

As implemented:

- `method`: `GET`, `POST`, `PUT`, `DELETE`, `PATCH`, `HEAD`; `path` a WebAPI route `/api/v1/...` with an optional
  query string; `body` any JSON (sent as the JSON body). The sockets themselves (`/api/v1/ws`, `/api/v1/websocket`,
  `/api/v1/companions/events`) are not calls.
- `"session": "<id>"` carries an automation session (the `X-Unreal-Session` header). When the automation gate opens
  the implicit session for a call, the `result` carries it as `session`, for the next calls. A `session` that does not
  hold the instance the call changes is no pass: the gate applies as for a call without one.
- The call passes the checks every HTTP request passes before routing (CORS, companion token and scopes, session
  revocation, the automation gate), then drogon runs the route's handler; the socket's peer is the call's peer, so the
  implicit session of a socket client is the client's own.
- `result`: `{"op":"result","t":"call","rid":…,"status":…,"body":…}` (a body that is not JSON comes as `{"text":…}`).
  Errors of the socket itself: `{"op":"error","t":"call","rid":…,"error":"bad_request" | "busy","message":…}`;
  `busy` when 64 calls of the connection are in flight.
- `{"op":"auth","token":"unc_…"}` is answered `{"op":"auth","t":"call","ok":true}`; every later call carries the
  token, so the companion gate decides per call (a revoked token is refused at the next call).

Example, a host action ([command-interface.md §16](./command-interface.md#16-host-actions)):

```json
→ {"op":"call","rid":1,"method":"POST","path":"/api/v1/controllers/actions/run.pause_toggle","body":{}}
← {"op":"result","t":"call","rid":1,"status":200,"body":{"ok":true,"action":"run.pause_toggle","message":"Emulator paused","result":{…}}}
```

A polled device read is a call too, with no topic when it never loads the emulation thread; for example the TS-Conf
VDAC4 board state ([command-interface.md](./command-interface.md), `vdac4 state`):

```json
→ {"op":"call","rid":4,"method":"GET","path":"/api/v1/emulator/0f3a…/vdac4/state?log=5"}
← {"op":"result","t":"call","rid":4,"status":200,"body":{"tang":{"personality":"ft",…},"esp":{"phase":"running",…},"app":{"running":true,"name":"DOOM",…},"link":{…},"packets":{…},"audio":{…},"log":[…]}}
```

The TTD branch routes are calls like any other (`PATCH` included), for example a switch to another branch of the
history ([webapi-interface.md](./webapi-interface.md), TTD branches):

```json
→ {"op":"call","rid":5,"method":"POST","path":"/api/v1/emulator/0f3a…/ttd/branches/resume%201/switch","body":{}}
← {"op":"result","t":"call","rid":5,"status":200,"body":{"switched":true,"branch":{"id":1,"name":"+00:00:37.040",…},"arrived_at":{"frame":1852,"tinframe":0},"state":"detached",…}}
```

Once the session has more than the trunk, `ttd.position` names the branch the cursor is on (`branch {id, guid, name}`,
`branch_count`); the `ttd.branches` topic pushes the table's summary and its last change when a branch is created,
switched to, updated or deleted (never per frame; the list itself is `GET …/ttd/branches`):

```json
← {"op":"state","t":"ttd.branches","instance":"0f3a…","value":{"available":true,"count":3,"revision":7,"active":{"id":2,"guid":"…","name":"probe"},"viewed":{"id":2,"guid":"…","name":"probe"},"last":{"seq":4,"event":"created","branch":{"id":2,"guid":"…","name":"probe"},"removed":0}}}
```

The `ttd.bookmarks` topic pushes the bookmarks' count and a revision that moves on every add, edit (note, tags,
label, color) and removal, never per frame; a client reads the list (`GET …/ttd/bookmarks`) when the revision moved:

```text
← {"op":"state","t":"ttd.bookmarks","instance":"0f3a…","value":{"available":true,"count":7,"revision":12}}
```

The `ttd.watches` topic does the same for the session's watch list (TTD Studio G5): its count and a revision that
moves on every edit and on a load that replaces the list; a client reads it (`GET …/ttd/watches`) when the revision
moved:

```text
← {"op":"state","t":"ttd.watches","instance":"0f3a…","value":{"available":true,"count":2,"revision":5}}
```

The `video.viewport` topic is the overscan report of `GET …/video/viewport`, pushed when overscan or the viewport
changes; its `crop` is the rectangle of the framebuffer the window shows, so a client crops a full-frame picture
(a screenshot, `ttd/screen-at`) to it and shows what the window shows (TTD Studio's preview):

```text
← {"op":"state","t":"video.viewport","instance":"0f3a…","value":{"overscan":true,"viewport":"symmetric",
   "framebuffer":"384x304","display":"352x304","crop":{"x":0,"y":0,"width":352,"height":304},…}}
```

A dial's seek and the surface context (control surfaces S2) are calls too; their pushes (`ctx`, the `ttd.position`
readout) come with the `surface` topic (S4):

```json
→ {"op":"call","rid":2,"method":"POST","path":"/api/v1/controllers/actions/ttd.seek_by","body":{"value":{"delta":-3,"rate":18.5}}}
← {"op":"result","t":"call","rid":2,"status":200,"body":{"ok":true,"action":"ttd.seek_by","result":{"arrived_at":{"frame":1834,"tinframe":0},…,"from":1852,"frame":1834,"frames":-18,"marks":[]}}}
→ {"op":"call","rid":3,"method":"GET","path":"/api/v1/surfaces/context"}
← {"op":"result","t":"call","rid":3,"status":200,"body":{"ok":true,"instance":"0f3a…","context":"ttd","set":false,"by":null,"default":"ttd"}}
```

The surface targets, readouts and activity (Stream Deck SD4: `GET /api/v1/surfaces/views`, `target`, `sessions`,
`PUT …/sessions/{id}/pin`, `readouts`, `activity`) are calls as well; the `surface` topic (S4) pushes `target` on
`NC_SURFACE_TARGET`, the readouts and `activity` from the core's `ActivityFeed`.

### Analysis layers

The routes of the [analysis layers](../../analysis/analysis-layers.md) are calls like every REST route; the L1 build
is a job whose progress and result are the topics `analysis.progress` and `analysis.ready` (table below):

```json
→ {"op":"call","rid":4,"method":"POST","path":"/api/v1/emulator/0/analysis/start","body":{"level":"facts"}}
→ {"op":"call","rid":5,"method":"GET","path":"/api/v1/emulator/0/analysis/explain?address=0x0038"}
← {"op":"result","t":"call","rid":5,"status":200,"body":{"address":"$0038","kinds":["OpcodeFetch"],…,"text":"$0038 [ROM 0]: OpcodeFetch\n…"}}
→ {"op":"subscribe","topics":["analysis.*"]}
→ {"op":"call","rid":6,"method":"POST","path":"/api/v1/emulator/0/analysis/build","body":{}}
← {"t":"analysis.progress","op":"state","instance":"0f3a…","value":{"job":1,"state":"running","frames_done":400,"frames_total":3600,"percent":11,…}}
← {"t":"analysis.ready","op":"state","instance":"0f3a…","value":{"ready":true,"job":1,"routines":29,"blocks":263,"loops":46,…}}
→ {"op":"call","rid":7,"method":"GET","path":"/api/v1/emulator/0/analysis/query?kind=records"}
→ {"op":"call","rid":8,"method":"POST","path":"/api/v1/emulator/0/analysis/export","body":{"format":"skool","path":"game.skool","ranges":"8000-FFFF"}}
→ {"op":"call","rid":9,"method":"POST","path":"/api/v1/emulator/0/analysis/gallery","body":{"address":"$8200","scale":4}}
→ {"op":"call","rid":12,"method":"POST","path":"/api/v1/emulator/0/analysis/trace","body":{"path":"scratch/pass.uatr","from_frame":1001,"to_frame":1003}}
→ {"op":"call","rid":10,"method":"POST","path":"/api/v1/emulator/0/analysis/review","body":{"op":"next"}}
→ {"op":"call","rid":11,"method":"POST","path":"/api/v1/emulator/0/analysis/experiment","body":{"spec":{"poke":{"$8100":5},"frames":50,"expect":{"mem:$8101":"$AA"}}}}
```

The L2 structure the build made is read with `query`, written with `export` (the draft) and drawn with `gallery` (a PNG
of one graphics region, base64 in `png`); they are calls, there is no L2 topic (`analysis.ready` tells when a new
structure is there). L3 (`findings`, `review`, `experiment`, `cover`) are calls too; `experiment` and `cover` answer
when their runs are done, on their own analysis instances (the socket's other calls go on meanwhile).

### Machine state transfer

`POST /api/v1/emulator/{id}/snapshot/transfer` ([automation.md → Machine State Transfer](../../../features/automation.md#machine-state-transfer))
is a call like every REST route: the same handler (`StateTransferControl`, shared with the CLI, Lua, Python, MCP and
the Qt menu), the same report and status. There is no transfer topic: a new instance appears on the `instances` topic
(`emulator`), and the target's run state on `run.state`.

```json
→ {"op":"call","rid":20,"method":"POST","path":"/api/v1/emulator/0/snapshot/transfer","body":{"to":"1","check":true}}
← {"op":"result","t":"call","rid":20,"status":200,"body":{"ok":true,"mode":"cross-model","check":true,"copied":9,…,"summary":"transfer: ok (cross-model)\n…"}}
→ {"op":"call","rid":21,"method":"POST","path":"/api/v1/emulator/0/snapshot/transfer","body":{"model":"PENTAGON","ram_size":512}}
← {"op":"result","t":"call","rid":21,"status":201,"body":{"ok":true,"created":true,"target_id":"5c1e…","model":"PENTAGON","ram_kb":512,…}}
```

### Jobs

The long verbs run as jobs with `"async": true` ([jobs.md](./jobs.md), PLAN #122 S2): the call answers 202 with the
job at once, and the long-poll `GET /api/v1/jobs/{job}?wait_ms=N` is a call like any other. Its `result` comes when the
job ends (or after `wait_ms`, at most 60000): the hub forwards it to the REST handler, which holds no thread while it
waits, so the socket's other calls and pushes go on meanwhile. The topics `jobs.progress` and `jobs.done` tell the
same without a call (a `find-last` or `reverse-continue` job: `done` of `total` frames and its `hits` so far).

```json
→ {"op":"subscribe","topics":["jobs.*"]}
→ {"op":"call","rid":30,"method":"POST","path":"/api/v1/emulator/0/ttd/dump","body":{"path":"/tmp/a.ttd","async":true}}
← {"op":"result","t":"call","rid":30,"status":202,"body":{"job":12,"state":"queued","kind":"ttd.dump","status_url":"/api/v1/jobs/12",…}}
→ {"op":"call","rid":31,"method":"GET","path":"/api/v1/jobs/12?wait_ms=30000"}
← {"t":"jobs.progress","op":"state","instance":"0f3a…","value":{"count":1,"active":[{"job":12,"kind":"ttd.dump","state":"running",…}]}}
← {"t":"jobs.done","op":"state","instance":"0f3a…","value":{"last_job":12,"recent":[{"job":12,"state":"done","status":200,…}]}}
← {"op":"result","t":"call","rid":31,"status":200,"body":{"job":12,"state":"done","ended":true,"result":{"ok":true,"bytes":1843200,…},…}}
```

## 3. Topics

```json
→ {"op":"subscribe","topics":["run.state","ttd.*"],"max_hz":20}
← {"op":"subscribed","t":"ws","topics":["run.state","ttd.position"],"max_hz":20}
← {"t":"run.state","op":"state","instance":"0f3a…","value":{"state":"paused","speed":1,"turbo":false}}
← {"t":"ttd.position","op":"state","instance":"0f3a…","value":{"frame":1834,"tinframe":0,"first":0,"end":9000,"end_tinframe":0,"state":"idle","history":true,"paused":true,"fps":48.828125}}
→ {"op":"unsubscribe","topics":["ttd.position"]}
← {"op":"unsubscribed","t":"ws","topics":["run.state"]}
```

| Topic | Pushes | Scope | Status |
|:--|:--|:--|:--|
| `run.state` | per instance `{state: running \| paused \| stopped, speed, turbo, pace: {preset, label, unit, count, interval_ms, effective_ms, running, stop_reason}}` (`speed`: the host setting 1..16, as the `run.state` readout; the composed clock with the machine's own turbo is `emulator.stats` cpu.multiplier; `pace`: the paced run, `GET /run_pace` without its tick count) | none (a read) | implemented (`pace` 2026-10-21) |
| `ttd.position` | per instance the TTD published cursor `{frame, tinframe, first, end, end_tinframe, state, history, paused, fps, unit, unit_count}` (the `ttd position` verb's bounds; `unit`: the scrub unit of `ttd.seek_by`, `ttd.scrub_unit`); with more than the trunk also `branch {id, guid, name}` (the branch the cursor is on) and `branch_count` | none | implemented (`unit` 2026-10-21, `branch` 2026-11-13) |
| `ttd.branches` | per instance the branch table's summary: `{available, count, revision, active {id, guid, name}, viewed {id, guid, name}, previous {id, guid, name} | null (the branch `to=previous` goes to), last: {seq, event: created \| switched \| updated \| deleted, branch {id, guid, name}, removed} \| null}` (`removed`: how many branches a delete took; a prune is one delete event naming its first branch; the rows are `GET /ttd/branches`, [TTD branches](../../../inprogress/2026-11-08-ttd-branches/surfaces.md)) | none | implemented (2026-11-13) |
| `ttd.watches` | per instance the session's watch list summary `{available, count, revision}` (the revision moves on every edit of `ttd watches` and on a load that replaces the list); the list itself: `GET …/ttd/watches` | per change | implemented (TTD Studio S9) |
| `surfaces.context` | per instance the surface context `{context, set, by, default}` (`GET /api/v1/surfaces/context`) | none | implemented |
| `streamdeck.status` | the Stream Deck daemon as unreal-qt supervises it, once for the process (no `instance`): `{attached, state, mode, activity, own, pid, deck_attached, restarts, error, version, decks, viewers, surface, pairing: {state, code, paired, companion_id, error}, pack: {serial: a pack or scenario}}` (the fields of `GET /api/v1/streamdeck` that change with events, [command-interface.md §16.2](./command-interface.md#162-the-stream-deck-daemon)) | none | implemented (SD7) |
| `audio.mixer` | per instance the mixer's levels and mute / solo: `{master: {muted}, solo, devices: [{source, muted, solo, audible, volume, peak, active, channels?: [{key, muted, solo, audible, volume?, peak?}]}]}` (`GET /audio/levels`, the readout `audio.mixer`; [mixer channels](../audio/mixer-channels-and-settings.md)); a meter that moves sends at `max_hz` | none | implemented |
| `media.recent` | the files opened lately, the same for every instance: `{revision, kinds: {snapshot: [...], tape: [...], ...}, all: [{index, kind, name, path, time}]}` (`GET /api/v1/recent`, [media.md → Recent files](../../../features/media.md#recent-files)) | none | implemented (2026-10-21) |
| `media.rzx` | per instance the RZX playback `{loaded, active, name, state, frame, total_frames, progress, desyncs}` and recording `{recording, record_frames}` (`GET /rzx/status`) | none | implemented (2026-10-21) |
| `cap.record` | per instance the video recording `{available, recording, paused, frames, seconds, bytes, output}` (`GET /video/record/status`) | none | implemented (2026-10-21) |
| `machine.switches` | per instance the front-panel switches `{switches: [{name, on}]}` (`GET /switches`) | none | implemented (2026-10-21) |
| `input.connectors` | per instance the joystick connectors `{connectors: [{id, kind, device, fixed, port?}]}` (`GET /controllers/connectors`) | none | implemented (2026-10-21) |
| `analysis.progress` | per instance the `analysis build` job of the [analysis layers](../../analysis/analysis-layers.md) `{job, state: none \| queued \| running \| done \| failed \| cancelled, frames_done, frames_total, percent, error}` | none | implemented (P2, 2026-10-26) |
| `analysis.ready` | per instance the L1 the last build made `{ready, job, routines, blocks, loops, instructions, frames, checked, diverged, path}` | none | implemented (P2, 2026-10-26) |
| `jobs.progress` | per instance its queued and running [jobs](./jobs.md) `{count, active [{job, kind, summary, state, done, total, unit, percent, cancel_requested}]}` (`GET /api/v1/monitor/jobs.progress`); a new value when a job is queued, starts or ends, and at most every 100 ms of its progress, coalesced at `max_hz` | none | implemented (S2, 2026-11-22) |
| `jobs.done` | per instance the jobs that ended `{last_job, recent [{job, kind, summary, state: done \| failed \| cancelled, status, error, ended_ms}]}` (the last 8, newest first: two ends inside one push are both there; the result is `GET /api/v1/jobs/{job}`) | none | implemented (S2, 2026-11-22) |
| `surface` | control surfaces: opened by `join` (not by `subscribe`): `action`, `result`, `ctx`, readouts, `target`, `revoked` ([below](#31-the-surface-topic)) | per action | implemented (S4); `activity`, `catalogue`, the readout vocabulary and views: Stream Deck SD4 |
| `instances` | the companion's live view of the instances (`hello`, `emulator`, `emulator_gone`, `snapshot`): `/api/v1/companions/events` on this socket ([§3.2](#32-the-instances-topic)) | none (a companion's own view) | implemented |
| `debug.events` | debugger events: `paused`, `resumed`, `step_done`, `breakpoints_changed`, `callbacks_changed`, `watch_hit` / `watch_added` / `watch_removed` / `watch_error`, `section_timer_started` / `_stopped` / `_cleared` / `_break`, `edited`, `run_control`, `labels_changed`, `targets_changed` (the `debug` topic of `/api/v1/websocket`, [§3.3](#33-the-debug-topics)) | none; no token needed from this host | implemented |
| `host.stats` | the host process, once for the process (no `instance`): `{cpu_percent, cpu_percent_host, cores, rss_bytes, peak_rss_bytes, virtual_bytes, threads, cpu_time_s, uptime_s, …}`, sampled at most twice a second (`GET /api/v1/monitor/host.stats`, [command-interface.md §17](./command-interface.md#17-monitoring)) | none | implemented |
| `host.clients` | the process: per plane (`rest`, `ws`, `events`, `debug_ws`, `mcp`, `cli`) `{connections, opened, requests}`, `companions`, `instances` (`GET /api/v1/monitor/host.clients`) | none | implemented |
| `video.present` | the process: the GUI window's way to the screen, `available` (false headless), `emulator`, `presenter` (metal / dxgi / gl-timed / vulkan / gl / software), `renderer` (gl / vulkan / `""`: what the GPU screen draws with; a fall back from Vulkan is a message), `present_policy`, `fixed_display`, `vrr`, `sync` {`mode` off / vrr / display_rate / interpolate (View > Video Synchronization's step in effect), `reason`}, `refresh_hz` {`min`, `max`}, `smooth` {`setting`, `mode` in effect, `device`, `game`}, `display` {`setting` keep / match, `state` keep / matched / unchanged, `reason`, `hz`, `original_hz`, `machine_hz`}; a message when the presenter turns to VRR or back, the display rate switch acts or a setting changes, never per frame (`GET /api/v1/monitor/video.present`) | none | implemented |
| `controllers.devices` | the process: the host input devices `{available, revision, devices [{id, name, family, layout, backend, role, pin, layers, context, outputs, battery {known, text, level?, coarse?, charging?, wired?}, light {available, reason?}, notice?}]}`, the entries of `GET /api/v1/controllers/devices` ([controller manager surfaces, the topic](../../../inprogress/2026-10-17-controller-manager/surfaces.md#the-controllersdevices-topic-built)); a new value when a device arrives or leaves, its battery, notice, light, role or pin changes (`GET /api/v1/monitor/controllers.devices`); `available: false` without a host input owner (no Qt client) | none | implemented (2026-11-04) |
| `emulator.stats` | per instance the measured pace `{state, measuring, fps, nominal_fps, speed_percent, frame_time_us {avg, max}, frame_budget_percent, halted_percent, interrupts_per_frame, frame, t_states, turbo, cpu {mhz, base_mhz, multiplier, host_multiplier, hw_turbo_ratio}}`: a new value every 0.5 s while it runs (`GET /api/v1/monitor/emulator.stats`) | none | implemented |
| `debug.breakpoints` | per instance `{total, active, inactive, owned, by_kind {…}, groups [{name, total, active}], last_hit}` on every change of the set and on a new last hit (`GET /api/v1/monitor/debug.breakpoints`; the events are `breakpoints_changed` on `debug.events`) | none | implemented |
| `media.slots` | per instance every media slot `{slots [{id, kind, present, pending, name, format, dirty, changed_units, protect}], loaded, dirty}` (`GET /api/v1/monitor/media.slots`) | none | implemented |
| `recording.state` | per instance `{available, enabled, recording, paused, mode, file, frames, duration_s, emulated_s, file_bytes, fps}` (`GET /api/v1/monitor/recording.state`) | none | implemented |
| `debug.labels` | per instance `{total, sets [{id, title, enabled, symbols}]}` (`GET /api/v1/monitor/debug.labels`) | none | implemented |
| `ttd.status` | per instance `{state, recording, history, frame, first, end, frames, checkpoints, memory_bytes, history_bytes, page_store_bytes, bookmarks, write_journal_records, input_events, evicted_checkpoints, evicted_to_disk_segments, evicted_to_disk_checkpoints, read_back_segments, read_back_bytes, read_back_loads, read_back_hits}`: the cursor's fields at the rate, the sizes refreshed every 2 s (`GET /api/v1/monitor/ttd.status`; the full status is `GET …/ttd/status`) | none | implemented |
| `debug.timeline` | per instance the GS debugger's twin timeline, published state only: `{available, armed, state, revision, cpu, frame, density [the newest 10 frames]}` (`GET /api/v1/monitor/debug.timeline`); the paused detail is `GET /debug/timeline` (also a socket `call`) | none (at most 10 Hz) | implemented |
| `debug.analyzers` | per instance the profilers' session states `{opcode, memory, calltrace, coverage {available, recording, instructions}, cpuprofile, pchist}` (`GET /api/v1/monitor/debug.analyzers`) | none | implemented |
| `debug.markup` | per instance the [memory markup](../../../inprogress/2026-11-05-software-metadata-profile/README.md) `{available, revision, runtime (facts, facts-physical, coverage, none), layers [{layer, source, claims, entries, comments}]}` lowest first (`GET /api/v1/monitor/debug.markup`); a new value on every layer change (a mark, a comment, a clear, a profile laid over) and every L2 build | none | implemented (2026-11-05) |
| `controllers.state` | per instance `{connectors [{id, kind, device, plugged, fixed}], plugged}` (`GET /api/v1/monitor/controllers.state`) | none | implemented |
| `game.events` | per instance the game's events `{available, profile, frame, seq, events {<name>: {kind, fires, last_frame, level, value, condition?, condition_error?}}, recent [{seq, frame, name}]}` (`GET /api/v1/monitor/game.events`); a new value when an event fires or a watched value changes, coalesced at `max_hz`: `recent` holds the fired ones between two messages | none | implemented |
| `debug.watches` | per instance the memory watches' totals `{available, session, revision, watches [{name, kind (region / port), start + length or port + mask, reads, writes, executes (regions)}]}` (`GET /api/v1/monitor/debug.watches`); published at every frame's end and on every watch change; the callers and values are in `GET .../profiler/memory/watches` | none | implemented |
| `debug.cpuprofile` | per instance the [CPU time profile](../../analysis/cpu-profile.md)'s totals `{available, active, frames, tstates, instructions, acknowledges, routines, pages, depth, discontinuities, frames_kept}` (`GET /api/v1/monitor/debug.cpuprofile`); the report, the series and the exports are `call`s of `/api/v1/emulator/{id}/cpuprofile/*` | none | implemented |
| `debug.irq` | per instance the [frame INT diagnostics](../../analysis/interrupts.md): the counters of `state interrupts` plus `capture {active, counts, recorded, omitted, guards, ...}` and `recent` (the newest 8 events `{index, kind, pc, frame}`; `GET /api/v1/monitor/debug.irq`); the report is a `call` of `/api/v1/emulator/{id}/irq/report` | none | implemented |
| `debug.invariants` | per instance the [live invariants](../../analysis/invariants.md): `{available, armed, rules, total, recorded, dropped, failures, recent}` (`recent`: the newest 8 records `{index, rule, bug, address, pc, frame}`; `GET /api/v1/monitor/debug.invariants`); the records and the rules are `call`s of `/api/v1/emulator/{id}/invariants/*` | none | implemented |
| `devices.access` | per instance the [device access watch](../../../inprogress/2026-11-02-device-access-watch/README.md) `{available, active, continuous, frames_observed, window, dropped_channels, channels [{device, channel, dir, port, input, frames, reads_per_frame, tested_bits, sites [{pc, count, tested_bits}], other_sites}]}` (`GET /api/v1/monitor/devices.access`); a new value at every folded frame while the watch counts (a media load, `controllers auto apply`, the feature `deviceaccess`), coalesced at `max_hz` | none | implemented (2026-11-03) |
| `debug.asm_sync` | the asm synchroniser's watch: `asm_sync_*` (the `asm_sync` topic of `/api/v1/websocket`) | none; no token needed from this host | implemented |

- `subscribe` takes names or prefixes (`ttd.*`, `*`) and adds to what the connection has; `unsubscribe` removes.
  Each is answered `subscribed` / `unsubscribed` with the connection's topics. An unknown name is answered
  `{"op":"error","t":"<name>","error":"Not Found"}` once and ignored; `surface` in `topics` is a `bad_request`
  (`join` opens it).
- A state topic sends each instance's value at once on `subscribe`, then only values that changed, one `state`
  message per instance, at most `max_hz` times a second (1 … 50, default 10, per connection). `{"op":"gone"}` tells an
  instance went.
- A prefix such as `debug.*` from a peer without a token (a loopback debugger) takes the event topics (and, `ttd.*`,
  the loopback read topics) and skips the
  state topics it may not have, without an error; a name it may not have is still `companion_required`.
- A topic of the process (`streamdeck.status`, `host.stats`, `host.clients`, `video.present`, `controllers.devices`) sends one `state` message without `instance`:
  `{"t":"streamdeck.status","op":"state","value":{…}}`, at once on `subscribe`, then on change.
- Messages of the hub itself (`subscribed`, `unsubscribed`, their errors, `revoked` before a `join`, `slow_consumer`)
  carry `t: "ws"`; those of the calls (`result`, `auth`) `t: "call"`.

Each module adds its topics here (automation planes guidelines §3).

The device catalog (`GET .../state/devices`, a `call` here) has no topic: its set changes only with the machine's
devices, and a slot change makes a new instance, which `instances` announces (`emulator_gone`, then `emulator`).

### 3.1 The surface topic

The control surfaces protocol ([protocol.md](../../../inprogress/2026-10-18-control-surfaces/protocol.md)): a process
(a Stream Deck daemon, a test) joins as one surface and acts by action id.

```json
→ {"op":"join","v":1,"name":"streamdeck-bridge","model":"elgato.streamdeck.plusxl","target":"follow"}
← {"op":"welcome","t":"surface","v":1,"session":"s7","instance":"0f3a…","context":"play","scopes":["run","input",…],"target":{"instance":"0f3a…","index":0,"model":"PENTAGON","ram_kb":128,"view":null,"mode":"follow"},"readouts":["ttd.position","run.state"]}
→ {"op":"subscribe","readouts":["ttd.position","run.state"],"max_hz":50}
← {"op":"readout","t":"surface","instance":"0f3a…","values":{"ttd.position":{…},"run.state":{…}}}
→ {"op":"action","id":"ctx.set","value":"ttd","rid":40}
← {"op":"ctx","t":"surface","instance":"0f3a…","context":"ttd","by":"companion:c-3f9a01b2c4d5"}
← {"op":"result","t":"surface","rid":40,"ok":true,"body":{"context":"ttd",…}}
→ {"op":"action","id":"ttd.seek_by","value":{"d":-3,"rate":18.5,"unit":"frames"},"rid":41}
← {"op":"result","t":"surface","rid":41,"ok":true,"body":{"arrived_at":{…},"marks":[…],…}}
→ {"op":"bye"}
```

| From the client | |
|:--|:--|
| `join` | `v` (≥ 1), `name`, `model`, `serial`?, `target`? (`"follow"`, default: the followed instance of `TargetState` (the front view's active instance, else the selected one, else the only one: the same as `instances` `followed` and `GET /api/v1/surfaces/target`), followed; `{"instance": id or index}`: pinned to it; `{"view": id or number}` (`"v2"` or `2`): pinned to the view, `not_now` while the host has no views, `Not Found` for an unknown one), `features`? (`activity`, `catalogue`; `target` is always pushed), `rid`? (echoed by `welcome` or the error). Several per connection, one per `serial` (the Stream Deck daemon joins once per deck on one socket); a second join with a serial the connection joined already: `bad_request`. |
| `action` | `id`, `value`?, `rid`?, `session`?. Value by the action's kind: press `{"p": bool}` / `true` / `{"params": {…}}` (a bare number is `bad_request`, as on REST: a parameter goes by name, `set.speed` `{"params": {"value": 4}}`); delta `{"d": n, "rate": r, …params}` / a number; level `{"l": x}` / a number; text a string. The REST spellings (`pressed`, `delta`, `level`, `params`) too. Runs on the instance's actions worker with the companion as origin: the same gate as `POST /api/v1/controllers/actions/{id}` with its token. |
| `subscribe` / `unsubscribe` | `readouts[]`, `max_hz` (1 … 50), `session`?. The names of the readout vocabulary ([Stream Deck protocol §3](../../../inprogress/2026-10-19-streamdeck-integration/protocol.md#3-readouts), `readouts.h`): `ttd.position`, `run.state`, `machine`, `media.tape`, `media.disk`, `audio.mute`, `debug.mode`, the monitoring names of the topic table (`host.stats`, `emulator.stats`, `debug.breakpoints`, …), `video.window` (the GUI window's display settings as it published them: GPU, CRT, blending, full screen, scale, HUD, keyboard, ...; `available: false` headless), `video.crt_params` (the active CRT profile's parameter values), `video.viewport` (overscan and its crop), `toggle.<id>` (every toggle of the catalogue; `toggle.feature.<name>` per feature, `toggle.set.<name>`, `toggle.hud.notice.<id>`, `toggle.view.next_layer.<name>` by name), and prefixes (`media.*`, `toggle.*`, `*`); expanded again against the instance after a rebind. |
| `pin` | `target` (as `join`'s; absent: `"follow"`), `rid`?, `session`?: the surface pins itself or follows again; answered by `target` (with the `rid`, also when nothing moved) or an `error` (`Not Found`, `not_now`). |
| `bye` | `session`?: with one, that surface ends and the socket stays; without, every surface of the connection ends and the socket closes. |

`session` names the surface an op is for (the id its `welcome` gave); it may be left out while the connection has one
surface (`bad_request` with several). Every message of a surface carries its `session`. Every `join` opens a
`TargetState` session with the same id (kind `companion`, the serial, the companion's id), so
`GET /api/v1/surfaces/sessions` and the GUI's surfaces table list the surface and
`PUT /api/v1/surfaces/sessions/{id}/pin` pins it; the session closes with the surface (`bye`, the socket gone).

| From the core | |
|:--|:--|
| `welcome` | `v`, `session`, `rid` (the join's), `serial`, `instance`, `context`, `scopes[]`, `target`, `views[]` (the host's views front first, as `GET /api/v1/surfaces/views`: `id`, `name`, `owner`, `position`, `active`, `index`), `readouts[]` (every name the bound instance has), `features[]` (those taken), `catalogue_rev`. |
| `result` | `rid`, `ok`, `error`?, `message`?, `body` (the action's result; `ttd.seek_by` has `marks`). Only for an action with a `rid`; a failure without a `rid` is an `error`. Deltas queued behind a running one merge; every merged `rid` gets the merged result. |
| `ctx` | `instance`, `context`, `by`: the bound instance's context changed (a `ctx.set` anywhere: `by` names the setter; the default flipping when a TTD history appears or goes: `by` `default`), and after a rebind. |
| `readout` | `instance`, `values{}`: in full after `subscribe` and after a rebind, then only the values that changed, at most `max_hz`. |
| `target` | `instance` (null: none), `index`, `model`, `ram_kb`, `view` (`{id, name}`, null: no view shows it), `mode` (`follow` / `view` / `instance`), `pin` (`follow`, `view:v2`, `instance:<id>`), `source` (how a follower found it: `view`, `selected`, `sole`, `none`): the session's target changed (`NC_SURFACE_TARGET`: a view got the focus or changed its active instance, a pin from the host or the `pin` op, a pinned instance or view gone: the pin falls back to following; the selection, instances coming and going), and as the `pin` op's answer. |
| `activity` | With `features: ["activity"]`: an action another surface (or the GUI, a pad, a script) ran on the bound instance, as `GET /api/v1/surfaces/activity` lists it: `seq`, `instance`, `id`, `value`, `origin`, `surface` (who), `ok`, `error`?, `message`?, `t_ms`, `merged`. Never the surface's own actions (`ActionOrigin::surface`, the session that called), at most 20 a second per surface (`dropped`: how many were not sent before this one, over the rate or while the connection was congested). |
| `catalogue` | With `features: ["catalogue"]`: `rev`, the action catalogue changed (`NC_ACTION_CATALOGUE`: the Qt client registered or dropped its GUI actions). |
| `revoked` | The companion was revoked; the socket closes. |
| `error` | `error`, `message`, `rid`?, `session`?: `bad_request` (wrong field, `join` missing, a surface not named while there are several), `companion_required`, `companion_unknown`, `companion_not_for_agents`, `not_now`, `Not Found` (also an unknown `session`), or an action's refusal (`companion_forbidden`, `held_by_session`, `not_now`, the route's phrase). |

### 3.2 The instances topic

What `/api/v1/companions/events` sends ([companion protocol §4.1](../../../inprogress/2026-10-16-companion-client/protocol.md#41-events)),
as a topic: the Stream Deck daemon needs it beside the `surface` topic on one connection with one token.

```json
→ {"op":"subscribe","topics":["instances"]}
← {"op":"subscribed","t":"ws","topics":["instances"],"max_hz":10}
← {"t":"instances","op":"hello","seq":1,"companion":{…},"emulators":[{"id":"0f3a…","state":"paused","control":{…},"actions":{…},…}]}
← {"t":"instances","op":"emulator","seq":2,"emulator":{"id":"0f3a…","state":"running",…}}
← {"t":"instances","op":"emulator_gone","seq":3,"id":"4d7f…"}
→ {"op":"snapshot"}
← {"t":"instances","op":"snapshot","seq":4,"companion":{…},"emulators":[…]}
```

- `hello` (after `subscribe`) and `snapshot` (after `{"op":"snapshot"}`) are the whole view, the body of
  `GET /api/v1/companions/me`; `emulator` an instance entry that changed (state, run control, actions, model,
  selected) or a new instance; `emulator_gone` an instance closed. `seq` counts the connection's `instances`
  messages from 1. A revoked companion is told `revoked` (`t: "ws"`) and closed.
- An entry is sent only when it differs from the one last sent on this connection. The hub compares on every
  notification that can change one (state, run control, features, companions, instances, the selection) and once a
  second for what changes with time alone (a re-take cooldown, the first recorded frame), as the events socket.
- `snapshot` without the topic: `bad_request`.

### 3.3 The debug topics

DebugEventHub's events ([debugger protocol §5](../../../inprogress/2026-09-28-debugger-model/protocol.md)), the
`debug` and `asm_sync` topics of `/api/v1/websocket`, as topics `debug.events` and `debug.asm_sync`:

```json
→ {"op":"subscribe","topics":["debug.*"]}
← {"op":"subscribed","t":"ws","topics":["debug.asm_sync","debug.events"],"max_hz":10}
← {"t":"debug.events","op":"event","event":"paused","reason":"breakpoint","breakpoint_id":3,"address":32773,"access":"execute","seq":12,"instance":"0f3a…","emulator":"0f3a…","cpu":"main"}
```

- A breakpoint's or a step's `paused` carries `positions`: both lanes at the stop, `[{cpu main, frame, t, pc,
  elapsed_t?, total_t?, bus_cycle?, text?}, {cpu gs|ms, frame, units, cycle, clock_hz, units_per_t, pc, gap_t, now_t,
  frame_end}]` (the card lanes fitted; [gs-debugger design §7.2](../../../inprogress/2026-09-27-gs-debugger/design.md#72-event-stream-a4)).
- The fields of the old socket's `event`, with `t` instead of `topic` and `instance` beside `emulator`. `seq` is the
  same number the old socket sends (per instance, one numbering for both sockets).
- Every instance's events; a client that wants one filters by `instance` (the old socket's `emulator` filter is
  not taken).
- An event stream, not a value: queued per connection (256 at most), the oldest dropped first; the next event sent
  carries `"dropped": n` ([§4](#4-delivery-and-threads)).
- `callbacks_changed` (`{id, callback}`, `{id, removed: true}`, or `{id: 0, hooks}` when the script hooks go unpaced or
  back to real time): a Lua / Python [script callback](../../../features/script-callbacks.md)
  was registered, resumed, re-policied, suspended or disabled over its budget (`callback` as one entry of
  `GET /callbacks`), or removed. The routes that manage them (`GET /callbacks`, `POST /callbacks/{cb_id}/resume`,
  `DELETE /callbacks/{cb_id}`, `PUT /callbacks/{cb_id}/policy`) are `call`s like every route. A hit is not an event:
  the statistics are read with `GET /callbacks`.

```json
← {"t":"debug.events","op":"event","event":"callbacks_changed","id":3,"callback":{"id":3,"on":"tap","owner":"lua","label":"slow","target":"tap write #5C78","state":"suspended","reason":"3 calls over 1000 us within 50 frames",…},"seq":40,"instance":"0f3a…","emulator":"0f3a…","cpu":"main"}
```

- `watch_hit` (`{id, label?, frame, reasons, text_line?, paused, removed}`), `watch_added` / `watch_removed`
  (`{id, label?}`) and `watch_error` (`{id, frame, error}`: the condition failed at run time, the watch is disarmed):
  a [frame watch](command-interface.md) armed with `POST /watches` held at a frame end. A hit moves `seq` too
  (`debug/wait` wakes); with `then: pause` the machine is paused at that frame end and a `paused` event with
  `reason: "watch"` follows.

- `section_timer_started`, `section_timer_stopped`, `section_timer_cleared` (no fields) and `section_timer_break`
  (`{condition, section, frame, t, elapsed, net, interrupts}`): the [section timer](command-interface.md#55c-section-timer)
  was armed, disarmed or its results dropped, or a break condition stopped the machine at the exit of a slow pass
  (the pass that met it; the `paused` with `reason: "breakpoint"` follows). Only a stop that took place is sent: a
  run that skips breakpoints (`run_frames` without `"breakpoints": true`) sends none.

```json
← {"t":"debug.events","op":"event","event":"section_timer_break","condition":"Work>834","section":"Work","frame":19,"t":52998,"elapsed":871,"net":834,"interrupts":1,"seq":52,"instance":"0f3a…","emulator":"0f3a…","cpu":"main"}
```

```json
← {"t":"debug.events","op":"event","event":"watch_hit","id":1,"label":"over","frame":4521,"reasons":["text"],"text_line":"GAME OVER","paused":true,"removed":true,"seq":51,"instance":"0f3a…","emulator":"0f3a…","cpu":"main"}
```

- `edited` (`{source, cpu, what, count, page?, address?, length?}`): tool edits of the machine went through (any
  surface: WebAPI, CLI, MCP, Lua, Python, the debugger views). `what`: `registers`, `memory` (the CPU's view:
  `address`, `length`), `page` (a physical page: `page` as `RAM5` / `ROM2` / `CACHE0`, `address` the offset in it),
  `port` (`address` the port; a tool's port read is an access too), `state` (anything else: media, a clock, a
  device). A refused edit (the recorded past) sends none. Views that show the machine re-read on it.
  - Merged under load: one notification per instance waits in the core's message queue at a time, and the event
    carries every edit since the last one (`count`; `source` the last edit's). Memory or page edits of one CPU and
    page give one range (`address`, `length` spanning them all); edits of different kinds give `what: "mixed"` (and
    `cpu: "mixed"` across CPUs) without an address. A script writing 20 000 bytes one at a time is a handful of
    events. With no WebAPI the core posts at most ten notifications a second.
- `run_control` (`{change, surface, client?, owner?, by?}`): the run-control claim changed. `change`: `taken`,
  `released`, `revoked` (the user took control back: `by`), `expired` (an HTTP session's lease ran out),
  `retake_refused`, `superseded` (an explicit take took over an implicit session: `by`). `surface`: `gdb`, `webapi`,
  `mcp`, `cli`, `lua`, `python`.
- `labels_changed` (no fields): the instance's labels were added, removed, changed, loaded or cleared; re-read
  `GET /labels`.
- `targets_changed` (`{targets: [{cpu, available}]}`): a card CPU came or went (a General Sound card fitted or
  switched, a MultiSound inserted or removed); every CPU a debugger can name (`main`, `gs`, `ms`) with whether it
  is there now. Sent only when the set changes while the machine runs (not for the cards it was built with).

```json
← {"t":"debug.events","op":"event","event":"edited","source":"WebAPI memory write","cpu":"main","what":"memory","count":1,"address":32768,"length":16,"seq":61,"instance":"0f3a…","emulator":"0f3a…"}
← {"t":"debug.events","op":"event","event":"run_control","change":"revoked","surface":"mcp","client":"agent","by":"gui","seq":62,"instance":"0f3a…","emulator":"0f3a…","cpu":"main"}
← {"t":"debug.events","op":"event","event":"targets_changed","targets":[{"cpu":"main","available":true},{"cpu":"gs","available":false},{"cpu":"ms","available":true}],"seq":63,"instance":"0f3a…","emulator":"0f3a…","cpu":"main"}
```

## 4. Delivery and threads

- State topics, `instances` and readouts keep the latest value, coalesced at `max_hz` (≤ 50 Hz). Event topics
  (`debug.*`; `activity` with SD4) are bounded: when a client falls behind, the oldest events are dropped and the
  next event says how many (`dropped`).
- Served on the WebAPI's event loops with asynchronous I/O: no thread per connection, per topic or for the hub.
  Producers (the message centre, the actions workers, DebugEventHub) post a task to the WebAPI's main loop (a
  debugger event is queued, at most 1024 waiting, and serialised once on the loop). Values are read on events,
  never on a beat (§4.2); the hub reads published state only (the TTD cursor's seqlock, the run state, the context:
  never a read that holds the emulation thread), builds each value's JSON once per read, and sends each connection
  what changed. A state topic's message of one instance is the same bytes for every subscriber.
- `result`, `ctx`, `target` and `error` are sent as they happen, never behind a readout tick.

### 4.1 Backpressure

Per connection, on the bytes its socket has queued (the TCP connection's own buffer, behind what the kernel takes):

- **Above the high-water mark** (256 KiB; `UNREAL_WS_HIGH_WATER_BYTES`) the hub sends control messages only:
  `subscribed` / `unsubscribed`, `error`, `result`, `ctx`, `target`, `revoked`. State topics, readouts and
  `instances` are held and send their latest values once it drains (a value is replaced, never queued); events
  queue (256 per connection) and drop the oldest, the first one sent after says `dropped`. The producers never block.
- **Above it longer than the limit** (10 s; `UNREAL_WS_SLOW_CONSUMER_MS`):
  `{"op":"error","t":"ws","error":"slow_consumer","message":"… bytes queued …"}`, then the socket is closed (a close
  frame; dropped 2 s later when the client does not answer it).
- **How it is measured.** Drogon's `WebSocketConnection` does not expose its queue, but the upgraded request still
  holds the trantor `TcpConnection` (`HttpRequest::getConnectionPtr()`), and trantor calls its high-water mark
  callback on a send that leaves more than the mark queued. That sets the connection congested. trantor's
  `TcpConnectionImpl` never calls the write-complete callback it declares and has no queue size getter, so while congested the hub's tick asks for a
  probe: a ping frame (2 bytes) sent on the connection's own loop behind everything queued; when that send does not
  fire the callback the queue is below the mark and the connection drains. The measure runs on the connection's
  I/O loop; the hub reads two atomics (`WsFlow`).
- `max_hz` bounds the rate before that; the hub keeps one value per topic and instance, not a queue.

### 4.2 Event-driven reads

A paused or idle instance costs the hub nothing: no value is read, compared or serialised until something marks it
stale. Every readout and state topic has a cadence (`ReadoutCadence`, `ws-hub.cpp`):

| Cadence | Read when | Names |
|---------|-----------|-------|
| Events | the instance's state changed: a notification (`NC_EMULATOR_STATE_CHANGE`, `NC_SPEED_CHANGED`, `NC_BREAKPOINT_CHANGED`, the media, TTD and surface ones, ...), `NC_READOUTS_CHANGED` (state with no notification of its own: the mixer, TTD bookmarks, the tape transport, write protect, the profilers, the analysis jobs, the GUI's window settings, a setting set from the CLI, ...), or an action run on it (the activity feed) | `run.state`, `machine`, `audio.mute`, `debug.*` state, `media.recent`, `machine.*`, `input.connectors`, `video.*`, `surfaces.context`, `actions.unavailable`, `analysis.*`, `controllers.devices` (`NC_CONTROLLER_DEVICES_CHANGED`), `ttd.branches` (`NC_READOUTS_CHANGED` `ttd.branches`), `toggle.*` |
| Frames | the events above, and every emulated frame or CPU step of that instance (`NC_VIDEO_FRAME_REFRESH`, `NC_EXECUTION_CPU_STEP`, and `NC_READOUTS_CHANGED` `frame` once the TTD cursor of the frame is written: the frame refresh is posted before it) | everything that moves with emulated time: `ttd.position`, `emulator.stats`, `audio.mixer`, `media.tape`, `game.events`, ... (the default) |
| Meter | on time, at the subscriber's `max_hz` | `host.stats`, `host.clients`, `streamdeck.status` |

- Frames of an instance are only taken while somebody subscribes to one of its Frames values: a deck that shows
  toggles and names ignores the emulated frames entirely.
- A burst of changes within one interval (`1 / max_hz`) after a message is read once: a one-shot timer fires for the
  values held back, and is not armed when nothing waits. The interval runs from the last message sent, not the last
  read: a read that found nothing new (a frame read before its cursor was written) holds the next one back by nothing.
- The frame's own signal (`NotifyFramePublished`) is posted only while the hub watches some instance's frames
  (`FrameReadersWanted`); otherwise it costs one relaxed load per frame. `instances` is compared on its notifications, and at the moment an idle
  lease runs out or a re-take cooldown ends (`companion::NextTimedChange`): nothing waits on the clock otherwise.
- A producer of new state with no notification calls `NotifyReadoutsChanged(context, area)`
  (`emulator/readoutschanged.h`); a value cached by monitoring (`CachedValue`) is dropped on that mark.

## 5. The older sockets

`/api/v1/websocket` and `/api/v1/companions/events` keep their contracts and keep serving: they are not deprecated.
The `debug.*` topics take DebugEventHub's events through a sink (one numbering for both sockets); the `instances`
topic builds the same view as the events socket (`CompanionMeJson`). Their clients (the recipes, `index.html`,
`tools/verification/mcp/test_companion.py`) may move to `/api/v1/ws` at their own pace.
