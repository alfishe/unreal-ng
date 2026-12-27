# MCP Server (Model Context Protocol)

> AI-agent control surface for Unreal-NG: 11 smart tools + 2 router tools,
> 7 resources, Streamable HTTP with optional SSE progress streaming, and a
> zero-dependency stdio bridge for IDE integration.

## Overview

The MCP server lets LLM-driven agents (Claude Desktop, Claude Code, Cursor,
Cline, Continue, VS Code, custom SDK clients) operate the emulator the way a
human does — through high-level intent ("load this tape and run it", "why is
this frame slow?", "record a GIF of the effect") instead of raw register
poking. It sits on top of the existing WebAPI: every tool fans out to loopback
HTTP calls and forwards the payloads verbatim, so MCP clients get the same
information WebAPI clients get — identical data from the same handlers
(parity rule: all automation modules are equally important).

Design facts at a glance:

| Property | Value |
|:--|:--|
| Protocol | MCP `2025-06-18`, also `2025-03-26` / `2024-11-05` (JSON-RPC 2.0); the `MCP-Protocol-Version` header of later requests is checked (unsupported: HTTP 400; none: `2025-03-26`) |
| Transport | Streamable HTTP — JSON or SSE answers, stateless |
| Endpoint | `http://localhost:8092/mcp` (also reachable on :8090) |
| stdio | via `unreal-mcp-bridge` (one process, no deps) |
| Tools | 11 smart + `search_api`/`invoke_api` schema-driven router |
| Resources | 6 (`unreal://…`) |
| Sessions | none — no `Mcp-Session-Id`, every request is self-contained |
| Prompts | none advertised (empty `prompts/list`) |
| Token cost | ~1.6k for the tool catalog |

Implementation: [`core/automation/mcp/`](../../../core/automation/mcp/README.md)
(module internals, tool→endpoint mapping, test layout). Client hookup:
[integration-guide.md](integration-guide.md). Bridge details:
[bridge README](../../../core/automation/mcp/bridge/README.md).

## Architecture

```mermaid
graph TB
    subgraph "Agents & Clients"
        IDE["IDE / Claude Desktop / Cursor / SDK clients"]
        HTTPC["HTTP client (curl, scripts)"]
    end

    subgraph "unreal-mcp-bridge (optional, zero deps)"
        STDIO["stdio: newline JSON-RPC"]
        TRANSLATE["SSE → line translation"]
    end

    subgraph "Emulator process (shared drogon app)"
        MCPPOST["POST /mcp :8092<br/>JSON or SSE answer"]
        MCPGET["GET /mcp :8092<br/>keepalive stream"]
        ADAPTER["automation-mcp.cpp<br/>(drogon adapter)"]
        DISPATCH["mcp-dispatcher.cpp<br/>(drogon-free)"]
        TOOLS["tools + router + resources<br/>(drogon-free, jsoncpp only)"]
        CLIENT["webapi-client.cpp<br/>IApiCaller"]
        WEBAPI["WebAPI :8090<br/>/api/v1/..."]
        CORE["Emulator core<br/>(EmulatorManager)"]
    end

    IDE -- "stdio lines" --> STDIO --> TRANSLATE -- "one POST per line" --> MCPPOST
    HTTPC -- "POST / GET" --> MCPPOST
    HTTPC -- "curl -N (keepalive)" --> MCPGET

    MCPPOST --> ADAPTER --> DISPATCH --> TOOLS --> CLIENT --> WEBAPI --> CORE
    MCPGET --> ADAPTER

    TOOLS -. "progress via progressToken<br/>(SSE frames)" .-> ADAPTER
```

Key properties:

- **Drogon-free core**: the dispatcher, all tools, the router and resources
  depend only on jsoncpp — `core-tests` drives the entire protocol stack
  against a synchronous `FakeApiCaller`, no HTTP in sight.
- **Loopback orchestration**: tools never touch the emulator directly; they
  call `http://127.0.0.1:8090/api/v1/...` through `IApiCaller`. One transport,
  one truth.
- **Bridge stays a byte pipe**: it never parses JSON; SSE answers are
  translated at the line level (each `data:` payload → one stdout line).

## Transport matrix

| Path | Client speaks | Request framing | Answer | Best for |
|:--|:--|:--|:--|:--|
| stdio bridge | newline JSON-RPC on stdin | one POST per line | JSON body → one stdout line; SSE body → one line per event | Claude Desktop, IDEs, sandboxed tool environments |
| HTTP JSON (`curl`, SDKs) | HTTP POST | JSON-RPC body | `application/json` (202 + empty for notifications) | scripts, tests, simple clients |
| HTTP SSE | HTTP POST + `Accept: text/event-stream` + `_meta.progressToken` | JSON-RPC body | `text/event-stream`: `notifications/progress` frames, final frame = response | long tools (bounded recordings, multi-aspect inspection) |
| GET stream | HTTP GET | — | `text/event-stream`, `: keepalive` comment every 15 s | future lifecycle events; liveness probing |

The SSE answer mode is strictly opt-in on both ends: without the `Accept`
header **or** without a `progressToken` the server answers plain JSON — every
existing client keeps working unmodified. `DELETE /mcp` and `HEAD /mcp`
return `405` (`Allow: GET, POST`): the server is stateless, there are no
sessions to manage.

## Tool catalog

All tools accept `target` (emulator id or `"auto"`) and answer with text in
`content[]`, written for the model. The machine-readable data,
`structuredContent`, goes out only when the call asks for it: a program client
puts `"_meta": {"unreal/structured": true}` in the `tools/call` params (the
verification scripts' `mcplib`, guicontrol, the smoke test), or the call takes
`response_format: "json"`, which also adds it to `content[]` as a second text
block of compact JSON (MCP 2025-06-18, Structured Content), cut at 64 KB with a
note. Agent clients get the text alone: Claude Code, Claude Desktop and ChatGPT
hand the model the structuredContent JSON instead of the text when both come
(R3 of [agent efficiency](../../inprogress/2026-11-30-agent-efficiency/README.md):
a `run_frames` answer was 600 characters of JSON for a one-line text). Notes in
a text that point at the rest name `response_format "json"`. The AY aspect's
text carries each chip's register file (`R0-R15 hex: ...`); screen text drops
the trailing blanks of its rows. Any other value is a tool error. Every tool also takes `max_chars` (500 .. 10,000,000): the whole
answer fits in that many characters. A long text keeps its first lines and up to three last ones, with one line
between them: `... 230 of 260 lines (17,412 chars) left out for max_chars=2000; narrow the call or raise max_chars`. `structuredContent` (and its `json` echo) loses the tail of its biggest
arrays and gets `"truncated": {"max_chars", "chars", "omitted": {"<path>": <items>}}`. `content[]` fits as a whole (with
`response_format: "json"` the text gets a third and the JSON the rest); `structuredContent`, when asked for, fits the
budget on its own. A bad value is a tool error before the tool runs; without
it nothing changes ([answer budgets](../../inprogress/2026-11-04-answer-budgets/README.md)). Every tool also takes `help`: `true` (the tool's
overview: its actions and arguments) or the name of an action, aspect or argument (its full text and, for an action,
the arguments it takes); the answer comes from the server and the tool does not run. `action: "help"` with `topic`
works the same.

**Compact listing (schema diet).** `tools/list` carries a compact view of each schema: the description cut to its
first sentences, argument descriptions replaced by the actions they belong to, types / enums / defaults kept. Every
argument stays listed (agents never ask `help` for an argument they cannot see), except on `time_travel`, which lists
the arguments of its debugging actions (seek, steps, find_last, find_event, cause_chain, backtrace, memory reads...)
and leaves those of bookmarks, branches, coverage, journals, card CPUs and files to `help` (the call still takes
them). An agent pays for every listed byte on every request: a tool stays under 7 KB, the debugging core
(`time_travel`, `inspect_state`, `control_execution`, `emulator_manage`, `memory_access`, `load_software`,
`debug_code`) under 32 KB, against about 145 KB before
([agent efficiency, R1](../../inprogress/2026-11-30-agent-efficiency/README.md)). `UNREAL_MCP_SCHEMAS=full` lists the
full schemas. Unknown arguments are answered with the nearest names, not the whole list. `capture_media screenshot` with
`include_image: true` puts the pixels in an MCP `image` content block, so the
model sees the picture (the JSON echo does not repeat the base64). The
listings are in the text either way: `debug_code disassemble` writes the listing itself, one line per instruction
(`7396  CD 00 74      call #7400            ; -> draw`); `inspect_state`
`disasm` puts the same listing under `[disasm]`. The default text carries the data, not just a headline:
`memory_access read` the bytes (hexdump, up to 256 lines), `control_execution bp_list` one line per breakpoint
(`#1 0x0038 X hits 3`), `debug_code trace` one line per control-flow event (`0x02D6 jr -> 0x02C6 x7 sp 0x5BDF`), and
an `inspect_state` aspect without a text form of its own its fields as `key=value` (`[machine] model=PENTAGON
ram_kb=128 ...`, the first 1500 characters); `screen_attributes` the grid as attribute bytes, one row per line;
`audio_opl4_fm` / `audio_opl4_pcm` the channel count and the keyed ones; the status calls (`emulator_manage status`,
`analyze_performance profile_status` / `frame_cost`, `capture_media record_status` / `screen_digest`, the mouse,
joystick and keyboard `status`) their fields as `key=value`. `manage_symbols list` takes `from` / `to` (CPU addresses)
and `name` (a case-insensitive substring) and writes the first `limit` (default 100) labels one per line
(`0x09F4 PRINT_OUT rom3 code ; comment`); the whole ROM set is ~2400 labels, so filter rather than page through the
JSON. `inspect_state registers` writes the full set (the alternate registers, I, R, MEMPTR, IM, IFF1/2),
`manage_symbols resolve` the answer (`CLS = 0x0D6B rom3 code ; comment`), `type_input list_keys` the key names.
`control_execution bp_add` switches the breakpoints feature on when it is off (a breakpoint never fires without it)
and says so; `run_frame` / `run_to_interrupt` skip breakpoints: `resume` and `wait` stop at one; `run_frames` /
`run_tstates` skip them unless `breakpoints` is true. `run_frames` (1..200000), `run_tstates` and `step_n` run all
they are asked or refuse: no silent limit. Their text is the server's answer ("Ran 31000 frames (frame 31012, t 1234)",
"Ran 12 of 31000 frames: stopped at breakpoint #2 ..."), the structured result adds `frames_run`, `tstates_run`,
`frame`, `t` and `stop`; runs are split-independent (30 + 70 frames == 100:
[counted runs](../../emulator/design/control-interfaces/command-interface.md)). Live checks of all of this: [tools/verification/mcp](../../../tools/verification/mcp/README.md). Tools that perform real multi-step work report
progress when the request carries a `_meta.progressToken` (see
[Protocol details](#protocol-details)).

| Tool | Purpose | Progress |
|:--|:--|:--|
| `emulator_manage` | `preset` (a ready machine for a reproducible run in one call, created beside the existing ones and not made the selected one unless `select: true`: `model`, `ram` zero, `cards` `["edge.1=kempston"]` fitted with no restart and no polling, `features` `{kempstonmouse: false}`, `muted`, `paused` at power-on, `fast_tape` off, `take_control` - the session is yours as after `control_execution take_control` -, `replace`; the text lists the effective settings, a refusal names the valid values and leaves no instance; [command-interface.md](../../emulator/design/control-interfaces/command-interface.md#preset-machine)), create/list/status/start/stop/pause/resume/reset/destroy (`reset` is soft, the reset button; `hard: true` is a power cycle - the ZX Next boots its firmware again), `operations` (the operation log: reset, autostart, snapshot load, media insert / eject / discard and refusals, one line each with frame, machine mode, result and TTD effect; `since` = after that seq, `limit` = newest N, default 20; [command-interface.md](../../emulator/design/control-interfaces/command-interface.md)), `switch_model` (`model`, optional `ram_size` and `stranded`: the media follow, [media.md](../media.md#model-switch); the cards too, the dropped ones listed, [slots.md](../slots.md#model-switch)), ZX-bus slots `slots_catalog` (`slot`: every card planned into that slot) / `slots_matrix` / `slots_plug` / `slots_remove` (alias `slots_unplug`) / `slots_set` (planned, refused with the plan without `replace_if_incompatible`, applied by a restart, [slots.md](../slots.md)), `network_configure` (`settings`: the network settings; a ZX-bus network card change is a slot change applied by a restart, [slots.md](../slots.md#the-network-cards)), `transfer_state` (copy the target's running state in memory into `to`, an existing instance, or into a new instance of `model` with the source's sound cards, optional `ram_size`, `symbolic_id`, `start`; `keep_frame_position`; `check: true` only decides; floppies and the tape follow as clean in-memory copies with a postfixed path, SD / HDD / CD are not moved; per-item report, [automation.md](../automation.md#machine-state-transfer)), `list_models` (per-model `creatable` flags), `server` (build fingerprint + `models_creatable`), `switches` / `switch` (`switch`: turbo / cpm, `on`: the Profi's front panel), `features` / `feature` (the runtime features: the list as text with id, alias, on / off and description; `feature` with `name` and `enabled` switches one, an unknown name is refused with the valid ones - `feature name=kempstonmouse enabled=false` takes the Kempston mouse off ports `#FADF` / `#FBDF` / `#FFDF`); responses carry machine identity. `create` with `zxpoly: true` (+ `zxpoly_file`), or with a configuration as `model` (`ZXPOLY-48K`/`ZXPOLY-128K`/`ZXPOLY-PENTAGON`), starts a ZX-Poly machine, `zxpoly_status` reports its group ([recipe](../../../.recipe/machines/zxpoly.md)) | — |
| `load_software` | `.sna/.z80/.szx` snapshots, `.rzx` input recordings (played on the model they need), `switch_model` (a file for another machine: an `.spg` / `.rzx` switches unless `false`, an `.szx` of another model or a `.z80` / `.sna` the machine cannot hold, a 128K file on a 48K, only with `true`; the answer's `emulator_id` is then the new target), `.tap/.tzx` tapes (`play`: the text carries the play answer, i.e. whether the tape plays, the block and the position, or why it does not; `autostart` plays and types `LOAD ""`, a paused machine paused again), disks (`.trd .scl .fdi .udi .dsk .td0 .mgt .img .ima .mb2 .mbd .d40 .d80 .pro`; `autostart`: drive A, TR-DOS); `paused` pauses the machine first, so the program has not run when the call returns | — |
| `control_execution` | run/pause/resume/step/step_n/step_over/step_out, `run_frames`/`run_tstates`/`run_to_interrupt`, `run_to_scanline` (`scanline`) / `run_scanlines` (`count`) / `run_to_pixel` / `run_until_pc` (`pc`, `max_tstates`, `breakpoints`), `run_until` (whole frames until frame-end rules hold: `condition`, `text` (ROM-font OCR), `screen` changed / stable + `stable_frames`, `event`, `match` any / all, `max_frames`, `breakpoints`; one line "met at frame N after K frames (text, row \"...\"), PC #XXXX"), frame watches on the running machine (`watch_add` with the same rules plus `label`, `then` pause / notify, `once`; `watch_list`; `watch_remove` by `watch_id` or all; `wait` names the watch that paused: [command interface](../../emulator/design/control-interfaces/command-interface.md)), `pace` (the paced run: `pace_op` get / set / next / prev / start / stop / toggle / step, `preset`, `interval_ms`), breakpoints (`bp_add` of every type, keyboard included; `bp_remove` / `bp_enable` / `bp_disable` / `bp_toggle` by `bp_id` or `select`: all, a kind, `group:<name>`; `bp_groups`, `bp_group_set`, `bp_note`; `bp_event_kinds` (the event-kind catalog, GET /debug/event-kinds: every `event` and `chip` bp_add takes, a line each, `+` when it can fire on this machine, `-` and what it needs; the default CPU, what value / arg carry: [event-kind catalog](../../emulator/design/debugger/breakpoints-and-traces.md#the-event-kind-catalog)); `bp_export` / `bp_import` of every CPU's user breakpoints as one JSON document (`document` or `path`, `replace`, `cpu`, `select`; an import is all or nothing, the text lists the new ids or every refused entry: [format](../../emulator/design/debugger/breakpoints-and-traces.md#11-import-and-export)); a `condition` on `bp_add` of a memory or port breakpoint, `condition_dialect` `c`, `bp_condition` to change or clear it, `bp_list` shows `hits N matched M if …`: [conditional breakpoints](../conditional-breakpoints.md)), the Lua / Python [script callbacks](../script-callbacks.md) (`callbacks` lists them a line each with state and statistics, `callback_resume` / `callback_remove` / `callback_policy` (`policy` suspend, disable, ignore, unpaced for a frame or sync hook) by `callback_id`; a script registers them), `set_register`, `port_out`, `take_control` / `release_control` (the automation session: a take takes over another client's implicit session, never an explicit one, and names it and the session id for a host script; a release without a session of its own ends the MCP server's implicit session, or says who holds control; a run refused `held_by_other` names the holder and how to resolve it) | — |
| `inspect_state` | aspect fan-out: machine, registers, memory, disasm, stack, breakpoints, memory_banks, paging (tagged latches + bank table), ports (static port map with semantic tags + live routing), video (video mode report), screen (screen state, verbose), screen_flash (FLASH timing) — screen reports per command-interface.md §6.6, screen_ocr, screen_image, screen_digest, timing, rom, audio_ay, audio_fm, audio_gs, audio_covox, audio_moonsound, audio_opl4_fm, audio_opl4_pcm, audio_multisound (the ZX-MultiSound: options, CPLD, YM pair, SAA, GS, DACs, MIDI), audio_midi (its MIDI line and SAM2695: parts, programs, notes, counters; panic = invoke_api POST /api/v1/emulator/{id}/control/audio/midi {action: panic}), slots (the ZX-bus slot report: buses, slots, cards, built-ins; change it with emulator_manage slots_plug / slots_remove / slots_set), fdc, ide, cdaudio (the CD drives' audio: disc, tracks, status, head, volume, mixer row; control with invoke_api POST /api/v1/emulator/{id}/cdaudio/{verb}), rtc, mouse (device reports, see command-interface.md §3.3; CMOS cells are written with invoke_api POST /api/v1/emulator/{id}/rtc/cells), ttd (time-travel session: state, recorded range, checkpoints, current position), timeline (the GS debugger's twin timeline, GET /debug/timeline: the main CPU and a sound card's CPU on one clock; paused, NOW and the gap, each lane's recent blocks with measured widths, the next instructions, markers; running, the density per frame; `cpu` gs / ms; the text is the core's listing; the read holds a 30 s lease that arms the histories), monitor (GET /api/v1/monitor?instance=, [command-interface.md §17](../../emulator/design/control-interfaces/command-interface.md#17-monitoring): the host process's CPU %, memory and threads, the clients per plane, and the instance's emulator.stats (measured fps, real-time speed %, frame time, CPU MHz, interrupts per frame), breakpoint counts by kind and groups, media slots with unsaved changes, recording, labels, TTD sizes, profiler states, controllers; one text line per instance), boards / board.<id> (the device boards, GET /debug/boards: the GS-slot card's hand-written ones, then one per available device report of `devices`, id = the catalog id, `board.screen`, `board.fdc`: the report's fields as controls, nested objects and array elements as groups); the breakpoints aspect carries the groups (name, total, active, ids) | one notification per aspect |
| `type_input` | type (tokenized BASIC entry), tap/press/release (`key`: one name, or keys held together joined with `+`: `"w+o"`), combo (`keys`: a list), `set` (`keys`: the complete held-key state in one call - these held, every other injected key released, `[]` = none; an unknown name changes nothing), macro, `release_all`, status, `list_keys` | — |
| `joystick_input` | Kempston joystick: press / release / set (exact `state` byte or `buttons` list) / tap (hold N frames) / status (alias `get`; the text says whether `#1F` is decoded right now - `port_decoded`, `port_source` board / card - and whether the Kempston mouse is on its ports `#FADF` / `#FBDF` / `#FFDF`); forwards to `/joystick/*`. Without a built-in port the stick needs the card: `emulator_manage slots_plug slot=edge.1 card=kempston` | — |
| `controllers` | the machine's joystick connectors (`list`, `get`, `plug`, `unplug`, `options`, `targets`, `auto`, `input`; with `target`) and the host's game controllers (no target; [command-interface.md §15](../../emulator/design/control-interfaces/command-interface.md#15-game-controllers)): `devices` (the text names each device's role and layers, its battery (`unknown` when the OS says nothing), whether its light can be set, and a `notice:` line of what is missing and how to fix it), `context`, `profiles`, `profile`, `save`, `delete`, `apply`, `bindings`, `bind`, `unbind`, `scheme`, `haptics`, `rumble`, `output`, `light` (`device`, `color`: `#RRGGBB`, `r,g,b`, `off`), `match` (`path` or `signatures` / `file_sha256` / `file_set`, `machine`: the game profiles a program's signatures choose and how, the one chosen and `haptics_reason`; `context` adds the loaded program's signatures, `game_matches` and `haptics_reason` to its text); forwards to `/api/v1/emulator/{id}/controllers/*` and `/api/v1/controllers/{verb}` | — |
| `time_travel` | time-travel debugging: record, then seek / step / search backward through the recording; `.ttd` files, bookmarks, coverage index (`space` for the Sprinter's video / fast RAM); `memory_at` / `memory_diff` read any recorded memory at a past checkpoint without seeking (`memory_at` space `cpu`: Z80 addresses as the CPU saw them, with the banks; the answer names its moment in words), `memory_series` reads ranges over a frame range in one call, `screen_at` shows a past frame as an image — see [Time-travel debugging](#time-travel-debugging) | — |
| `rzx_playback` | RZX input recordings: `play` (`path`, `desync_mode`, conventions, `switch_model`: a recording for another model switches the machine, the answer's `emulator_id` is the new target), `stop`, `status` (frame, progress, desyncs), `seek` (`frame`: back through keyframes, forward by playing on) - [recipe](../../../.recipe/media/play-rzx.md) | — |
| `memory_access` | Every memory by name: `regions` (name, aliases, size, writable, ttd_region), `read` / `write` (`space`: `cpu` or a region name / alias - `sprinter.vram`, `neogs.ram`, `gs.ram`, `moonsound.wave`, `tsconf.cram`, `rtc.cmos`, `evo.flash` ...; `offset` (or its alias `address`), `length`, `hex`), `save` / `load` a region to / from a file (`path`) | — |
| `manage_symbols` | `load_labels`, list, resolve, `load_listing`, `listing_status`, `source_at`, `step_line`, `run_to_line` (sjasmplus `.lst` / `.sld`: page, column, macro line, `STALE` when memory differs from the build) | — |
| `signature_info` | media signatures ([command-interface.md §18](../../emulator/design/control-interfaces/command-interface.md#18-media-signatures)): `file` (`path`, `details`, `external`: the exact SHA-256, the tape content / TR-DOS file set / snapshot memory signature, `keys` for a game profile's `match.signatures`, the `file_set` tokens), `media` (the tapes and disks loaded, with `target`), `compare` (`path`, `with`: exact, content, fuzzy, memory or none); the text carries every signature; forwards to `/api/v1/signature`, `/api/v1/signature/compare`, `/api/v1/emulator/{id}/signature`. The profile a signature chooses: `controllers` action `match` | — |
| `debug_code` | disassemble (`before`: rows above the address first, `snap`: the address moved to its row start; the markup's data ranges as `db` rows: [disassembly window](../../emulator/design/debugger/disassembly-window.md)), assemble (two-pass, labels), `find_bytes`, `trace` (calltrace sessions), `porttrace` (`filter`: a preset name or `{include, exclude}` rules set before the capture, so only the accesses studied are recorded; the events are in the text); the [memory markup](../../inprogress/2026-11-05-software-metadata-profile/README.md) (what each byte is, by layer: bundle < runtime < analysis < profile < user): `markup` (`range` `8000-80FF` or `from` / `to`, `layer`, `limit`: the spans with kind, layer source, title, then the comments, in the text), `markup_layers` (the counts, the runtime feed), `mark` (`range`, `kind` code / data / text / sprite / ..., `title`, `cpu`), `unmark`, `markup_comment` (`address`, `text`), `markup_clear` (`layer`), `save_profile` (`profile`, `analysis` all or kinds, `confidence`, `keep`: into the game's software profile, unreal-qt only); forwards to `/markup*` | `trace`: per phase (start/run/stop/read) |
| `analyze_performance` | coverage_* (+gaps, `coverage_export`: SkoolKit code execution map), `frame_cost`, profiler suites, `profile_report`, `porttrace`, `vdac2_line_budget` / `vdac2_line_budget_set` (FT812 line metrics); `profiler` {profiler: opcode / memory / calltrace / porttrace / all, op: start / stop / pause / resume / clear / status}, `gs_trace`, `aylog`, `pchist`, `analyzers` {op, name}; `memory_counters` {space: cpu / phys / ram / ram5, start, length / end, addresses, view: top / sparse / dense, kinds, min, limit} (per-address read / write / execute counters, each cell in the text), `memory_watch` {op: add / remove / clear / list, name, start + length or port + mask, callers, values}; `cpuprofile` {op: start / stop / reset / mark / status / report / frames / export, stack, beam, series, ring_kib, stream, reset, name, drop, since, top, sort, callers, last, format, path}: the [CPU time profile](../../emulator/analysis/cpu-profile.md) per routine found at run time (no map or labels), the text is the core answer's lines, forwards to `/cpuprofile/{op}`; `waits` {op: start / stop / clear / status / report, max_gap, sources, ports, top}: the [wait accounting](../../emulator/analysis/waits.md) (the CPU time in poll loops per status: FT812 registers, TS-Conf registers, the VDAC4 ESP link, ports; while on `frame_cost` adds wait / work), forwards to `/waits/{op}`; `displaylog` {op: start / stop / clear / status / report / list, capacity, hazards, last, which, event, frame, max, vertices}: the [display log](../../emulator/analysis/display-log.md) of the TS-Conf VDAC2 / VDAC4 card's FT812 (each display list swap asked for and applied, the Z80 PC of a host request, how many FT812 frames each list was shown; `list`: the shown list walked, each vertex's final position, or the kept list of an event / FT812 frame), forwards to `/displaylog/{op}`; `section_timer` {op: start / stop / clear / status, sections, break_if, extra, recursive, frame_t, capacity, offset, limit}: the [section timer](../../emulator/design/control-interfaces/command-interface.md#55c-section-timer) (code sections between markers at full speed, net of interrupts, a pause at a slow pass; status = the table per section), forwards to `/section-timer` | `profile_report` + `porttrace`: per phase |
| `analysis` | the [analysis layers](../../emulator/analysis/analysis-layers.md): `start` (`level` facts / counters, `mode` z80 / physical: memory tracking with the per-byte L0 access facts, a fresh session), `stop` (the facts stay readable; also the recording `record` started), `status`, `build` (L1: capture the TTD recording `start` with `record` true made, replay it on a muted analysis instance, build routines / CFG / call graph / loops / patterns / data flow / branches; `frames`, `from_frame` / `from_tinframe` / `to_frame` for a window, one stage ([stages and windows](../../emulator/analysis/analysis-layers.md#stages-and-windows)), `path` for the L1 JSON, `sessions` (an array: `current` and `time_travel` `dump` files) for one L1 over several recordings and `ignore_readers` (Z80 ranges of a depacker whose data reads are left out), see [several sessions](../../emulator/analysis/analysis-layers.md#several-sessions), `wait` ms, default 20000: a job with its state, topics `analysis.progress` / `analysis.ready`), `cancel`, `explain` (with an L1 build the routine's fact sheet, at most 1 KB with 24 disassembly lines; `what` routine / byte / auto; `address`: `$80BC`, `0x80BC`, decimal, a label; `page` in physical mode: how a byte was accessed - opcode / operand fetch, data / stack read and write, block, written while code - the last reader and writer, the frames, the values written, the counters), `query` (L2: the detectors' claims; `kind` all / conflicts / a region kind, `range` `8000-83FF`, `limit`), `export` (the L2 draft: `format` ctl / skool / fields / geometry / layout / symbols / map, `path` to write a file, else the file in the text up to 16 KB and in `content`; `ranges` `5900-59FF,8000-FFFF`, `width` DEFB bytes), `gallery` (the L2 graphics - fonts, sprites, tiles, screens and back buffers, level maps - with their geometry; `kind` filters, `limit`; with `address` the region there drawn as a PNG, `scale` 1-8, sent as an MCP image content block so the model sees it, `path` writes the file instead), `findings` (L3: the register, every claim / conflict / candidate bug / unnamed hot routine / unknown area with a status and evidence, ids `F1..`; `kind`, `status`, `range`, `limit`, `format` table / markdown (zx-reaper `re/findings.md`) / jsonl, `path`; `op` add a note), `review` (the queue of findings that need a decision, capped at 40: `op` next with a fact sheet under 1 KB, list (`reason` one of bug / conflict / unnamed-hot / low-confidence / unknown / entry / name, `offset`), show, resolve `id` with `verdict` ok / wrong / skip, `label`, `title`, `comment` that the draft export carries, `kind` (the draft makes the range code / text / data / sprite / ...), `experiment`; entry candidates (`entry`): ok splits the code entry; naming batches `N1..` (`name`, up to 10 draft labels with a 2 KB sheet) resolve with `names` {"$8068": "WillyY", ...}), `experiment` (`spec` an object or an array: pokes, registers, keys / joystick, N frames, checks; on muted clones from the recording, the source untouched; `finding` marks it observed / refuted; a spec's `keep_branch` or `keep_branches` observed / all replays it as a TTD branch of this instance under `run`, its memory checks read back: `branch.reproduced`), `cover` (directed coverage: one-sided branches flipped by a held byte or key, `budget`, `per_branch`, `frames`; flips are findings and draft notes), `trace` (the CPU access trace of a window of the recording, `from_frame` / `from_tinframe` .. `to_frame` / `to_tinframe`, default one frame, at most 3000: every instruction with its registers and every fetch, read, write and port access with its T-state, and the start memory, written to `path` for scripts; `max_cycles` caps it; [access trace](../../emulator/analysis/analysis-layers.md#access-trace)); the workflow: [.recipe/analysis/reverse-engineering.md](../../../.recipe/analysis/reverse-engineering.md); the text is the core answer's lines (the CLI's); forwards to `/analysis/*`. The calls are counted per action in `host.clients.mcp.tools` | — |
| `bus_analyzer` | peripheral bus analyzer ([recipe](../../../.recipe/analysis/bus-analyzer.md)): `list` (buses `zc.spi`, `next.spi`, `divmmc.spi`, `neogs.*`, ATA `ide0` / `ide1`, their devices, trace / checks state), `enable` / `disable` / `clear` (`bus`, default all; `checks`, `capacity`, `protocol_only`), `events` (`kinds`, `slot`, `since`, `from`, `to`, `limit`: one line per chip select / byte / early access / SD command with R1 / block / ATA register, command, data word, with frame, T, PC, source), `findings` (`rules`: early_access, select_mid_byte, deselect_mid_command, command_while_busy, command_drops_answer, crc_error, dma_collision, ata_data_without_drq, ata_command_drops_data, ata_write_while_busy, dma_register_while_busy, with PC and meaning), `sd_timing` (`profile` ideal / realistic / slow, `seed`, `slot`), `export` (`format` vcd / jsonl, `path`) | — |
| `device_history` | device histories by registry id ([doc](../../emulator/design/debugger/device-history.md)): `list`, `read` (`device`, `last`: the stats line and one line per record; `since`: a cursor, the first `last` records after it, each line with its `seq`, and a line `next_since N, missed M[, restarted]`), `config` (`mode` off / ring / capture, `limit`, `stream` a JSON Lines file, `stream_limit`, `filter` which records are recorded at all: `"side=host out=true"`), `clear`, `pause` / `resume` (hold: nothing recorded, the records kept) | — |
| `jobs` | <a id="jobs"></a>the long verbs as [jobs](../../emulator/design/control-interfaces/jobs.md) (PLAN #122 S2): `time_travel` `dump` / `load` / `probe_frames` / `memory_series` / `journal_build` / `export_clip` / `find_last` / `reverse_continue` (a search over a long window: its job shows frames done of the window and hits so far) and `analysis` `build` / `trace` / `experiment` / `cover` take `async: true` and answer the job id at once (the text: `Job 12 (ttd.dump: ...) queued on <id>. Its end: ...`); `jobs` action `wait` (`job`, `wait_ms` default 30000, at most 60000: a server long-poll, answered when the job ends; still running: wait again) answers the state and the result in the text (`job 12 ttd.dump on <id> (...): done in 41 ms` and the verb's lines); `status` (`result` false leaves it out), `list` (`target`: one instance, else all; `state` active / finished / all, `limit`), `cancel` (queued: never runs; running: `probe_frames`, `memory_series`, `journal_build`, `find_last`, `reverse_continue`, analysis `build` stop early with what they got, the others refuse), `start` (`domain` ttd / analysis, `verb`, `options`: any long verb, `find-event`, `replay-check` and `branch-create` included); forwards to `/api/v1/jobs` | — |
| `actions` | the host actions of the core registry ([command-interface.md §16](../../emulator/design/control-interfaces/command-interface.md#16-host-actions)): `list` (each id with kind, scope, and whether it can run now or why not), `run` (`id`, `value`: omitted = a press, `false` = a release, steps or `{delta, rate}` for a delta, 0..1 for a level, a string for text; `params`: `ttd.seek_by` `unit`, `min`, `max`, `rate_lo`, `rate_hi`); the text names a seek's frames and marks and a step-by's steps; `context` (the instance's surface context, `GET /api/v1/surfaces/context`); the surface verbs ([command-interface.md §16.1](../../emulator/design/control-interfaces/command-interface.md#161-surface-targets-readouts-activity)): `views` (the windows in focus order, the followed instance), `target` (`session`), `sessions`, `pin` (`session`, `pin`: follow, view:<id>, instance:<id>), `readouts` (`names`, `target`), `activity` (`since`, `limit`), `view_add` / `view_update` / `view_remove`, `session_open` / `session_close` (`/api/v1/surfaces/...`); forwards to `/api/v1/controllers/actions` | — |
| `streamdeck` | the Stream Deck daemon as unreal-qt supervises it ([command-interface.md §16.2](../../emulator/design/control-interfaces/command-interface.md#162-the-stream-deck-daemon)): `status` (default: state, pid, decks, viewers, pairing), `start`, `stop`, `restart`, `settings` (`mode` off / deck / always, `activity` off / flash / line, `api_port`, `viewers_port`, `binary`), `pairing`, `pair` (the user approves it at the GUI: an agent cannot), `pair_cancel`, `revoke` (`id`), `brightness` (`deck`, `value`), `udev`; forwards to `/api/v1/streamdeck/...` | — |
| `gui_<interface>`, `gui_list`, `gui_state` | the GUI control plane's methods when the program has the plane ([command-interface.md §16.4](../../emulator/design/control-interfaces/command-interface.md#164-the-gui-control-planes-methods)): one tool per interface of its catalogue (`gui_memory`, `gui_disassembly`, `gui_debugger`, `gui_screen`, `gui_tilegrid`, `gui_window`, `gui_unrealqt`), `action` the command, `target` the node, the command's parameters beside them; `gui_list` (every GUI program on the machine, its windows and views), `gui_state` (`target`). A refusal is an error with the plane's code in `structuredContent`. None headless. Forwards to `/api/v1/gui/...` | — |
| `audio_mixer` | the sound mixer and settings ([mixer channels](../../emulator/design/audio/mixer-channels-and-settings.md)): `get` (default: the rows; with `source` a row and its channels), `source` (one row or channel), `set` (`source` a row or channel `ay1.a`; `muted`, `solo`, `volume`, `gain_db`), `mute` / `unmute` (`muted` of `source`, default the master), `levels` (every row's and channel's peak, active, mute, solo), `settings`, `set_setting` (`name`: `ay_stereo`, `ay_chip`, `ay_voicing`, `ay_room`, `ay_punch`, `beeper_punch`, `fm_trim_db`, `neogs_stereo`, `covox_dc_removal`, `fir_filter`, `audio_rate`; `value`); forwards to `/audio/mixer`, `/audio/levels`, `/settings` | — |
| `vdac4_state` | the TS-Conf VDAC4 board ([design §10.2](../../inprogress/2026-11-15-tsconf-vdac4/design.md#102-automation-planes)): `log` (ESP log lines with `response_format: "json"`, default 50, at most 256). The text: Tang personality, ESP phase / boots / errors, the app (name, version, running, error), link counters, audio (rates, queue, underruns) and the last 10 log lines; a machine without the board is an error with the reason; forwards to `GET /vdac4/state` | — |
| `vdac4_esp_memory` | the VDAC4 ESP32's memory: `address` (required, 32-bit, decimal or 0x hex), `size` (default 16, at most 4096), `app` (the address is one of the running app's ELF image, as a haptic probe `cpu: esp` takes it). The text is a hex dump, 16 bytes a line; with `response_format: "json"` {address, size, app, hex} |
| `gs_analysis` | the General Sound card CPU coverage and heat map (`mcp-gsanalysis.cpp`; classic GS, NeoGS, `cpu: ms` the ZX-MultiSound's GS): `action` status / on / off / reset / release - POST `/control/audio/gs/analysis` (`decay`); coverage - GET `/state/audio/gs/coverage` (`space`, `page`, `ranges`, `raw`: the code / data log per physical page, the firmware's handlers executed, the reads of never-written RAM with PC); heatmap - GET `/state/audio/gs/heatmap` (`channels`, `recent` default dac, `frames`, `cells`, `format` default none here). Off by default, free while off. The text is the report's |
| `media` | every media slot: list, insert (a file or a folder; `slot:"auto"`), swap, eject, save, export (another format by the path's extension: a disk as trd / scl / udi / fdi / dsk / td0 / mgt / img / hfe / scp, the tape as tap / tzx), discard, rescan, create (`format` `trdos` / `plus3` / `unformatted`, `size` for a card), protect ([media.md](../media.md)); `recent` / `recent_clear` (`kind`): the files opened lately ([media.md → Recent files](../media.md#recent-files); open one with `actions` `run` `media.open_recent`) | — |
| `capture_media` | screenshot (PNG default / GIF; `area` `full` = whole frame with border, default, or `screen` = the working picture; `source` `presented` default, `live` = the frame as drawn now, or `window` = the picture as the unreal-qt window draws it (its shape, CRT shader, HUD; GUI only, `area=full`; adds `window`: viewport, picture, device pixel ratio, backend; 409 `no-window` without the GUI); the answer names the frame geometry and the rectangle cut), `screen_digest`, video recording (GIF native, `every_nth:"auto"` quantum sampling; `preset`, `container`, `record_mode` single / multi / audio; `record_presets` lists the core's presets), `audio_capture` (RMS/peak/dominant-Hz, WAV), `temporal_status` / `temporal_set` (ZX DLSS de-flicker: `algorithm` name or `"off"`; one-line summary of the algorithm and the video / audio delay it causes, e.g. "ZX DLSS mod-tpgwafsd active, video +7 frames (143 ms), audio +5, 4.8 ms/frame, late 0, restarts 0"), `window_display` / `window_display_set` (the GUI window's display settings: GPU acceleration, CRT effects and profile, temporal blending, full screen, view (which part of the frame: full, screen, content), scale, toolbar / status bar, HUD with its theme and notices, on-screen keyboard and its picture, the ZX Next layers window; `display` = any of `gpu`, `crt`, `crt_profile` (a profile or `shader:<name>`), `blending`, `blending_frames`, `blending_weights`, `blending_decay`, `smooth_motion` (off / blend / interpolate), `effects_device` (gpu / cpu), `present_policy` (auto / vrr / vsync: how the native presenter shows the frames), `display_rate` (keep / match: the display under the window switched to the machine's rate while the emulator is active), `lip_sync_offset_ms` (-200..200, positive = the picture later), `fullscreen`, `view`, `scale`, `integer_scale`, `toolbar`, `status_bar`, `hud`, `hud_theme`, `hud_notices` {id: bool}, `osd_keyboard`, `osd_keyboard_picture`, `osd_keyboard_style` (photo / schematic / hybrid), `next_layers`, `next_layers_mode`, `next_layers_shown` {name: bool}; a summary, e.g. "window gpu on (available), crt basic, blending off (2 frames, equal), scale 2x, toolbar on, status bar on, hud off (theme dark_glass), keyboard off, next layers off", then a `present:` line (the presenter, the refresh, presents a refresh late, the lead, the timing error, frames off the beat pattern, the screen-to-sound offset, the clock in use, smooth motion in effect and its counters, the display rate switch's state), `crt_profiles:`, `hud_themes:`, `osd_keyboard_pictures:`, `osd_keyboard_styles:` and `hud_notices (off):` - the words the setters take (CRT off still names the chosen profile); 409 `no-window` headless), `window_crt_params` / `window_crt_params_set` (the active CRT profile's parameters via `/video/window/crt_params`; `crt_params` = {values, steps, reset}; the text lists each one with its value, range and step), `viewport` / `viewport_set` (the overscan frame's crop via `/video/viewport`; `viewport` = full, symmetric, standard, screen_only, next, prev), `window_record_start` / `_frames` / `_stop` / `_status` (the GUI window as drawn, the on-screen keyboard and the machine's sound, frame for frame at the machine's rate, via `/video/window/record*`; `filename`, `keyboard`, `codec`, `audio`, `scale`, `hardware, engine (native / ffmpeg), fit, picture_height`, `width` / `height`, `layout`, `transfer` (`picture` default / `nv12`: the frame at the file's size as NV12 for a GPU encoder); `window_record_frames {frames}` steps a paused machine; [recipe](../../../.recipe/media/window-recording.md)), `vdac2_capture_start` / `_stop` / `_status` (TS-Conf VDAC2 card: the FT812 bus to an .evr replay stream, `filename` = the file; [recipe](../../../.recipe/machines/tsconf-vdac2.md)) | bounded `every_nth` recordings: captured-frame counter (throttled to ~20 updates) |
| `search_api` | keyword search over the OpenAPI spec (scored), optional `auto_invoke` | — |
| `invoke_api` | direct WebAPI call with `{id}` target substitution; the text carries the answer: its `message` or `text`, else the body as compact JSON up to 4000 characters (`response_format: "json"` gives the whole body) | — |

The router pair (`search_api` / `invoke_api`) exposes the entire WebAPI —
28 endpoint groups, 212 paths — without minting a tool per endpoint. Agents
discover the surface via `search_api` and fall back to `invoke_api` when a
smart tool doesn't cover the use case.

## Time-travel debugging

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../../emulator/design/debugger/time-travel-debug/README.md)

Time-travel debugging (TTD) records the machine while it runs, so that
afterwards you can move backward through what happened: jump to any recorded
moment, step back one instruction, or ask "who last wrote to this address?".
The `time_travel` tool exposes the whole feature; each action is a thin
wrapper over one WebAPI route under `/api/v1/emulator/{id}/ttd/…`
([webapi-interface.md](../../emulator/design/control-interfaces/webapi-interface.md)
has the route reference, the
[TTD design](../../emulator/design/debugger/time-travel-debug/time-travel-debugging-tdd.md)
the internals).

### Terms

| Term | Meaning |
|:--|:--|
| frame | One video frame of emulated time (about 1/50 s). Frame numbers are the emulator's frame counter. |
| `tinframe` | T-states (CPU clock ticks) inside a frame. `frame 12 t=500` is a point in time. |
| checkpoint | A saved machine state taken at a frame boundary while recording. Moving through history restores the nearest checkpoint and replays forward from it. |
| session state | `idle` (not recording; history may or may not exist), `recording`, `detached` (the machine sits at a point in the recorded past and is paused). |
| marker | A replay barrier: something the recording cannot reproduce happened here (tape play/stop, a disk sector write, a memory edit made by a tool while recording). A reset writes no marker: it stops the recording instead (the `hardware_reset` kind is reserved and never written). Seek and backward searches stop at a marker and say so. |
| bookmark | Your own label on a point in time. Advisory only, never a barrier. |
| branch | Another future of the same past. A `resume` in the past keeps what was recorded after that point as a branch instead of dropping it; `status` names the active branch once there are branches. |
| write journal | A log of every memory write (off by default). Inside the spans it covers, `find_last` for a write answers at once; outside them the search replays one frame (same answer, a few ms). Switch it at any moment (`journal_on` / `journal_off`; each on-off span is a segment) or build it later for any span by replay (`journal_build`). |

### Actions

| Action | Arguments | What it does |
|:--|:--|:--|
| `status` | — | Session state, recorded frame range, checkpoint count, memory use |
| `start` | `journal`: `true` also records the write journal (default `false`); `black_box`: `true` records as the black box (the engine): the last `minutes` (default 5, 1..1440), turbo and host speed stay free | Begin recording |
| `journal_on` / `journal_off` | — | Switch the write journal at any moment, also while recording; the answer lists the spans it covers |
| `journal_build` | `from_frame` / `to_frame` (optional; default: the whole session) | Build the write journal by replaying those frames, about 2-4 ms per frame; not while recording |
| `journal_build_cancel` | — | Stop a write-journal build that runs |
| `stop` | — | Stop recording; history is kept and can be browsed |
| `invalidate` | `reason` (optional) | Drop all history |
| `position` | — | Current point and session end |
| `markers` | — | List the replay barriers |
| `seek` | `frame`, `tinframe` (default 0) | Move the machine to that point in the recording |
| `step_back_frame` / `step_forward_frame` | — | One frame back / forward |
| `step_back_instruction` / `step_forward_instruction` | — | One instruction back / forward |
| `reverse_step` | `count` (instructions) **or** `tstates` **or** `scanlines` | Step back several instructions, T-states or scanlines of the machine |
| `reverse_step_over` | - | Step back over: when the instruction before is a routine's return (RET / RETI / RETN), back past the whole routine to its CALL / RST (or the instruction an interrupt came after); otherwise one instruction back. The text says which, and how many instructions the routine had |
| `reverse_continue` | `pcs`: list of addresses; optional `phys_page` (0..255 or `rom`), `all`, `limit`, `before_frame`/`before_tin` or `before`, `from_frame` | Run backward until the CPU was about to execute one of them; `all: true` lists every hit newest first (frame, tinframe, PC, page) and leaves the machine where it is |
| `card_seek` | `cpu` (`gs`, `neogs`, `ms`, `multisound`), `instruction` | The sound card's CPU at that instruction count; the main CPU follows by replay and stands at its last completed instruction, the text says the T-states into the next ([TTD on a sound card's CPU](../../emulator/design/control-interfaces/command-interface.md#ttd-on-a-sound-cards-cpu)) |
| `card_step` | `cpu`, `count` (default 1; negative: back) | N card instructions forward or back |
| `card_step_over` / `card_step_out` | `cpu` | The card's step over / step out through the history, where a live card step would end; a card breakpoint ends it first; not ended in the history: the card at its end and the text says the next step runs live; at the end already: an error (`at_end`) |
| `card_run_to_cursor` | `cpu`, `addr` (the cursor), `max_frames` (default 1000) | The card's run to the cursor through the history: its next instruction at `addr` after its position, the text says "at the cursor"; a card breakpoint ends it first; not reached in the history or in `max_frames` frames: an error (`no_hit`), nothing moved; at the end already: an error (`at_end`, run it live with `control_execution`) |
| `card_reverse_step_over` | `cpu` (or `reverse_step_over` with `cpu`) | The card's step over back: one card instruction back, or past a whole card routine to its CALL / RST when that instruction is its return; the text names the routine's instructions |
| `card_reverse_continue` | `cpu`, `max_frames` (default 1000) | Back to the latest earlier hit of the card's breakpoints (`control_execution` `bp_add` with `cpu`); no hit or no breakpoints is an error that says so |
| `card_position` | `cpu` (optional) | Each card CPU's instruction count and PC, and where the main CPU stands at a card position |
| `find_last` | `addr` or `addr_from`/`addr_to`; `access` (`write` default, `read`, `execute`, `io`); optional `value`, `pc_from`/`pc_to`, `phys_page`, `space` (`ram` / `vram` / `cache`: the Sprinter's video or fast RAM by offset), `before_frame`/`before_tin` or `before`, `from_frame`, `all`, `changes_only`, `limit` | Latest matching access before the current point (or before `before_frame`); `all: true` lists them newest first; `changes_only: true` keeps only writes that changed the byte, each with the byte it replaced |
| `port_events` | `event` (`key`, `ear`, `ay-read`, `ay-write`, `ay-select`, `border`, `beeper`, `in`, `out`); optional `event_arg` (a key name or an AY register), `limit`, `newest`, `from_frame`/`to_frame`, `port`/`port_mask`, `value`/`value_mask`, `match`, `trigger`, `ay_register`, `file` (a saved `.ttd` searched without loading it), `context` | "When did the program ...": every matching IN/OUT with frame, tinframe, PC, port, value - from the port journals (also while a recording runs); each hit says what it did (`what`: "keyboard: half-row A-G, keys down: a", "AY: write mixer = #38 (...)", "FDC: command Read sector (#80)") and which device (`device`, `tags`); a keyboard read adds its half-rows and the keys seen down; `context` (default on, off while recording) adds the registers and the word at SP at the instruction, replayed |
| `resume` | `frame`/`tinframe` (optional, default: current point) | Continue recording live from that point; in the past it records on a **new branch** named by its time from the trunk start (`+00:01:25.150`, see `branch_list`) and the old future stays on the parent branch. Needs the machine positioned in history (`seek` or a step first); right after `stop` it fails |
| `dump` / `load` | `path`; dump: `lineage` | Save / load a `.ttd` session file (dump saves every branch; `lineage: true` only the active branch's lineage as one linear history); `load` also takes a recording's folder (or one of its `segment-NNNN.ttd` files), e.g. one a black box left when it restarted |
| `file_info` | `path` | Describe a `.ttd` file without loading it and without a target: frame range, checkpoints, sections and the recorded machine (model, ROM signature, devices, General Sound card, TurboSound slot device). Load needs that model and card |
| `export_clip` | `from_frame`, `to_frame`, `path`, optional `chunk` | Write frames from..to as a lossless clip into the directory `path` (final picture, plane B when `zxdlss` is on, frame meta) in one call; not while recording |
| `bookmark_add` / `bookmark_list` / `bookmark_delete` / `seek_bookmark` | `label`, optional `frame`/`tinframe`; add: `note`, `tags`, `watch` (`address[:length]`), `context` (default true); list: `tag` | Named points in time with the agent's note, tags and the moment's context (PC, instruction, registers, watched bytes) taken once at add |
| `bookmark_note` | `label`, `note` (+ `append`), `tags`, `add_tags`, `remove_tags`, `rename` | Edit a bookmark's note, tags or label |
| `bookmark_export` | `format` (`markdown` / `profile` / `json`), `tag`, `title`, `path` | The bookmarks written up in one call: a WALKTHROUGH section, a game profile's header comment or JSON; `path` also writes the file. Instead of a seek, registers, disassembly and memory reads per bookmark |
| `branch_list` | optional `scope` (`all` / `lineage`), `created_by`, `tag`, `name_prefix`, `pinned`, `run`, `min_length` / `max_length`, `created_after` / `created_before`, `limit` (default 1000), `offset` | The branches of the history: a resume in the past keeps the old future as a branch (`resume N`), the first history is `trunk` (id 0). The text names the active branch, gives one line per branch (`*` the active one, length, the frame it forked at, tags, pin, note) up to 20, says how many more, and the active lineage |
| `branch_info` | `branch` | One branch: its fork, creator, note, children, its ancestors from the trunk, its files (text capped at 20 lines) |
| `branch_create` | optional `frame`/`tinframe` (default: the current moment) or `branch` (fork on it, at `frame`/`tinframe` on it, default its end), `name`, `reason`, `note`, `tags`, `pinned`, `run`, `created_by` (default `mcp`), `media`; a probe: `run_frames` (at most 10000), `input` (`["frame:key[+key][:hold\|:down\|:up]", ...]`, frame from the branch start), `read` (`["addr[:len]", ...]`), `poke` (`["#8100=5", ...]`), `regs` (`["a=1", ...]`), `go_back`; input also takes `joy.<button>` and `frame:release_all` | An explicit branch that stays while empty. With `run_frames` it runs and records that many frames there pressing the keys, reads the bytes where it ended and with `go_back: true` returns where it was: one call per what-if probe instead of seek + resume + keys + run + reads. `media` `ask` answers which media changed after the fork; call again with `empty` or `keep` |
| `branch_switch` | `branch` (an id, a GUID or a name), optional `frame`/`tinframe` (default: its end) | Continue on that branch: it becomes the active one, the history shown is its lineage, a later `resume` continues it. Not while recording. Or `to` instead of `branch`: `previous` (the branch left last; again: further back), `next_sibling` / `prev_sibling` (the next / previous branch at the nearest fork, by creation) |
| `branch_update` | `branch`; `rename`, `note`, `tags` (replace), `add_tags`, `remove_tags`, `pinned`, `color` (0..31, the tag palette's index; -1 clears) | Rename, note, tag, pin or color a branch (a pinned one survives a delete without `force`); kept on disk at once |
| `branch_delete` | `branch`, optional `force` | Delete the branch and every branch forked from it; not the trunk or the active lineage; `force: true` deletes pinned ones. The text names what went |
| `branch_prune` | a filter (`run`, `created_by`, `tag`, `name_prefix`, `pinned`, `min_length` / `max_length`, `created_after` / `created_before`; at least one), optional `dry_run` (default true) | Delete the branches the filter selects (a run's probes), keeping the active lineage, pinned branches and those holding them, each with the reason; the text names what goes, the frames and the bytes freed (capped at 20 lines) |
| `coverage_probe` / `coverage_scan` / `coverage_summary` | `frame` or `from_frame`/`to_frame`, `kind`, `addr_from`/`addr_to`, `phys_page` (0..255 or `rom`), `limit`, `order` (`oldest` / `newest`), `ranges`, … | Which frames touched which addresses, without replaying; the scan's text lists the frames as runs, the cursor of a cut list, and says when the answer is not exact (no `phys_page`) |
| `timeline` | optional `from_frame`/`to_frame`, `min_phase_ms` (shortest phase, default 200), `ports`, `buckets` (adds an overview of `limit` buckets, default 20; `bucket_size`), `file` (a `.ttd` file or a recording's folder on the emulator's machine, read without loading it), `branch` (with `file`: the file's line, default its saved active one) | Start here on an unknown recording: the history cut into phases of the same activity (`tape`, `disk`, `input`, `net`, `sound`, `screen`, `burst`, `halt`, `paging`), each with its frames, facts, keys, devices (port traffic, media sectors, device memory regions, device state blobs) and busiest frame; the text lists every phase, the events and what is missing (`halt` after a session loaded from a file). Reads the session only, no replay; with `file` the text starts with the file, its model and branch, the answer is the one a load would give and the session is untouched |
| `cause_chain` | `addr` (+ `phys_page`) or `reg` (`A`, `HL`, `IX`, `SP`, `E'`...); optional `frame`/`tinframe` (default: the current position), `depth` (default 4, at most 16), `max_links` (32, at most 256), `max_frames` (50, at most 1000), `flags` (follow F) | Why does a byte or a register hold its value: one call instead of `find_last` + `disassemble` + `reverse_step` loops. The text is the chain, one line per link indented by depth: name = value, kind, frame+t, PC, instruction, its inputs; leaves are constants, port reads (port and device), return addresses, interrupt pushes, the initial memory, ROM; `[stop: ...]` says where a cut tree goes on. The machine stays where it was |
| `find_event` | `find` = `mem` (`addr` + `phys_page`, `cond` changed / increased / decreased / equals / becomes / differs / bit_set / bit_clear with `value` / `bit`, `size` 1 or 2, `exact`), `screen` (`cond` change with `min_changed` %, default 50, or cleared), `exec` (`addr`, `addr_to`), `port` (`dir`, `port`, `port_mask`, `value`, `value_mask`), `border` (`value`: a colour), `key` (`key`, `pressed`); `order` first / last, `from_frame`, `to_frame`, `limit` (1..100), `max_frames` | When did it happen: one call instead of `memory_at` frame by frame, `coverage_scan` + `seek` + `step_forward_instruction`, or a screen diff loop. The text is one line per hit - `f<frame>+<t>`, PC, the instruction, before -> after, why - and a summary (window, frames scanned and replayed, ms, `more from frame N`). Frames come from the stored history; only hit frames are replayed. The machine stays where it was |
| `explain_frame` | optional `frame` (default: the current position's), `sections` (comma list of `time`, `routines`, `interrupt`, `paging`, `ports`, `memory`, `screen`, `input`, `markers`; default all), `limit` (per list, default 8, at most 100) | What did this frame do: one call instead of `seek` + `memory_diff` + `find_last` per range + `port_events` + `step_instruction` loops. The text is one block per section: the time split (ISR / HALT / code), the routines by inclusive time with calls, own T and first caller, the interrupt (mode, vector, entry, back to), bank switches, ports per device with values and keys down, memory changed per range (screen, stack, RAM page + address, `device`) with its writers, the screen share and border colours, input, markers. One replay of the frame; the machine stays where it was |
| `inputs` | optional `from_frame`, `to_frame` (default: the whole history), `branch` (id or name; default the active one), `input_kinds` (comma list of the journal's kinds: `key`, `joystick`, `mouse-buttons`, `next-pad`, ...), `limit` (default 1000) | What was pressed when: the holds as `device control  press .. release` (or `(held)`) and the events with the controls each pressed and released, paired over the whole lineage. Reads while recording; the machine stays |
| `activity` | optional `from_frame`, `to_frame` (default: the whole history), `columns` (default 200), `rows` (cpu bands, default 32), `page_rows` (ram bands per page, default 8), `space` (`cpu` or `ram`; omitted: cpu when the frames carry the CPU's mapping, else ram), `activity_kinds` (`executed,written,read`) | Memory activity as an address x time grid from the coverage index: the text names the busiest bands per kind and the frames they were active in; the grid (per row the distinct addresses per column) in the structured content. Reads the index only |
| `watches` | `watch_op` (`list` default, `add`, `update`, `remove`, `move`, `set`, `clear`), `name`, `addr` (a Z80 address, or the offset in a memory), `space` (`cpu` default, or a memory's name: `ram7` names the page too), `watch_page`, `size` (1 or 2), `watch_signed`, `watch_format` (`dec`, `hex`, `bin`), `watch_view` (`values`, `graph`), `rename` (update: the new name), `position` (add / move: 0 is the first), `watches` (set: the whole list as objects) | The session's watch list (at most 16 memory variables in their order), the one TTD Studio draws as watch tracks: kept with the recording (appended at each edit, saved by `ttd dump`, read back by `ttd load`), so a list an agent sets shows in the studio and the other way round. Every answer is the list, each entry with its `memory_series` range, and its revision; read the values with `memory_series` (`changes_only`) over those ranges |
| `diff` | `from_frame` (+ `from_tinframe`), optional `to_frame` (+ `to_tinframe`; default: the current position), `sections` (comma list of `cpu`, `paging`, `memory`, `screen`, `devices`, `between`; default all), `limit` (per list, default 16, at most 200), `writers` (default true) | What differs between two moments: one call instead of `seek` + `inspect_state` registers / paging / audio_ay at each moment, `memory_diff` (frame starts only), `memory_at` at both and `find_last` + `disassemble` per range, and a seek back. The text: the moments taken (a T inside a frame is the first instruction boundary at or after it), the registers, latches and 8K slots that differ, the memory ranges (screen pixels, attributes, RAM page + Z80 address) with short ranges' bytes and the last CPU write, the screen and border, the devices whose state differs with the fields that changed in each (`ay0.R8 #00->#0F`; `@N` byte ranges where a device names no fields; free-running counters such as the AY's tone phases listed apart, `only counters` when nothing else moved, such devices last), the frames, T, keys and markers in between. Two silent seeks; the machine stays where it was |
| `memory_at` | `space` (`ram`, `ramN`, `cpu`, a memory's name), `frame` (+ `tinframe`), `offset`, `length` | The bytes of a memory at a past checkpoint, without seeking. The text names the moment (E4): "the start of frame F, before its first instruction" (with where the CPU stood, `at_tinframe`), inside the frame at `tinframe`, or the machine now (space `cpu` without `frame`) |
| `memory_series` | `memory_ranges` (`"[space:]offset:length, ..."` or a list of such strings or of `{space, address \| offset, page, length}`; space `cpu` when absent; at most 16, 65536 bytes per frame), optional `from_frame` / `to_frame` / `step` (default: the whole history, every frame) or `frames` (ascending), `changes_only`, `data_format` (`hex`, default here, / `base64` / `values`), `limit` (rows, default 1000), `max_bytes` | One call instead of a `memory_at` loop: the ranges at the start of every frame asked, in one walk of the checkpoints; each row equals `memory_at` there. The text is one line per row (`frame F: <bytes per range>`, `changed [i]` with `changes_only`), the first 200 rows and 64 hex digits per range (the rest with `response_format: "json"`); past `limit` / `max_bytes`: `[TRUNCATED] ... go on with from_frame=N`. The machine stays where it was |
| `screen_at` | `frame`, optional `which` (`shown`, default: the frame's final picture; `normal` / `shadow`: RAM page 5 / 7 at the frame's end), `screen_format` (`png`, default, as an image block; `bitmap` / `attributes` / `raw` bytes), `area` (`full` / `screen`) | A past frame without seeking: the picture as an MCP image block (or the screen's bytes), and in the text the screen shown at the frame's start and end, whether it flipped during the frame and at which T, the border. The last recorded frame has not ended: refused. The machine stays where it was |

Addresses may be integers or strings such as `"0x5800"`. Everything that moves
through history (`seek`, the step actions, `reverse_*`, `find_last`) needs a
stopped session: while recording the call fails with HTTP 409 and the tool
tells you to call `stop` first. `find_last` reports where the access happened;
`seek` to the reported `frame`/`tinframe` to inspect the machine there.
`find_last` and `reverse_continue` also name the part of history they searched
(`Searched frame A .. frame B.`): a marker (tape, disk write, edit) can cut a
search short, and the span shows it. `status` says what the write journal
covers: `write journal off (covers 1 span(s): frames 1200..1501; write
searches outside replay)`, `covers the whole session` or `covers nothing`.

### Session rules

- **Recording runs at real speed.** While a session records (and while the
  machine sits in the past), the host speed control is held at 1x and 2x-16x
  is refused, turbo mode is off and cannot be switched on. Fast tape, turbo
  tape and fast disk loading are also off, both while recording and while a
  stopped or loaded session is replayed. The previous settings come back when
  the session returns to `idle`. The emulated machine's own hardware turbo
  (ATM, Scorpion) is not affected. Feature lists show a held feature as off,
  and switching it on answers HTTP 409.
- **These wipe the history:** loading a snapshot, tape or disk (or creating a
  disk), reloading the ROM, changing the speed on a stopped session that still
  holds history, and `invalidate`. Load your software *before* `start`.
- **A media change while recording is an event of the recording.** A tape,
  disk or other medium inserted, ejected or created while a recording runs
  lands at the next frame boundary and the recording goes on; seeking back to
  before that frame shows the slot empty.
- **Reset keeps the history.** A reset (including a disk autostart) stops the
  recording; the recorded history stays browsable.
- **The ZX-Evo SD card is recorded.** Using it while recording no longer
  ends the session.
- **`load`** only restores into a machine of the model the session was
  recorded on (the error names both models). After a load the session is
  `idle`: `seek` to position the machine inside it. The path is resolved by
  the emulator process.

### Worked example: who overwrote the screen attribute?

A game's top-left attribute cell (`0x5800`) turns red and you want the code
that did it.

```jsonc
// 1. Load first (a load after start would wipe the recording), then record
{"name": "load_software",     "arguments": {"path": "/games/game.sna"}}
{"name": "time_travel",       "arguments": {"action": "start"}}
{"name": "control_execution", "arguments": {"action": "run_frames", "frames": 500}}
{"name": "time_travel",       "arguments": {"action": "stop"}}
// -> "TTD recording stopped on emu-1; history kept (state idle) - seek/step/find_last are available now"

// 2. Ask for the last write to 0x5800
{"name": "time_travel", "arguments": {"action": "find_last", "addr": "0x5800", "access": "write"}}
// -> "Last write at frame 431 t=20112 by PC 0x8F3A, value 16, RAM page 5. Searched frame 431 t=20112 .. frame 480. Seek to that frame/tinframe ..."

// 3. Go there and look at the code
{"name": "time_travel",   "arguments": {"action": "seek", "frame": 431, "tinframe": 20112}}
{"name": "inspect_state", "arguments": {"aspects": ["registers", "disasm", "ttd"]}}
```

Narrow a noisy search with `value` (only writes of that byte), `pc_from` /
`pc_to` (only code in that range) or `phys_page` (only that RAM bank on a
128K+ machine). On the Sprinter, `space: "vram"` or `"cache"` searches its
video RAM or fast RAM, `addr` then an offset in it.

### Worked example: when was this routine last entered?

```jsonc
{"name": "time_travel", "arguments": {"action": "reverse_continue", "pcs": ["0xBF00", "0xBF40"]}}
// -> "Hit PC 0xBF00 at frame 212 t=31000"
{"name": "time_travel", "arguments": {"action": "step_back_instruction"}}   // the caller's last instruction
{"name": "time_travel", "arguments": {"action": "resume"}}                  // continue live from here (later history dropped)
```

If the answer is `"... blocked by marker tape_control 'play' at frame 180"`,
the search reached a point the recording cannot replay across; everything
before the marker is out of reach for that search.

### Worked example: keep a session for later

```jsonc
{"name": "time_travel", "arguments": {"action": "bookmark_add", "label": "depacker done"}}
{"name": "time_travel", "arguments": {"action": "dump", "path": "/tmp/game.ttd"}}
// later, on a machine of the same model:
{"name": "time_travel", "arguments": {"action": "load", "path": "/tmp/game.ttd"}}
{"name": "time_travel", "arguments": {"action": "seek_bookmark", "label": "depacker done"}}
```

## Resources

| URI | Content |
|:--|:--|
| `unreal://keyboard-layout` | ZX Spectrum key names for `type_input` |
| `unreal://basic-reference` | BASIC tokens/commands cheat sheet |
| `unreal://z80-isa` | Z80 instruction set reference (markdown) |
| `unreal://trdos-commands` | TR-DOS command reference |
| `unreal://memory-map` | 48K/128K memory map |
| `unreal://machine/profi` | Profi 1024: ROM pages, ports, hi-res mode, limitations |
| `unreal://emulator-state` | live instance overview (dynamic — fetched per read) |

## Protocol details

### initialize negotiation

```json
→ {"jsonrpc":"2.0","id":1,"method":"initialize",
   "params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"curl","version":"0"}}}
← {"jsonrpc":"2.0","id":1,"result":{
     "protocolVersion":"2025-06-18",
     "capabilities":{"tools":{"listChanged":false},"resources":{"subscribe":false,"listChanged":false}},
     "serverInfo":{"name":"unreal-ng","version":"1.0.0"},
     "instructions":"…agent-facing briefing…"}}
```

The server echoes the client's `protocolVersion` when supported (`2025-06-18`, `2025-03-26`, `2024-11-05`),
otherwise answers with `2025-06-18`. `notifications/initialized` completes the
handshake (acknowledged with `202` + empty body, like every notification). Later requests may carry
`MCP-Protocol-Version: <revision>` (2025-06-18 clients do): an unsupported revision is refused with HTTP 400 and a
JSON-RPC `-32600` naming the supported ones; without the header the request is served as `2025-03-26`. A request
with an `Origin` header that is not this machine (`http(s)://localhost`, `127.0.0.1`, `[::1]`, any port) is refused
with HTTP 403 (DNS rebinding from a web page); the stdio bridge, curl and scripts send no `Origin` and pass.

### Progress streaming

A client opts in per call by sending a `progressToken` (any string or number)
inside `_meta`:

```json
→ {"jsonrpc":"2.0","id":2,"method":"tools/call",
   "params":{"name":"inspect_state","arguments":{"aspects":["registers","disasm","screen_ocr"]},
             "_meta":{"progressToken":42}}}
```

- Over **HTTP with `Accept: text/event-stream`**, the answer becomes an SSE
  stream: one `event: message` frame per `notifications/progress` (params echo
  the token, `progress` increases monotonically, `total`/`message` describe
  the step), the final frame carries the JSON-RPC response, then the stream
  closes.
- Over the **stdio bridge**, each progress notification and the final response
  arrive as separate stdout lines — stdio clients get progress for free.
- Without a token (or over plain JSON HTTP) progress is silently dropped —
  never a protocol violation.

### Statelessness

No `Mcp-Session-Id` is ever issued or required. Consequences: any number of
clients may share the server; requests may be retried; load-balancing is
trivial; `DELETE /mcp` (session termination in the spec) is `405`. State that
*matters* (emulator instances, breakpoints, recordings) lives in the
emulator, addressed by `target`.

### Error model

| Situation | Result |
|:--|:--|
| Tool ran, work failed | tool result with `isError: true` + remediation hint (e.g. "Already recording — stop it first (record_stop)") — never a JSON-RPC error |
| Unknown `action` (or aspect) of a tool | tool `isError` result naming the nearest valid one and every valid one: "Unknown action 'slots_plugg'. Did you mean 'slots_plug'? Valid actions: create, switch_model, ..." (`UnknownValueText` in `mcp-tool-utils.h`; the list is the one the schema `enum` is built from) |
| Unknown tool | `-32602` Invalid params |
| Unknown method | `-32601` Method not found (`resources/subscribe` etc.) |
| Batch array | `-32600` (batching removed in `2025-03-26`) |
| Malformed JSON body | HTTP `400` + `-32700` |
| WebAPI unreachable | tool `isError` result: "WebAPI unreachable — is the emulator running with WebAPI enabled (port 8090)?" |
| Bridge cannot connect | `{"error":{"code":-32603,"message":"bridge: cannot reach <url> (…)"}}` on stdout, bridge keeps running |

## Comparison with xspeccy-mcp

| Aspect | xspeccy-mcp | unreal-ng (this server) |
|:--|:--|:--|
| Transport | stdio only | Streamable HTTP :8092 (JSON/SSE) + stdio bridge |
| Backend | direct core calls | loopback WebAPI — shared handlers, identical information |
| Tool count | 48 flat tools | 11 smart tools + schema-driven router |
| Context cost | ~4k tokens | ~1.6k tokens |
| Progress | — | `notifications/progress` per real work unit (SSE or stdio lines) |
| Resources | — | 6 (keyboard/BASIC/Z80/TR-DOS/memory map/state) |
| Sessions | per-process | stateless — share one server between clients |

## Security

- The MCP listener binds all interfaces (`0.0.0.0:8092`) with **no
  authentication** — the trust boundary is the network itself. This matches
  the WebAPI (:8090) and CLI (:8765) listeners. Run on a trusted machine or
  behind a firewall; anyone who can reach the port can control the emulator
  and read/write emulator memory.
- There is no path traversal or file access through MCP beyond what WebAPI
  itself exposes (load files the emulator process can already read, write
  recordings to the scratch dir).
- The bridge adds no surface of its own: it only connects to
  `http://127.0.0.1:8092/mcp` (or `--url`/`UNREAL_MCP_URL`).

## Quick test

```bash
# JSON round-trip
curl -s -X POST http://localhost:8092/mcp \
  -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}' | jq '.result.tools | length'
# → 11

# SSE progress stream
curl -N -s -X POST http://localhost:8092/mcp \
  -H 'Content-Type: application/json' -H 'Accept: text/event-stream' \
  -d '{"jsonrpc":"2.0","id":2,"method":"tools/call",
       "params":{"name":"inspect_state","arguments":{"aspects":["registers","screen_ocr"]},
                  "_meta":{"progressToken":1}}}'

# stdio bridge
echo '{"jsonrpc":"2.0","id":1,"method":"ping"}' | ./cmake-build-release/bin/unreal-mcp-bridge
```

The emulator application must be running (it serves `/mcp`; a busy :8092
disables MCP for that instance with a console warning — the app keeps
running).

## Testing

Unit tests (drogon-free, `FakeApiCaller`-driven) run in `core-tests`:

```bash
ninja -C cmake-build-release && cmake-build-release/bin/core-tests \
  --gtest_filter='McpSse_Test.*:McpDispatcher_*:McpRouter_Test.*:McpTools_Test.*'
```

- `McpSse_Test` — SSE frame encoding, progress notification shape
- `McpDispatcher_Test` / `McpDispatcher_Progress_Test` — JSON-RPC routing,
  notification ordering, progressToken plumbing
- `McpTools_Test` — action→endpoint mapping + progress sequences
- `McpRouter_Test` — OpenAPI search/invoke against a scripted spec

End-to-end: `scripts/mcp-smoke-test.sh` (HTTP + bridge + SSE round-trips
against a running emulator).
