# MCP Server Automation (`automation_mcp`)

Model Context Protocol server for Unreal-NG: lets AI agents drive the
emulator through tools (`tools/call`), discover the full WebAPI surface
(`search_api` / `invoke_api`) and read reference documents (`resources`).

Reference design: `docs/inprogress/2026-08-17-mcp/`.

## Endpoint & transport

- `POST http://localhost:8092/mcp` — Streamable HTTP, MCP protocol
  `2025-06-18` (also `2025-03-26`, `2024-11-05`; an unsupported `MCP-Protocol-Version` header is a 400), stateless (no `Mcp-Session-Id`).
- Request → `200` + `application/json`; notification → `202` empty;
  JSON-RPC batch → `-32600`; malformed JSON → `400` + `-32700`.
- **SSE response mode**: when the request `Accept` header includes
  `text/event-stream` **and** `params._meta.progressToken` is present, the
  answer is `200` + `text/event-stream` (chunked): one `event: message`
  frame per `notifications/progress`, the final `event: message` frame is
  the JSON-RPC response, then the stream closes. All other combinations
  answer plain JSON — existing clients are unaffected. Progress-emitting
  tools: `inspect_state` (per aspect), `debug_code trace`,
  `analyze_performance profile_report/porttrace`, `capture_media`
  bounded `every_nth` recordings.
- `GET /mcp` → `200` + `text/event-stream` server-initiated stream with a
  `: keepalive` comment every 15 s (stream reserved for emulator lifecycle
  events; none are emitted yet).
- `DELETE /mcp`, `HEAD /mcp` → `405` (`Allow: GET, POST`) — stateless
  server, no sessions to manage.
- Requires `ENABLE_WEBAPI_AUTOMATION` (enforced by CMake + runtime start
  order). `/mcp` is also reachable on :8090 — both listeners share the same
  drogon app instance (documented, harmless side effect).

## Architecture

```
                 POST /mcp (:8092)
                       │
             automation-mcp.cpp        drogon adapter: body → jsoncpp → dispatcher
                       │
             mcp-dispatcher.cpp        JSON-RPC routing (drogon-free)
             ├── mcp-tools.cpp         the tool registry + its composition (drogon-free)
             ├── mcp-tools-*.cpp       the core smart tools, one source each (list in mcp-tools-core.h)
             ├── mcp-symbols.cpp       manage_symbols (Phase 2)
             ├── mcp-analysis.cpp      debug_code / analyze_performance (Phase 2) / analysis
             ├── mcp-media.cpp         capture_media (Phase 2)
             ├── mcp-vdac4.cpp         vdac4_state, vdac4_esp_memory (TS-Conf VDAC4 board)
             ├── mcp-gsanalysis.cpp    gs_analysis (GS card CPU coverage / heat map)
             ├── mcp-router.cpp        search_api / invoke_api + OpenAPI cache
             ├── mcp-resources.cpp     7 resources (6 embedded + dynamic)
             └── target-resolver.cpp   "auto" → create/reuse/refuse
                       │
                webapi-client.cpp      IApiCaller → drogon HttpClient
                       ▼
        GET/POST http://127.0.0.1:8090/api/v1/...   (existing WebAPI)
```

Everything below the adapter is drogon-free and depends only on jsoncpp, so
`core-tests` exercises the whole protocol stack against a `FakeApiCaller`.
Emulator state is served by the shared WebAPI handlers and forwarded
verbatim, so MCP clients see exactly what WebAPI clients see (parity rule:
all automation modules report the same information from the same source).

### Start/stop ordering

`drogon::app()` is process-global: `Automation::start()` calls
`startMCP()` **before** `startWebAPI()` (the :8092 listener must exist before
WebAPI's thread calls `run()`), and `stopMCP()` runs **after** `stopWebAPI()`.

## Tools

### Phase 1 (core 6 + time_travel + rzx_playback + router 2)

| Tool | Purpose |
|:--|:--|
| `emulator_manage` | create/list/status/start/stop/pause/resume/reset/destroy (`reset` soft; `hard: true` = power cycle), operations (the operation log: reset, snapshot load, media changes, refusals - one line each, `since` / `limit`, via GET `/operations`), list_models, list_machines (the machines by family -> machine -> RAM size, GET `/emulator/machines`; `all`, `target` places `current`), server (build fingerprint + models_creatable); GS card actions gs_reset/gs_reset_card/gs_nmi/gs_send_command/gs_send_data/gs_read_status/gs_read_data (`value` = byte 0-255; writes/resets/NMI apply at the next instruction boundary and are journaled for TTD, reads are side-effect-free peeks), gs_switch_personality (`personality`: z80/lle/lw/lightweight/ngs/neogs; a slot change applied by a machine restart, Q10), gs_dump_module (optional `path`); NeoGS: gs_sd_insert (`path`), gs_sd_eject, gs_flash_save, gs_stereo_mode (`mode`: separated/gs/mono) (applied on the machine thread at the next instruction boundary; insert/eject refused while TTD records); gs_reset_counters (a GS statistics baseline: its id for `gs_stats_since`; the card is not touched); gs_profile_start / gs_profile_stop / gs_profile_clear (the card CPU's profiler, `gs_cpu` ms for the ZX-MultiSound's GS); board_action (`board`, `operation`, `path`: a device board's action - neogs_sd insert / eject through the slot sd.ngs, neogs_flash save); ZX-bus slots: slots_catalog, slots_matrix (`table`), slots_plug (`slot`, `card`, `options`), slots_remove (alias slots_unplug; `slot`), slots_set (`slot`, `options`) with `replace_if_incompatible`, `dry_run`, `media_disposition` - planned first, refused with the plan when a card would be removed without the flag, applied by a machine restart (new id); create takes `slots` ([SLOTS] keys) |
| `load_software` | load `.sna/.z80/.szx` snapshots (`switch_model`: same rule as WebAPI `snapshot/load`), `.rzx` input recordings (via `rzx/play`: switches to the recording's model unless `switch_model` is false), `.tap/.tzx` tapes (auto-play flag), `.trd/.scl/.fdi/.udi/.dsk/.td0/.mgt/.img` disks (`autostart` flag: drive A only, quick-reset into TR-DOS and run the disk; an `.mgt` on the MGT +D runs its plan, `basic` 48 / 128 picks the BASIC of its reset) |
| `control_execution` | run/pause/resume/step/step_n/step_over/step_out, run_frames/run_tstates/run_to_interrupt, breakpoints (add/remove/enable/disable/clear/list), select_cpu (the CPU the front-ends show), run_until_pc (`cpu` gs / ms: the card CPU to the cursor), card_run_to (`until` cycle / int / command / main_t, `value`: a card CPU to a card cycle, its next interrupt, the next host command, a main T) |
| `inspect_state` | aspects fan-out: machine, registers, memory, disasm, stack, breakpoints, memory_banks, screen_ocr, screen_image, screen_digest, timing (beam + the layer pixel under it), video_layout (mode layers and beam windows), video_text (exact text of ATM / ZX-Evo text modes), rom, audio_ay (every AY/SSG chip decoded), audio_fm (TurboSound FM board + both YM2203 halves: mode, timers, channels, operators, envelopes, key-on), audio_gs (General Sound card: mailbox flags, MPAG page, DAC channels, coprocessor core; unavailable when not fitted), audio_multisound (the ZX-MultiSound: options, CPLD, YM pair, SAA, GS, DACs, MIDI summary), audio_midi (its MIDI line and SAM2695: parts, programs, notes sounding, counters; panic via invoke_api POST /control/audio/midi), slots (the ZX-bus slot report), devices (the device catalog: the reports this machine has, each with its aspect here), boards (the device boards: a device's hardware as data, with its actions) and board.<id> (one board control by control: board.gs, board.neogs, board.neogs_dma, board.neogs_sd, board.neogs_mp3, board.neogs_flash, board.gs_stats), audio_gs_stats and audio_gs_stats.<section> (the GS slot's statistics: mailbox both sides, resets, interrupts, cpu, audio; NeoGS dma, spi, sd, mp3, flash; rates, errors; `gs_stats_since` a baseline, `gs_stats_fresh` a block from after the call; via GET `/state/audio/gs/stats`), audio_gs_firmware[.<object>] and audio_gs_firmware_profiles (firmware objects through the profile: struct instances on their physical page, variables; gs_firmware_profile picks another profile), audio_gs_zxdma (the NeoGS ZX-DMA trace: a line a byte the host moved through the window - seq, host frame / T, card cycle, direction, card address, value, wait, host PC, dropped; while the GS port trace captures; `gs_zxdma_last`, `gs_zxdma_since`; via GET `/state/audio/gs/zxdma`), audio_gs_profile (the card CPU's profiler: ISR budget against the interrupt period - min / avg / max, headroom, overruns, latency, lost - last frame and since the start, each host command's cost, the routines by inclusive cycles with labels, activity per frame; `gs_cpu`, `gs_profile_routines`; via GET `/state/audio/gs/profile`), audio_gs_events (the last frame per card interrupt period: ISR bars, host / DAC / page / volume events in card cycles; `gs_cpu`, `gs_events_first`, `gs_events_count`; via GET `/state/audio/gs/events`), fdc (Beta Disk WD1793 registers, status, FSM, drives), ttd (time-travel session state, recorded range, checkpoints, current position), video_changes (the video change log: latch changes with T / line / PC, palette and mode table writes), memory_region (a device memory region: `region`, `address`, `size`), audio_mixer (per-device mixer), sprinter / sprinter_ports / sprinter_text / sprinter_video / sprinter_palette / sprinter_sound_ring / sprinter_bios / sprinter_zx_mode (which Spectrum mode, launcher options, port decodes) / sprinter_pld_journal (who changed CNF / #1FFD / the port table, when; `pld_journal_kinds`, `pld_journal_source` = live / ttd) (the Sprinter Sp2000) |
| `type_input` | type (tokenized BASIC entry), tap/press/release (`key`: one name, or keys held together joined with `+`: `"w+o"`), combo (`keys`: a list), macro, release_all, status, list_keys |
| `joystick_input` | Kempston joystick: press / release (names `up+fire` or an array), set (exact `state` byte or a `buttons` list), tap (hold N frames), status (byte, `IN #1F` value, wired / fitted, host keys, pending tap); forwards to `/joystick/*` |
| `mouse_input` | The machine's own mouse (Kempston, Sprinter serial, ZX-Evo PS/2; 409 when none is fitted): move (relative dx/dy, +dy = up), glide (up to ±4096, stepped per frame, later input queues), press/release, click (hold N frames, optional dx/dy pre-move; beyond ±127 it glides), buttons (exact pressed set), wheel, release_all, status (optional `device`); counters override stays on `invoke_api` |
| `time_travel` | time-travel debugging: status/start/stop/invalidate/position/markers, seek, step_back_frame/step_forward_frame, step_back_instruction/step_forward_instruction, reverse_step, reverse_step_over, reverse_continue, find_last, resume, dump/load/file_info (`.ttd`), bookmarks, branches (branch_list/switch/update/delete), coverage_probe/scan/summary. Walkthrough: [docs/features/mcp/README.md](../../../docs/features/mcp/README.md#time-travel-debugging) |
| `rzx_playback` | RZX input recordings: play (path, desync_mode, conventions, switch_model), record (path: from now), stop (writes a recording / ends a playback), status, seek (frame) |
| `search_api` | keyword search over the OpenAPI spec (scored), optional `auto_invoke` |
| `invoke_api` | direct WebAPI call with `{id}` target substitution |

### Phase 2 (smart tools)

| Tool | Purpose |
|:--|:--|
| `manage_symbols` | load_labels / list / resolve / load_listing / source_at / step_line / run_to_line (sjasmplus `.lst` support); symbol files and sets: formats / detect / import / export / sets / set_enable / drop, label tables in RAM: scan / import_live ([.recipe/analysis/symbols-import-export.md](../../../.recipe/analysis/symbols-import-export.md)) |
| `asm_source` | sources of ZX Spectrum assemblers: formats / dialects / files (the disk in a drive, each file's format) / detect / decode / encode / convert; a path is a host file or `disk:A/NAME.T` ([.recipe/analysis/asm-sources.md](../../../.recipe/analysis/asm-sources.md)) |
| `debug_code` | disassemble / assemble (`Z80TextAssembler`) / find_bytes / trace (calltrace sessions) / porttrace; `cpu` gs / ms on disassemble, assemble and find_bytes (the card CPU's view), trace refuses a card CPU (`not_supported`) |
| `analyze_performance` | coverage_* (executed-address map + gaps, `coverage_export` as a SkoolKit map), frame_cost, profiler suites (calltrace/porttrace/memory), vdac2_line_budget / vdac2_line_budget_set (TS-Conf VDAC2: FT812 per-line cost against the line period via `/vdac2/metrics`; `lines`, `in_flight`, `margin`, `measure_always`), cpuprofile {op, ...} (the CPU time profile, docs/emulator/analysis/cpu-profile.md: POST `/cpuprofile/{op}`, the text is the core answer's `text`), waits {op: start / stop / clear / status / report, max_gap, sources, ports, top} (the CPU time in poll loops, docs/emulator/analysis/waits.md: `/waits/{op}`), displaylog {op: start / stop / clear / status / report / list, capacity, hazards, last, which, event, frame, max, vertices} (the FT812's display list swaps on VDAC2 / VDAC4 and the shown list walked, docs/emulator/analysis/display-log.md: `/displaylog/{op}`), section_timer {op: start / stop / clear / status, sections, break_if, extra, recursive, frame_t, capacity, offset, limit} (code sections between markers at full speed: POST / GET `/section-timer`, the text is the table) |
| `analysis` | the analysis layers (docs/emulator/analysis/analysis-layers.md): start {level, mode} / stop / status / explain {address, page} over `/analysis/*`; the text is the core answer's `text`. Tool calls per tool and action: `McpDispatcher::SetToolCallObserver` (set by the automation host to `monitoring::ClientStats::ToolCall`, shown in `host.clients.mcp.tools`) |
| `capture_media` | screenshot (`area` `full` default = the whole frame with border / `screen` = the working picture; `format` `png` default / `gif`; `source` `presented` default / `live` (the frame as drawn now) / `window` (as the unreal-qt window draws it, GUI only); `path` or `filename` to save; the answer carries the frame geometry: `frame`, `screen_window`, `crop`), screen_digest, record_video (GIF; `every_nth:"auto"` samples the digest quantum), audio_capture (RMS/peak/dominant-Hz, WAV), temporal_status / temporal_set (ZX DLSS de-flicker via GET / PUT `/video/temporal`; `algorithm` = name or `"off"`; summary names the video / audio delay it causes), window_display / window_display_set (the GUI window's GPU acceleration, CRT effects / profile, temporal blending, full screen, scale, bars, HUD, on-screen keyboard, Next layers via GET / PUT `/video/window`; `display` = any of gpu, crt, crt_profile, blending, blending_frames, blending_weights, blending_decay, smooth_motion (off / blend / interpolate), effects_device (gpu / cpu), present_policy (auto / vrr / vsync), display_rate (keep / match), lip_sync_offset_ms (-200..200), fullscreen, view, views, scale, integer_scale, toolbar, status_bar, hud, hud_theme, hud_notices, osd_keyboard, osd_keyboard_picture, osd_keyboard_style, next_layers, next_layers_mode, next_layers_shown; 409 no-window headless), window_crt_params / window_crt_params_set (the CRT profile's parameters via `/video/window/crt_params`; `crt_params` = {values, steps, reset}), viewport / viewport_set (the overscan crop via `/video/viewport`), window_record_start / _frames / _stop / _status (the GUI window as drawn plus the on-screen keyboard and the machine's sound, frame for frame at the machine's rate, to ProRes 4444 / H.264 4:4:4 via `/video/window/record*`; `filename`, `keyboard`, `audio` (on unless `"none"`), `codec`, `scale`, `hardware, engine (native / ffmpeg), fit, picture_height`, `width` / `height`, `layout`, `transfer` (`auto` default: `nv12` where the file is 4:2:0 anyway, `yuv444` for a 4:4:4 encoder up to 1080p / `picture` / `nv12`: the frame at the file's size as NV12 for a GPU encoder / `yuv444`: the same in planar 4:4:4); `window_record_frames {frames}` steps a paused machine, every frame recorded), vdac2_capture_start / _stop / _status (TS-Conf VDAC2 card: FT812 bus to an .evr replay stream via `/vdac2/capture/*`; `filename` = the file), framebuffer (raw pixels: `format` rgba / index, base64 data with `include_image`); audio_capture takes `source` (a mixer key) |
| `media` | every media slot (floppy drives, SD card, ...): list / info / formats / targets (where a file can go: what it is, the slots that take it, the default or the refusal) / insert / swap / eject / save / export / discard / rescan / create / protect / volumes / files / read (the file systems of a floppy, hard disk or card: TR-DOS, +3DOS, iS-DOS / TASiS, ATM CP/M (read only), FAT; `volume`, `recursive`, `out`) / write (a file onto any of them: `data` or `in`, `start`, `header`, `type`, `param2`, `attributes`) / delete (`recursive` a directory with its contents) / rename (`to`; a path from the root moves a file or a directory on iS-DOS and FAT) / mkdir (`parents`; FAT, iS-DOS, MB-02; iS-DOS `continuous`, `blocks`) / attrib (`attributes` `+R-H` or `RA`, `time`) / label (`label`: FAT label, TR-DOS title, iS-DOS device name) over the WebAPI `/media` routes; `slot` takes `A`, `fdd.b`, `sd`, `tag:…` or `auto`; a dirty medium leaves only with `save` / `export` / `discard` ([docs/features/media.md](../../../docs/features/media.md)) |
| `vdac4_state` | the TS-Conf VDAC4 board (`mcp-vdac4.cpp`): GET `/vdac4/state?log=N` (`log` default 50, at most 256); the text names the Tang personality, the ESP phase and errors, the app (name, version, running, error), the link, the audio, the threads of the ESP app's jobs and the last 10 log lines; no board = an error with the reason and the TSL-VDAC4 hint |
| `vdac4_esp_memory` | the VDAC4 ESP32's memory (`mcp-vdac4.cpp`): GET `/vdac4/esp/memory?address=A&size=N[&app=1]` (`size` default 16, at most 4096; `app` = an address of the running app's ELF image, the one a haptic probe `cpu: esp` takes); the text is a hex dump, 16 bytes a line |
| `gs_analysis` | the General Sound card CPU coverage and heat map (`mcp-gsanalysis.cpp`; classic GS, NeoGS, `cpu: ms` the ZX-MultiSound's GS): `action` status / on / off / reset / release - POST `/control/audio/gs/analysis` (`decay`); coverage - GET `/state/audio/gs/coverage` (`space`, `page`, `ranges`, `raw`: the code / data log per physical page, the firmware's handlers executed, the reads of never-written RAM with PC); heatmap - GET `/state/audio/gs/heatmap` (`channels`, `recent` default dac, `frames`, `cells`, `format` default none here). Off by default, free while off. The text is the report's |
| `gui_<interface>`, `gui_list`, `gui_state` | the GUI control plane's methods (`mcp-gui.cpp`), made from the catalogue the program registered with `GuiPlane` (`core/automation/common/guimethods.h`) when the MCP starts: one tool per interface with commands, `action` the command, `target` the node, the union of the parameters; `gui_list` every GUI program on the machine, `gui_state` (`target`) a node's state. A refusal is an error, the plane's result in `structuredContent`. No tool without a plane (headless). POST `/api/v1/gui/<method>`, GET `/api/v1/gui`, `/api/v1/gui/state` |

Every tool accepts `target` (emulator id or `auto`; `auto` creates a 128K
machine when none exists, refuses when several exist) and answers with text in
`content[]`. The machine data, `structuredContent`, goes out only when asked:
`params._meta: {"unreal/structured": true}` (program clients: the verification
scripts, guicontrol) or `response_format: "json"`. Agent clients (Claude Code,
Claude Desktop, ChatGPT) hand the model the structuredContent JSON instead of
the text when both come, so by default they get the text alone
([agent efficiency, R3](../../../docs/inprogress/2026-11-30-agent-efficiency/README.md)). An error
forwarded from the WebAPI ends its text with `(code: <code>)` (the one code of
every surface, debugger model protocol §4.5: `cpu_unavailable`,
`invalid_argument`, `not_supported`, ...) and, when asked for, the error body with
`code` as `structuredContent`. `inspect_state` aspect `debug_targets` lists the CPUs a
debugger can name now; `cpu` also goes on the aspects `snapshot`, `stack`,
`memory_banks` (`pchist` refuses a card CPU). Every
tool also takes `response_format`: `text` (default, human-readable) or `json`,
which sends the structuredContent and adds it to `content[]` as JSON text (cut
at 64 KB) for clients that pass only the text to the model. Every tool also takes `max_chars`
(500 or more): the whole answer fits in that many characters, its first lines
and last ones kept, a line saying what was left out and how to get it, JSON
losing the tail of its biggest arrays with a `truncated` note
([answer budgets](../../../docs/inprogress/2026-11-04-answer-budgets/README.md)). Every tool also takes `help` (`true` or an
action / argument name): its documentation, answered by the dispatcher instead of running the tool. `tools/list` is
compact (`src/mcp-compact.cpp`: short descriptions; `time_travel` lists only the arguments of its debugging actions);
`UNREAL_MCP_SCHEMAS=full` lists the full schemas. A screenshot with
`include_image` carries its pixels as an MCP `image` content block.
Tool-level failures are `isError: true` results with remediation hints —
never JSON-RPC errors. An unknown `action` answers with the nearest valid one and
the whole list ("Unknown action 'slots_plugg'. Did you mean 'slots_plug'? Valid
actions: ..."; `UnknownValueText` in `mcp-tool-utils.h`, the list the schema
`enum` is built from).

## Resources

`unreal://keyboard-layout`, `unreal://basic-reference`, `unreal://z80-isa`,
`unreal://trdos-commands`, `unreal://memory-map`, `unreal://machine/profi`, `unreal://machine/tsconf` (embedded markdown) and
`unreal://emulator-state` (dynamic instance overview).

## Quick test

```bash
curl -s -X POST http://localhost:8092/mcp \
  -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/call",
       "params":{"name":"emulator_manage","arguments":{"action":"list"}}}' | jq .

# Streamed progress (SSE mode): Accept + progressToken opt in
curl -N -s -X POST http://localhost:8092/mcp \
  -H 'Content-Type: application/json' -H 'Accept: text/event-stream' \
  -d '{"jsonrpc":"2.0","id":2,"method":"tools/call",
       "params":{"name":"inspect_state","arguments":{"aspects":["registers","disasm"]},
                  "_meta":{"progressToken":1}}}'
```

Or through the stdio bridge (`bridge/`): `unreal-mcp-bridge` — see
`bridge/README.md` and `scripts/mcp-smoke-test.sh`.

## Testing

The drogon-free sources compile into `core-tests` (jsoncpp-only; wired in
`core/tests/CMakeLists.txt` under a `jsoncpp_static` target guard) and are
driven through a synchronous `FakeApiCaller`:

```bash
ninja -C cmake-build-release && cmake-build-release/bin/core-tests \
  --gtest_filter='McpSse_Test.*:McpDispatcher_*:McpRouter_Test.*:McpTools_Test.*'
```

Core-level companions: `Z80TextAssembler_Test`, `ListingParser_Test`,
`CoverageAnalyzer_Test`, `ScreenDigest_Test`, `CallTraceBuffer_Test`
(hot/cold buffer pipeline incl. `FlushAllHotToCold` and Reset semantics).

## The loopback connections

A tool call reaches the emulator through the WebAPI on `127.0.0.1` (`webapi-client.cpp`). Each unanswered call has a
keep-alive connection of its own (up to 16, then calls queue on the least busy one), so a long call or a `jobs wait`
holds no other tool call back. On the WebAPI side long verbs answer from the long-call pool, not the HTTP workers
([command-interface](../../../docs/emulator/design/control-interfaces/command-interface.md)). Live check:
`tools/verification/mcp/test_parallel_calls.py`.

## Comparison with xspeccy-mcp

| Aspect | xspeccy-mcp | unreal-ng (this module) |
|:--|:--|:--|
| Transport | stdio | Streamable HTTP :8092 + stdio bridge |
| Backend | direct core calls | loopback WebAPI (shared handlers — identical information) |
| Tool count | 48 flat tools | 8 Phase 1 (12 after Phase 2) + schema-driven router |
| Context cost | ~4k tokens | ~1.6k tokens |
| Resources | — | 6 (keyboard/BASIC/Z80/TR-DOS/memory map/state) |
