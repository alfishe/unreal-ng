# Recipe: Choosing and Using a Transport (WebAPI vs MCP)

The emulator exposes the same capabilities through two front doors. **Parity
rule:** every automation module serves identical information from the same
source handlers — pick whichever is closest to your caller, the data is the
same.

## Transport policy — MCP first

**MCP is the preferred transport for every recipe in this library.** Each
recipe carries a `MCP (preferred)` section and a `WebAPI` section plus a
short note at the top explaining when to use which. Reach for WebAPI only
when:

1. **A host-side Python tool drives the step** — `tools/diskinfo`,
   `tools/diskconverter`, `tools/porttrace/porttrace_capture.py` speak plain
   HTTP; pipelines that embed them stay on WebAPI.
2. **MCP is unavailable or faulty** — bridge not running (`unreal-mcp-bridge`
   absent), `:8092` busy (a busy port disables MCP for that instance with a
   console warning), or a tool answers `isError` with "WebAPI unreachable".
   Triage: `curl -s -X POST http://localhost:8092/mcp -d
   '{"jsonrpc":"2.0","id":1,"method":"tools/list"}'` — no tool list ⇒
   fall back to WebAPI and keep going.

Even on the MCP path, endpoints without a smart tool go through the
`search_api` / `invoke_api` router — never hand-rolled HTTP from the agent.

| | WebAPI | MCP |
|:--|:--|:--|
| Address | `http://localhost:8090/api/v1/...` | `POST http://localhost:8092/mcp` (also on :8090) |
| Style | REST verbs, one endpoint per operation | 14 smart tools + schema-driven router (`search_api` / `invoke_api`) |
| Best for | scripts, CI, curl/jq one-liners, full WebAPI surface | LLM agents, IDEs, intent-level calls, local-file upload |
| Auth | none | none |
| Sessions | none (state lives in emulator instances) | none (no `Mcp-Session-Id`, fully stateless) |
| Run control | `POST .../control/session`, its id in `X-Unreal-Session`; without one a change opens an implicit session (15 s lease) | `control_execution take_control` / `release_control`; without it the same implicit session, the MCP server's own |

**Both planes on one emulator** (a host script over the WebAPI and an agent over MCP): one session holds run
control, and another client's change is refused `held_by_other`; its `message` and `holder` (`implicit`,
`lease_seconds_left`) say who holds it and what to do. Take control explicitly once, on the MCP side
(`take_control`; the MCP server cannot adopt a script's id): that takes over the script's implicit session. Then
send its id (in the take's reply) from the script as `X-Unreal-Session`. `DELETE .../control/session` without the header ends a client's own
implicit session; `GET .../control/session` shows its id (`session`) only to that client.

## WebAPI idioms

```bash
BASE="http://localhost:8090/api/v1"

# GET with query params
curl -s "$BASE/emulator/$EMU_ID/registers" | jq '.registers'

# POST with JSON body
curl -s -X POST "$BASE/emulator/$EMU_ID/tape/play" \
     -H 'Content-Type: application/json' -d '{}' | jq .

# PUT for settings/features
curl -s -X PUT "$BASE/emulator/$EMU_ID/feature/porttrace" \
     -H 'Content-Type: application/json' -d '{"enabled": true}' | jq .
```

Error envelope (same everywhere):

```json
{ "error": "Conflict", "message": "This action is not allowed while TTD is recording. Stop the recording first." }
```

HTTP codes carry meaning: `400` bad body/state, `404` unknown instance,
`409` lifecycle conflict (buffer reconfig while capturing), `501`
build lacks the subsystem.

Interactive endpoint browser: `http://localhost:8090/api/v1/openapi.json`
(generated from the live build — the source of truth when a
recipe and the binary disagree).

## MCP idioms

Raw JSON-RPC 2.0 against `POST /mcp`:

```bash
MCP=http://localhost:8092/mcp

# Tool call — the pattern every MCP recipe uses
curl -s -X POST $MCP -H 'Content-Type: application/json' -d '{
  "jsonrpc":"2.0","id":1,"method":"tools/call",
  "params":{"name":"load_software","arguments":{"path":"/abs/game.trd","autostart":true}}}' | jq .
```

Every tool answers with text in `content[]`, written for the model. The machine data (the JSON the WebAPI
handler returns) comes as `structuredContent` only when the call asks for it: `response_format:"json"` (it is
also echoed as a second text block) or, for a program client, `"_meta":{"unreal/structured":true}` in the
`tools/call` params. Agent clients (Claude Code, Claude Desktop) show the model that JSON instead of the text,
so an agent never asks for it by default. Tool-level failures are `isError: true` results with remediation
hints, not JSON-RPC errors.

**Keep answers short with `max_chars`.** Any tool takes `"max_chars": 2000`
(500 or more): the answer fits in that many characters, keeps its first lines
and the last ones, and one line says what was left out and how to get it
(`... 230 of 260 lines (17,412 chars) left out for max_chars=2000; narrow the
call or raise max_chars`); JSON loses the tail of its biggest arrays and says so in
`truncated`. Use it on reads whose size you cannot guess (a memory read, a
disassembly, a label list, a trace) instead of reading everything and asking
again. REST and WebSocket calls take `?max_chars=2000` the same way.

Tool catalog (16: 14 smart tools + the 2 router tools):

| Tool | Highlights |
|:--|:--|
| `emulator_manage` | create/list/status/start/stop/pause/resume/reset/destroy, `list_models`, `server` |
| `load_software` | snapshots/tapes/disks, `play`, `autostart`, local-file upload |
| `control_execution` | run/pause/resume/step/step_n/step_over/step_out, run_frame/run_frames/run_tstates/run_to_interrupt, run_until (frame-end rules: condition, text, screen, event), watch_add/list/remove, wait, breakpoints (bp_add/remove/enable/disable/clear/list) |
| `inspect_state` | aspects: machine (identity, `ram_kb`), registers, memory, memory_map, disasm, stack, breakpoints, memory_banks, paging, ports, video, screen, screen_flash, screen_attributes, screen_ocr/image/digest, timing, video_layout, video_text, rom, audio_ay/fm/gs/covox/moonsound/opl4_fm/opl4_pcm, audio_mixer, fdc, ide, cdaudio, rtc, isa, network, mouse, ttd (TTD status + position), contention, tsconf, tsconf_tsu, sprinter, sprinter_ports/text/video/palette/sound_ring/bios/zx_mode/pld_journal, memory_region, video_changes |
| `type_input` | type (`tokenized`: a BASIC line typed into the ROM editor, every key verified, no ENTER; BASIC commands with ENTER and a result: `basic/run` via `invoke_api`), tap/press/release, combo, macro, release_all, list_keys |
| `mouse_input` | Kempston move/press/click/wheel |
| `joystick_input` | Kempston joystick press/release/set/tap/status |
| `media` | media slots by slot name: list, info, insert, eject, swap, save, export and more (see [use-media-slots.md](../media/use-media-slots.md)) |
| `rzx_playback` | RZX input recordings: play / stop / status |
| `time_travel` | status, start/stop/invalidate, position, markers, seek, step_back/forward_frame, step_back/forward_instruction, reverse_step, reverse_continue, find_last, resume, dump/load, bookmark_add/list/note/export/delete, seek_bookmark, coverage_probe/scan/summary, port_events, file_info, history_limit, journal_on/off, journal_build, export_clip |
| `manage_symbols` | labels + sjasmplus listings, step_line, run_to_line |
| `debug_code` | disassemble, assemble, find_bytes, trace (calltrace) |
| `analyze_performance` | coverage_*, frame_cost, profiler suites, porttrace |
| `capture_media` | screenshot, screen_digest, video recording (GIF, H.264/HEVC + optional AAC sound), audio capture |
| `search_api` / `invoke_api` | the escape hatch (below) |

MCP also serves static references worth reading before guessing:
`unreal://keyboard-layout`, `unreal://basic-reference`, `unreal://z80-isa`,
`unreal://trdos-commands`, `unreal://memory-map`, `unreal://emulator-state`.

### The escape hatch: `search_api` → `invoke_api`

No smart tool? Don't fall back to raw HTTP — the router exposes the entire
WebAPI over MCP:

```bash
# 1. Find the endpoint by keywords (scored OpenAPI search)
curl -s -X POST $MCP -H 'Content-Type: application/json' -d '{
  "jsonrpc":"2.0","id":2,"method":"tools/call",
  "params":{"name":"search_api","arguments":{"query":"disk catalog"},"_meta":{"unreal/structured":true}}}' | jq '.result.structuredContent'

# 2. Call it — {id} is substituted with the resolved target
curl -s -X POST $MCP -H 'Content-Type: application/json' -d '{
  "jsonrpc":"2.0","id":3,"method":"tools/call",
  "params":{"name":"invoke_api","arguments":{
    "method":"GET","path":"/api/v1/emulator/{id}/disk/A/catalog"}}}' | jq .
```

### Local-file upload (agent-side files)

`load_software` reads the file **on the MCP host** when it can; if present it
uploads the bytes embedded in the request, otherwise the path is passed
through for the emulator to load directly. WebAPI media endpoints accept
either a JSON `path` or a multipart file upload of the same shape.

## The stdio bridge (IDE agents)

`.mcp.json` at the repo root already points clients at:

```json
{ "mcpServers": { "unreal-ng": { "command": "cmake-build-release/bin/unreal-mcp-bridge" } } }
```

The bridge is a byte pipe: one stdin line = one JSON-RPC POST, one stdout
line per SSE event. No dependencies, and progress notifications arrive as
separate stdout lines for free. Point it elsewhere with `--url` or
`UNREAL_MCP_URL`.

Smoke test: `scripts/mcp-smoke-test.sh` (initialize → tools/list → live
`emulator_manage` round-trip against a running emulator).

## Choosing, quickly

- Agent workflow (the default) → **MCP tools** — they encode target
  resolution, pauses and remediation hints
- Step embedded in a host-side Python/bash pipeline → **WebAPI + jq**
- Endpoint not covered by a smart tool → **`search_api`/`invoke_api`**,
  not hand-rolled HTTP from the agent
- MCP down or misbehaving → WebAPI (see the policy above), fix MCP later
- Long captures (bounded GIF, multi-aspect inspect) → add
  `"Accept: text/event-stream"` + `_meta.progressToken` for progress frames
