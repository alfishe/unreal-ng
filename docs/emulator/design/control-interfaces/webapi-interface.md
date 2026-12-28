# WebAPI - HTTP/REST Interface

## Overview

The WebAPI interface provides a RESTful HTTP API for controlling the emulator. Designed for web frontends, dashboards, and remote management applications.

**Status**: ✅ Partially Implemented
**Implementation**: `core/automation/webapi/`
**Framework**: Drogon (C++ HTTP framework)
**Port**: Configurable (default: TBD)
**Protocol**: HTTP/1.1, JSON request/response bodies

**Note**: See [command-interface.md](./command-interface.md) for the complete command reference that this WebAPI interface implements.  

## Architecture

```
┌─────────────────────┐
│  Web Frontend       │  (React, Vue, Angular, etc.)
│  SPA / Dashboard    │
└──────────┬──────────┘
           │ HTTP/REST
           ▼
┌─────────────────────┐
│ AutomationWebAPI    │  Drogon HTTP server
│                     │
│ • emulator_api.cpp  │  Emulator endpoints
│ • hello_world_api   │  Test endpoints
└──────────┬──────────┘
           │
           ▼
┌─────────────────────┐
│ Emulator Manager    │
│ & Emulator Core     │
└─────────────────────┘
```

## REST API Design

### Base URL
```
http://localhost:<port>/api/v1
```

### Stateless Design
Unlike CLI (stateful sessions), WebAPI is stateless:
- No persistent session context
- Emulator ID must be in URL path or query parameter
- Each request is independent
- Suitable for load balancing and horizontal scaling

### Answer budgets (`max_chars`)
Any route takes `?max_chars=N` (500 .. 10,000,000): a JSON or `text/plain` reply longer than N characters is fitted.
JSON loses the tail of its biggest arrays, then long strings are cut, until the compact text fits; an object reply gets
`"truncated": {"max_chars": N, "chars": <full size>, "omitted": {"<path>": <items left out>}, "hint": ...}` and the
reply the header `X-Unreal-Truncated: <full size>`. Text keeps its first lines and up to three last ones with an
omission line between. A bad value is 400 `bad_max_chars` before the handler runs. Binary replies are not touched. A
WebSocket `call` takes it in its path the same way. Design: [answer budgets](../../../inprogress/2026-11-04-answer-budgets/README.md).

### API Versioning
- Version in URL path: `/api/v1/...`
- Future versions: `/api/v2/...` without breaking existing clients
- Version negotiation via `Accept` header (future)

## Interface Parity

The WebAPI implements the same command semantics as other interfaces (CLI, Python, Lua). However, some endpoints are **WebAPI-specific** due to the stateless REST design:

| WebAPI Endpoint | CLI Equivalent | Notes |
| :--- | :--- | :--- |
| `GET /emulator/machines` | `machines` | The machines grouped family -> machine -> RAM size: the tree clients (handheld, Android, MCP) build their machine picker from |
| `GET /emulator/models` | — | Returns available Spectrum models for programmatic discovery; CLI users specify model in `create` command |
| `DELETE /emulator/{id}` | `stop` | Explicit remove endpoint; CLI's `stop` command stops and removes instance |
| `POST /emulator/{id}/start` | `resume` | Start an existing initialized emulator; CLI uses `resume` after `create` |

> [!NOTE]
> These WebAPI-specific endpoints support orchestration patterns (scripts, CI/CD, web dashboards) where fine-grained lifecycle control is needed. CLI provides equivalent functionality through its command set.

## Implemented Endpoints

### 1. List Emulators
**Endpoint**: `GET /api/v1/emulator`  
**Description**: Get list of all emulator instances (each entry carries the machine identity block)  

**Response**:
```json
{
  "emulators": [
    {
      "id": "550e8400-e29b-41d4-a716-446655440000",
      "state": "running",
      "is_running": true,
      "is_paused": false,
      "is_debug": false,
      "model": "PENTAGON",
      "model_full_name": "Pentagon",
      "ram_kb": 128,
      "video_mode": "Standard",
      "speed_multiplier": 1,
      "config_folder": "pentagon128k"
    }
  ],
  "count": 1
}
```

**Machine identity fields** (present on every lifecycle response — list, details, create, model switch; also exposed via the MCP `machine` aspect):
- `model` / `model_full_name`: short name (for create requests) and human-readable name
- `ram_kb`: configured RAM
- `video_mode`: active video mode (`null` until the screen subsystem exists; `ATM16`/`Profi 512x240`/... on builds with extended video support)
- `speed_multiplier`: guest Z80 clock over the base 3.5 MHz, live (machine turbo: `4` = 14 MHz on TS-Conf / ZX-Evo,
  `1.43` = Profi hi-res). **Not the emulation speed**: that is the `speed` setting (`GET /settings/speed`, host
  speed multiplier 1-16)
- `config_folder`: machine config folder under `configs/`

### 2. Get Server Status
**Endpoint**: `GET /api/v1/emulator/status`  
**Description**: Instance counts by state, build fingerprint, and which machines this build can create  

**Response**:
```json
{
  "emulator_count": 1,
  "states": { "running": 1 },
  "server": {
    "version": "1.0.0",
    "git_branch": "master",
    "git_commit": "5719e27e",
    "build_type": "Release"
  },
  "models_creatable": ["PENTAGON", "48K", "128k", "PLUS3", "PROFI", "SCORPION", "PROFSCORP"]
}
```

> The `server` block is captured at CMake configure time — a branch switch or new commit requires reconfiguring to refresh. Use it to attribute triage sessions to a build. `models_creatable` lists the short names a create can succeed with.

### 3. Get Emulator Details
**Endpoint**: `GET /api/v1/emulator/{id}`  
**Description**: Get detailed information about a specific emulator (with the machine identity block)  

**Parameters**:
- `id` (path): Emulator UUID or index (0-based)

**Response**:
```json
{
  "id": "550e8400-e29b-41d4-a716-446655440000",
  "state": "paused",
  "is_running": false,
  "is_paused": true,
  "is_debug": false,
  "model": "PENTAGON",
  "model_full_name": "Pentagon",
  "ram_kb": 128,
  "video_mode": "Standard",
  "speed_multiplier": 1,
  "config_folder": "pentagon128k"
}
```

### 4. Control Emulator State

#### Pause Emulator
**Endpoint**: `POST /api/v1/emulators/{id}/pause`  

**Request**:
```http
POST /api/v1/emulators/550e8400-e29b-41d4-a716-446655440000/pause HTTP/1.1
Content-Type: application/json

{}
```

**Response**:
```json
{
  "status": "success",
  "message": "Emulator paused",
  "state": "paused"
}
```

Behind a command another client runs (`run_frames`, a step), the pause is **queued**: it applies when that
command ends (a pause never aborts one). The answer says so at once, `202`:
```json
{
  "status": "queued",
  "message": "The pause is queued behind 'run_frames' (webapi): the pause applies when it ends. Add ?wait=true to wait for it",
  "waiting_for": "queued behind 'run_frames' (webapi): the pause applies when it ends"
}
```
The machine still runs then: registers read now are not the paused ones. `?wait=true` (30 s) or `?wait=<ms>`
(up to 60 s) waits for the pause: `200 success` when it applied, `202 busy` when the wait ran out (still queued).

#### Reset Emulator
**Endpoint**: `POST /api/v1/emulator/{id}/reset`  

Soft by default: the reset button (the ZX Next restarts NextZXOS at once). `{"hard": true}` in the body, or
`?hard=true`, is a power cycle: the reset plus the board's power-on state (the ZX Next runs its boot ROM, the logo
and the firmware again). Scope run.
```json
{"status": "success", "message": "Emulator reset (hard)", "reset": "hard", "emulator_id": "…", "state": "running"}
```

#### Resume Emulator
**Endpoint**: `POST /api/v1/emulators/{id}/resume`  

#### Start Emulator
**Endpoint**: `POST /api/v1/emulators/{id}/start`  

#### Stop Emulator
**Endpoint**: `POST /api/v1/emulators/{id}/stop`  

#### Operation Log
**Endpoint**: `GET /api/v1/emulator/{id}/operations[?since=<seq>&limit=<n>]`  
**Description**: The machine's operation log (the machine state coordinator's, always on, the last 1024): reset,
disk autostart, snapshot load, media insert / eject / discard, blank disk - with refusals. `since`: only entries
after that seq (pass the previous answer's `last_seq` to poll); `limit`: only the newest N (absent or 0: all kept).
400 when either is not a non-negative integer, 404 for an unknown emulator. Fields: [command-interface.md, Operation
log](./command-interface.md). The same report is CLI `ops`, Lua / Python `operations()`, MCP `emulator_manage`
`operations`. An operation asked for over the WebAPI is logged with source `webapi`; a request with the header
`X-Unreal-Source: mcp` (the MCP server sends it) with `mcp`. A tape / disk load or blank disk while TTD records is
logged `done`, mode `recording`, effect `none` (an event of the recording at the next frame boundary).

**Response**:
```json
{
  "mode": "live",
  "last_seq": 3,
  "capacity": 1024,
  "entries": [
    {"seq": 2, "frame": 950, "t_in_frame": 41210, "wall_ms": 1791612034211, "kind": "media-insert",
     "source": "webapi", "mode": "recording", "status": "done", "effect": "none",
     "summary": "tape /games/elite.tzx", "detail": ""},
    {"seq": 3, "frame": 1130, "t_in_frame": 7, "wall_ms": 1791612040873, "kind": "media-insert",
     "source": "qt", "mode": "live", "status": "done", "effect": "media-changed",
     "summary": "tape /games/elite.tzx", "detail": ""}
  ]
}
```

### 5. Create Emulator
**Endpoint**: `POST /api/v1/emulator/create` (also `POST /api/v1/emulator/start` = create + start)  
**Description**: Create new emulator instance. **Strict semantics**: a requested model this build cannot instantiate fails with `400` and a reason — there is NO silent fallback to a default 48K machine.  

**Request**:
```json
{
  "symbolic_id": "test_instance",
  "model": "128k",
  "ram_size": 128,
  "ram_power_on": "zero"
}
```

`ram_power_on` (optional) sets the RAM contents at creation:

- `random`: noise in RAM pages 5 and 7 (the screen and the shadow screen), the way real DRAM powers up; every other page is zero;
- `zero`: every RAM page of the configuration reads 0, so the machine depends on nothing outside it (tests, benchmarks, scripted analysis that must give the same result on every run).

Omitted, it follows `[MISC] RAMPowerOn` of the model's `unreal.ini` (`RANDOM` when unset). Any other value is a `400`. A ZX-Poly machine applies it to all four modules. Every identity block reports the mode as `ram_power_on`.

`sound` (optional, boolean): `false` starts the machine with the feature `sound` off. Nothing is synthesized, while the
chips' registers and state are still tracked, so a program sees the same machine. It is for runs nobody listens to:
a Pentagon with its four sound cards runs about 15 % fewer host instructions a frame. Omitted or `true`, it follows
`[SOUND] Enabled` of the model's `unreal.ini` (on when unset). The feature can be switched later as usual. Not a
boolean: a `400`.

`slots` (optional) gives the new machine its slot set in the `[SLOTS]` key form, replacing the INI's
([ZX-bus Slots](#zx-bus-slots)): `{"ay-socket": "none", "zxbus.1": "multisound", "zxbus.1.dip": ["ym", "saa"]}`.
Entries that conflict (two cards with one job) refuse the machine with a `400` naming every pair and its rule.

**Response 201**:
```json
{
  "id": "550e8400-e29b-41d4-a716-446655440001",
  "state": "initialized",
  "symbolic_id": "test_instance",
  "model": "128k",
  "model_full_name": "ZX-Spectrum 128k",
  "ram_kb": 128,
  "video_mode": null,
  "speed_multiplier": 1,
  "config_folder": "spectrum128",
  "ram_power_on": "zero"
}
```

**Response 400** (model not creatable / unknown / bad RAM / `ram_power_on` not `random` or `zero`):
```json
{
  "error": "Bad Request",
  "message": "model 'ATM710' is not supported by this build (PortDecoder::GetPortDecoderForModel - unknown model 6)",
  "requested_model": "ATM710",
  "available_models_endpoint": "/api/v1/emulator/models"
}
```

### 5a. Preset machine
**Endpoint**: `POST /api/v1/emulator/preset`  
**Description**: A machine for a reproducible run in one call ([command-interface.md, Preset machine](command-interface.md#preset-machine)): created with its cards (no restart, nothing to poll), the features set, the mixer's master muted, started and paused at power-on, before its first instruction, the caller's control session opened. The answer comes when the machine is ready and lists the effective settings, read back from it. Every route is also a WebSocket `call`.

**Request** (only `model` is required; the defaults are the reproducible choice):
```json
{
  "model": "48K",
  "ram": "zero",
  "cards": ["edge.1=kempston"],
  "features": {"kempstonmouse": false},
  "muted": true,
  "paused": true,
  "fast_tape": false,
  "take_control": true,
  "replace": false,
  "client": "my-preset",
  "lease_seconds": 60
}
```

- `cards`: `"<slot>=<card>"` (slot `auto`: the planner's choice) or `{"slot", "card", "options", "adapter", "replace"}`; planned as `POST /slots/{slot}/plug` plans a card, and the machine is created with the result.
- `fast_tape: false` switches the features `fasttape` and `turbotape` off; a name in `features` wins.
- `take_control`: the session is the caller's: send `control.session` as the `X-Unreal-Session` header (as after `POST /control/session`); `surface` / `peer` as there.
- `replace: true` destroys every other instance once the new one is built (409 while another client's explicit session holds one).
- `select: true` makes it the selected one (the one a GUI shows, the default of calls with no target); by default the selection is left alone.

**Response 201** (plus the identity fields of a create):
```json
{
  "ok": true,
  "status": "created",
  "text": "Preset machine 6f2c... ready: 48K (48 KB), RAM zero, paused at frame 0 t 3.\nCards: edge.1 = kempston.\n...",
  "id": "6f2c...",
  "model": "48K",
  "ram_kb": 48,
  "ram": "zero",
  "cards": [{"slot": "edge.1", "card": "kempston", "asked": true}],
  "features": {"asked": {"kempstonmouse": false}, "not_default": {"fasttape": false, "kempstonmouse": false, "turbotape": false}},
  "muted": true,
  "paused": true,
  "fast_tape": false,
  "control": {"held": true, "session": "0d3e...", "header": "X-Unreal-Session", "surface": "webapi", "client": "my-preset", "lease_seconds": 60},
  "position": {"frame": 0, "t": 3, "pc": 0},
  "replaced": [],
  "instances": 1,
  "state": "paused"
}
```

**Response 400**: an unknown model, `ram` value, card, feature or argument, a malformed card; `message` names the valid values (also in `valid`). **Response 409**: the slot plan refused the cards (`message`, `plan`, `buses`), a feature cannot be switched, the session cannot be taken, `replace` met a held machine. In every case no instance is left behind and the existing ones are untouched.

### 5b. Machines by family
**Endpoint**: `GET /api/v1/emulator/machines[?all=true][&id=<emulator>]`  
**Description**: The machines grouped family -> machine -> RAM size (`MachineCatalog`), in menu order: the one tree
every client builds its machine picker from (the Qt Machine menu and the handheld Model picker read the same catalog).
Creatable machines only, families left empty dropped; `all=true` gives every one. A machine's `name` is what
`POST /emulator/start` / `mach.start` take as `model` (a model, a variant or a ZX-Poly configuration). With `id`,
`current` places that emulator's machine (404 for an unknown id). Every entry of `GET /emulator/models` carries its
`family` id too.

```json
{
  "families": [
    { "id": "atm", "title": "ATM Turbo", "machines": [
      { "name": "ATM450", "title": "ATM-Turbo v4.50", "kind": "model", "base_model": "ATM450",
        "ram_sizes_kb": [512, 1024], "default_ram_kb": 512, "creatable": true },
      { "name": "ATM710", "title": "ATM-Turbo 2+ v7.10", "kind": "model", "base_model": "ATM710",
        "ram_sizes_kb": [128, 256, 512, 1024], "default_ram_kb": 1024, "creatable": true } ] },
    { "id": "zx-evo", "title": "ZX-Evo", "machines": [
      { "name": "TSL-VDAC2", "title": "TS-Conf + VDAC2 (FT812)", "description": "...", "kind": "variant",
        "base_model": "TSL", "ram_sizes_kb": [4096], "default_ram_kb": 4096, "creatable": true } ] }
  ],
  "current": { "family": "atm", "machine": "ATM710", "ram_kb": 1024 }
}
```

A client shows a level only when it has more than one entry (a family of one machine is that machine, a machine of one
RAM size has no RAM level), as the Qt menu and the handheld picker do.

### 5a. List Models (runtime-authoritative)
**Endpoint**: `GET /api/v1/emulator/models`  
**Description**: All known machine models with per-entry `creatable` flags. This endpoint — not docs — is the authoritative model list: a `creatable: false` entry (missing port decoder or config folder in this build) fails on create with the reason above.

```json
{
  "models": [
    { "id": 0, "name": "PENTAGON", "full_name": "Pentagon", "default_ram_kb": 128,
      "available_ram_sizes_kb": [128, 512, 1024], "creatable": true },
    { "id": 5, "name": "ATM3", "full_name": "ZX-Evo", "default_ram_kb": 1024,
      "available_ram_sizes_kb": [1024], "creatable": false }
  ],
  "count": 16
}
```


### 5b. ZX-Poly machine
**Endpoints**: `POST /api/v1/emulator/start` with `zxpoly`, `GET /api/v1/emulator/{id}/zxpoly`
**Description**: A ZX-Poly machine is four synchronized instances of one
model (default `PENTAGON`). Module 0, the master, is the machine every
endpoint addresses and the id returned. Modules 1-3 are hidden members: they
are not listed, but are reachable by id. Deleting the master removes all four.
Recipe: [.recipe/machines/zxpoly.md](../../../../.recipe/machines/zxpoly.md).

```bash
curl -X POST http://localhost:8090/api/v1/emulator/start \
  -H "Content-Type: application/json" \
  -d '{"model": "PENTAGON", "zxpoly": {"file": "/path/to/Alien8.zxp"}}'
```

The same machine also starts by name, like any model. There are three
configurations; `GET /api/v1/emulator/models` lists them with `"zxpoly":
true` and `base_model`:

| Configuration | Modules | Runs |
|:--|:--|:--|
| `ZXPOLY-48K` | 4 × 48K | replicated 48K software; ZX-Poly editions are refused (they need 128K paging) |
| `ZXPOLY-128K` | 4 × 128K | `.zxp`, the Test ROM |
| `ZXPOLY-PENTAGON` | 4 × Pentagon | everything, including multiloader disks (TR-DOS) |

```bash
curl -X POST http://localhost:8090/api/v1/emulator/start \
  -H "Content-Type: application/json" -d '{"model": "ZXPOLY-128K"}'
```

A configuration fixes the RAM size, so `ram_size` with a configuration name
returns 400.

The `zxpoly` field takes one of two forms:

- `true`: the bare machine;
- `{"file": path}`: a `.zxp` snapshot, a `.prom` ZX-Poly ROM image (the Test
  ROM), or a multiloader disk (`.trd`/`.scl`, which needs a model with
  TR-DOS).

The 201 response carries the group status under `zxpoly`. Every member's
`GET /api/v1/emulator/{id}` carries `"zxpoly": {"module", "master_id",
"locked", "video_mode"}`.

`GET /api/v1/emulator/{id}/zxpoly` (any member id):
```json
{
  "master_id": "e5dad078-...", "locked": true, "slaves_running": false,
  "parallel_slaves": true, "pipelined_slaves": false,
  "port_3d00": 157, "video_mode": 7,
  "modules": [ {"module": 0, "id": "e5dad078-...", "registers": [0, 0, 0, 0]},
               {"module": 1, "id": "f67691a2-...", "registers": [18, 0, 0, 0]}, "..." ],
  "divergence": {"diverged": false}
}
```
`divergence` compares each slave's control state (PC, SP, I, IM, IFF1, HALT,
T-state, `#7FFD`) with the master's at the last frame boundary, where all
four stand at the same position. `parallel_slaves`: the locked slaves run
their frame at the same time. `pipelined_slaves`: the last frame boundary
left them running into the master's next frame (unlimited speed only). The
state at every frame boundary is the same in every schedule. A 404 means no such instance, or it is
not a ZX-Poly machine.

### 5b. Switch Model (validate-first)
**Endpoint**: `POST /api/v1/emulator/{id}/model` (body `{"model": "...", "ram_size": N, "stranded": "refuse|save|discard|keep", "ram_power_on": "random|zero"}`; `ram_power_on` omitted = the mode the current machine was created with)  
**Description**: The request is validated BEFORE the current instance is stopped/removed: an unknown model, unsupported RAM or non-creatable model returns `400` and the current emulator keeps running untouched. A successful switch stops the old instance, creates and starts a new one (different ID) and returns the machine identity block for the new instance.

The cards go along ([slots.md → Model switch](../../../features/slots.md#model-switch)): `slots` in the reply lists the cards `kept` (in their slot, or moved behind an adapter: `zxbus.2 -> edge.2 = soundrive`) and `dropped` (slot, card, reason) and `report` the same lines for people.

The media follow ([media.md → Model switch](../../../features/media.md#model-switch)): each medium goes into the slot with the same id on the new machine, unsaved writes included. `media` in the reply lists the slot ids `attached` (followed), `detached` (no slot, unsaved writes kept) and `closed` (no slot, nothing unsaved). A medium with unsaved writes the new model has no slot for answers `409` (`code: "dirty"`, the media in `stranded`) and changes nothing, unless `stranded` says `save`, `discard` or `keep`.

### 6. Remove Emulator
**Endpoint**: `DELETE /api/v1/emulators/{id}`  
**Description**: Destroy emulator instance  

**Response**:
```json
{
  "status": "success",
  "message": "Emulator removed"
}
```

## Implemented Debug Commands

> **Status**: ✅ Implemented in `debug_api.cpp` (2026-01)

### Execution Control
```
POST /api/v1/emulator/{id}/step              Execute single instruction
POST /api/v1/emulator/{id}/steps             Execute N instructions (body: {"count": N}, 1..10000000; more: 400 with count and max, nothing runs); answers count, executed, instructions_run, frames_run, tstates_run, frame, t, stop {cpu, reason step|breakpoint|stopped, ...}, message
POST /api/v1/emulator/{id}/stepover          Step over CALL instructions
POST /api/v1/emulator/{id}/stepout            Step out of current subroutine (breakpoints skipped)
POST /api/v1/emulator/{id}/skip_until         Fast-forward until PC reaches target (body: {"pc": "0x8000", "max_tstates": N, "breakpoints": false}; true: a breakpoint stops it first, run to a cursor; answers hit, target, max_tstates, stop; ?cpu=gs / ms: that card CPU runs to pc, a breakpoint ends it, answers the card step's reply plus hit)
POST /api/v1/emulator/{id}/card_run_to       A card CPU to a moment (body: {"cpu": "gs"|"ms" (default gs), "until": "cycle"|"int"|"command"|"main_t", "value": N}; the machine paused; answers the card step's reply plus until, hit, target_cycle / target_t, card_cycle, main_t, frame, command)
POST /api/v1/emulator/{id}/run_until         Whole frames until frame-end rules hold (body: {"if"?, "text"?, "screen"?: "changed"|"stable", "stable_frames"?, "event"?, "match"?: "any"|"all", "max_frames"?: 1..200000 (3000), "breakpoints"?: false, "keys"?: a key schedule played from the first frame (a string or a list; replaces a queued one, the rest the run did not reach is dropped), "record"?: true starts a TTD recording first}; answers keys? (played|cut), recording?, met, outcome (met|budget|breakpoint|aborted), frames, frame, pc, ttd_frame?, ms, hit {frame, reasons, text_line?, stable_for?, event_fires?}, text; long-call pool)
POST /api/v1/emulator/{id}/plan/run          A test plan on the paused machine (body: {"plan": {"version": 1, "steps": [...]}} or {"path": "plan.json"}, "out"?: also write the report there): 200 the report {ok, completed_steps, tstates, frames, observations, artifacts, failed_step?, failure?, text}; 400 an invalid plan (nothing ran), 409 running or run control held; long-call pool
POST /api/v1/emulator/{id}/plan/validate     The plan parsed and checked against the machine, nothing run: 200 {ok, valid, steps, expanded_steps, text}; 400 the first error
POST /api/v1/emulator/{id}/invariants/load    Live invariants (body: {"file": "rules.json"} or {"rules": {"version": 1, "rules": [...]} | ".inv text"}): replaces the rules and the violations; 400 a bad rule (nothing armed), 404 no file
GET  /api/v1/emulator/{id}/invariants/list    The rules with their counts: {armed, source, max_violations, violations {total, recorded, dropped, failures}, rules, text}
POST /api/v1/emulator/{id}/invariants/clear   Remove the rules, their taps and the violations
GET  /api/v1/emulator/{id}/invariants/violations?since=&limit=  The records {violations, since, next, records [{index, rule, kind, bug, address, page?, value?, pc, sp, frame, t}], text}
POST /api/v1/emulator/{id}/peephole/start      Peephole hints from executed code (body: {max_sites?, replay?, reset?, profile?: speed|size|both, min_ratio?}): a CPU-step subscriber from now; 400 a value out of range
POST /api/v1/emulator/{id}/peephole/stop       Switch it off (the sites stay readable); /peephole/reset forgets them
GET  /api/v1/emulator/{id}/peephole/status     {active, max_sites, replay, profile, min_ratio, instructions, sites, dropped_sites, text}
GET  /api/v1/emulator/{id}/peephole/report?top=&profile=&min_ratio=&smc=  The findings ranked by T-states saved: {..., smc_sites, total_findings, saved_tstates, findings [{rule, address, page, page_name, label?, instruction, suggestion, why, executions, held, saved_t_each, saved_t, saved_bytes, link?, smc?}], notes, text}
POST /api/v1/emulator/{id}/irq/start           Frame INT event capture (body: {config?: the configuration object or its JSON text, file?, events?: [missed, guard_busy, late], max_events?, late_t?}): 400 a bad configuration, 404 no such file
POST /api/v1/emulator/{id}/irq/stop            Stop the capture (its events stay readable); /irq/reset also zeroes the frame INT counters
GET  /api/v1/emulator/{id}/irq/status          {tracking, accepted_total, raised, accepted, retriggered, missed, missed_by_reason, masked, latency, capture {active, events, max_events, late_t, counts, recorded, omitted, bucket_overflow, guards}, text}
GET  /api/v1/emulator/{id}/irq/report?top=     The status plus events [{index, kind, frame, t, pc, page, page_name, label?, sp, iff1, iff2, im, halted, latency?, guards?}] and locations [{pc, page, page_name, label?, count}], text
POST /api/v1/emulator/{id}/waits/start         Wait accounting, the CPU time in poll loops (body: {max_gap?, sources?: [ft812, tsconf, vdac4_link, port] or "all", ports?: ["0x27AF", "0x00FE/0x00FF"]}): 400 an option that does not parse
POST /api/v1/emulator/{id}/waits/stop          Stop counting (the counters stay readable); /waits/clear zeroes them
GET  /api/v1/emulator/{id}/waits/status        {on, settings, frames, frame_tstates, wait_tstates, wait_share, last_frame_wait_tstates, last_frame_tstates, current_frame_wait_tstates, reads, statuses, untracked_reads, text}
GET  /api/v1/emulator/{id}/waits/report?top=   The status plus top [{source, address, name, reads, wait_intervals, wait_tstates, wait_share, last_frame_wait_tstates, longest_wait_tstates, last_value, pcs [{pc, page, page_name, count, loop_tstates, where?}]}], text (docs/emulator/analysis/waits.md)
POST /api/v1/emulator/{id}/displaylog/start    FT812 display log of the TS-Conf VDAC2 / VDAC4 card (body: {capacity?: events kept, 4096; hazards?: true = also the RAM_G hazard events, kind hazard {host_hazards, copro_hazards, read_blocks, host_write_blocks, copro_write_blocks, first_hazard, writer_count, writers [{address, length, dma, pc?, page?, page_name?, where?}]}}): 409 no card, 400 an option that does not parse
POST /api/v1/emulator/{id}/displaylog/stop     Stop logging (the events stay readable); /displaylog/clear forgets them
GET  /api/v1/emulator/{id}/displaylog/status   {on, capacity, events, dropped, requested {host, coprocessor, state}, applied, changed, unchanged, unscanned, line_swaps, frame_swaps, mid_frame, hold [8], hold_mean, hold_max, hold_max_seq, latency_count, latency_mean_clocks, latency_max_clocks, hz, text}
GET  /api/v1/emulator/{id}/displaylog/list?which=&event=&frame=&max=&vertices=  The shown (or pending) list walked as the drawing does, or the one the log kept for an event / FT812 frame (adds event, list_id, words, shown_from, machine_frame, frame_tact): {which, end, steps, vertices, max_depth, steps_shown [{index, word, text, depth, from_macro?, primitive, handle, cell, translate_x, translate_y, vertex?, x?, y?, vertex_format?, format?, source?, stride?, layout_height?, width?, height?, transform?}], text}
GET  /api/v1/emulator/{id}/displaylog/report?last=  The status plus events_shown [{seq, kind, source, mode, clock, hz, chip_frame, line, list, machine_frame, frame_tact, changed?, unscanned?, mid_frame?, held?, latency_clocks?, list_id?, pc?, page?, page_name?, where?}], text (docs/emulator/analysis/display-log.md)
GET  /api/v1/emulator/{id}/watches           Armed frame watches: {count, watches: [{id, label?, spec, then, once, armed_frame, hits, last_hit?, error?}], text}; armed_frame = the frame of the watch's baseline (the first frame end after arming), 0 before it
POST /api/v1/emulator/{id}/watches           Arm a frame watch (the run_until rules plus "label"?, "then"?: "pause"|"notify", "once"?: true): 201 {id, watch, text}; 400 a bad spec or 16 armed. A hit: watch_hit on debug.events, debug/wait wakes, then=pause pauses (stop reason "watch")
DELETE /api/v1/emulator/{id}/watches/{watch} One watch by id, or "all": {removed: [ids], text}; 404 unknown
POST /api/v1/emulator/{id}/run_tstates       Run N t-states on the run timeline (body: {"tstates": N} or {"count": N}, 1..14000000000; "breakpoints"?: false); more: 400, nothing runs; answers as run_frames
POST /api/v1/emulator/{id}/run_to_scanline   Run until scanline N (body: {"scanline": N})
POST /api/v1/emulator/{id}/run_scanlines     Run N scanlines forward (body: {"count": N})
POST /api/v1/emulator/{id}/run_to_pixel      Run until next screen pixel boundary
POST /api/v1/emulator/{id}/run_to_interrupt  Run until Z80 accepts INT
POST /api/v1/emulator/{id}/run_frame         Run exactly one video frame
POST /api/v1/emulator/{id}/run_frames        Run N video frames (body: {"count": N} or {"frames": N}, 1..200000; "breakpoints"?: false: true lets the first one end the run); more: 400 with count and max, nothing runs, never cut; split-independent (30 + 70 == 100); answers count, frames_run, tstates_run, frame, t, stop {cpu, reason done|breakpoint|stopped, breakpoint_id?, address?, access?}, message, pc, sp, state
GET  /api/v1/emulator/{id}/run_pace          The paced run: {emulator_id, pace: {preset, label, index, unit, count, interval_ms, effective_ms, adjustable, running, ticks, stop_reason, breakpoint?, presets}}
POST /api/v1/emulator/{id}/run_pace          {op: set|next|prev|by|start|stop|toggle|step, preset?, interval_ms?, delta?} -> {status, message, pace, state} (scope run; 409 "Run-control held", 400 for a bad preset / interval)
```

The paced run ([command-interface.md §2.1](./command-interface.md#21-paced-run-and-runs-to-a-place-stream-deck-d1-d2)):
presets `full`, `25fps`, `5fps`, `1fps`, `frame`, `100lines`, `10lines`, `1line`, `1op`; it steps on its own thread
and stops at a breakpoint (`stop_reason`). The `run.state` topic of `/api/v1/ws` carries it as `pace`.

> [!NOTE]
> **Host audio during direct runs.** These commands run at full host speed, not real time. For the run, the
> host audio output (the speakers) gets nothing, on every machine and from every sound source (beeper, AY,
> Covox / Sprinter Covox-Blaster, GS, FM, MoonSound, CD): the same as while paused. The machine computes exactly
> the same samples as at normal speed (TTD stays deterministic), and audio captures (`/audio/capture`) and
> recordings still get them. TTD seek / replay and turbo mode hold the host output the same way. The user's
> master mute is never touched by any of them.
>
> Each hold belongs to the run that took it and ends with it - also when the run fails or throws - so after the
> run, the seek or turbo the host output is free again. `resume` (WebAPI, MCP, CLI, GUI) also checks it: a hold
> whose reason is not in effect at that moment (no direct run on any thread, no TTD replay, no turbo) is a leak
> and is dropped and counted, so a resumed machine is always heard.
>
> `GET /audio/mixer` -> `host_output` shows it:
>
> | Field | Meaning |
> |-------|---------|
> | `held` | `true` while any hold is active |
> | `holders` | active holds by reason: `direct_run`, `ttd_replay`, `turbo`, `unpaced` (all `0` while the machine plays) |
> | `holds_taken` | holds ever taken, by reason |
> | `stale_holds_cleared` | leaked holds a `resume` dropped (should stay `0`; each one is also logged) |
> | `frames_delivered` / `frames_audible` / `frames_held` | emulated frames handed to the speakers / of those, not silent / withheld |
> | `device.drc_target_ms` | the ring occupancy the DRC holds before a frame's sound goes in: 40 ms; with the `lowlatency` feature adaptive, starts at 15 ms, between 6 ms on macOS (10 ms on Linux, 15 ms on Windows) and 40 ms |
> | `device.drc_target_raises` | times the adaptive low-latency setpoint went up (a gap, or a second whose `trough_ms` fell below 2 ms) |
> | `device.drc_trim` | the DRC's current rate trim (±0.005; 0 while disengaged) |
> | `device.name` / `sample_rate_hz` | the host output device and its rate |
> | `device.buffer_ms` / `output_latency_ms` | the device buffer and the latency the OS reports below it |
> | `device.ring_ms` | the ring occupancy now |
> | `device.trough_ms` | the least the device callbacks left in the ring over the last closed one-second window (`null` before the first): the margin against a gap |
> | `device.trough_windows` | windows closed |
> | `device.underruns` | gaps: callbacks that found the ring short after a full one (stays `0`) |
> | `device.ring_overruns` | frames the ring refused (stays `0`) |
> | `device.latency_ms` | ring now + device buffer + output latency |
> | `device.reinits` | times the device was opened again (reroute, `lowlatency` changed on macOS) |
>
> Example: a Sprinter playing music, `POST /pause`, `POST /run_frames {"count":50}`, `POST /resume`. During
> `run_frames`, `holders.direct_run` is `1` and `frames_held` grows by 50. After `resume`, `held` is `false`,
> `holders` is all `0`, and `frames_delivered` / `frames_audible` grow by about 50 a second again.

### Debug Mode
```
GET  /api/v1/emulator/{id}/debugmode     Get debug mode state
PUT  /api/v1/emulator/{id}/debugmode     Enable/disable (body: {"enabled": true})
```

> [!NOTE]
> Enabling any debug subfeature (breakpoints, memorytracking, calltrace) automatically enables the master `debugmode` switch. This ensures debug features work correctly.

### State Inspection
```
GET /api/v1/emulator/{id}/registers           Get CPU registers: main, alternate, index, special (pc, sp, i, r, memptr, q, frame = the emulator frame, t = CPU T in the frame), interrupt (iff1, iff2, im, halted, boundary), flags
PUT /api/v1/emulator/{id}/registers/{name}    Set a register (body {"value":N}): the register table names, memptr / wz, im (0-2), iff1 / iff2 (0-1); 400 out of range
GET /api/v1/emulator/{id}/memory/{addr}       Read memory (?len=N, default 128, max 4096; ?format=hexdump|full|sparse|binary - binary = raw bytes, application/octet-stream, len up to 65536: the whole address space in one request)
GET /api/v1/emulator/{id}/memory/read/{addr}  Read memory (?length=N, default 128, max 65536, wraps at 0xFFFF; ?format=hexdump|full|sparse|binary)
GET /api/v1/emulator/{id}/memory/page/{type}/{page}   Read a physical page window (?offset=&length=, ?filter=sparse; ?format=binary for raw bytes)
PUT /api/v1/emulator/{id}/memory/{addr}       Write memory (body: {"data":[...]} or {"hex":"..."})
GET /api/v1/emulator/{id}/memory/{type}/{page}/{offset}   Read from physical page (?len=N; ?format=binary for raw bytes)

`?cpu=gs` (`ms`: the MultiSound card's General Sound) on `/registers`, `/registers/{name}`, `/memory/{addr}` (GET and
PUT), `/memory/read/{addr}`, `/disasm`, `/memory/map` and `/memory/info`, the body's `cpu` on `/memory/write`: the
sound card CPU's registers, memory, code (from its PC, no labels) and four windows instead of the machine's, in the
same shapes plus `cpu` (`special.card_time` instead of `t`; the windows `{cpu, windows: [{start, size, kind, page,
offset}]}`). A card write lands as the card CPU's would (a ROM / flash window or a NeoGS RAMRO page keeps its bytes):
`bytes_written` / `written` count what landed. 400 for another name, 404 when no card with a CPU is in the slot; an edit in the recorded past forks a TTD branch there
([the sound card CPU](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)).

`?cpu=gs` on `POST /step`, `/steps` (body `count` 1-10000), `/stepover` and `/stepout` steps the card CPU: the
machine resumes until the card's step ends and pauses again. The reply: `stop` (`cpu`, `reason` `step` /
`breakpoint` / `pause` / `timeout`, `cpu_pc`, `breakpoint_id`, `address`, `access`, `main`: where the main CPU parked
with the card - `pc`, `t_in_instruction`, `gap_t`, `frame_end`, `on_boundary` and the instruction's progress
`elapsed_t`, `total_t`, `total_t_alt`, `bus_cycles`, `bus_cycle`, `bus_cycle_index`, `contended`), the card CPU's `pc` and `sp`, `main_pc`, `main_sp`,
`state`; 409 when not paused or a step of that CPU is under way. The step runs the card in tight mode: the main CPU
moves on only as far as the card's time needs, and parks at the start of an instruction; none within 2 s (over / out
5 s) is a `timeout`. The card step's reply also has `card_cycle` (the card CPU's cycle of the ZX frame, as the `gs`
report's `cpu.frame_cycle`), `main_t` (the main CPU's T of the frame) and `frame`.

`POST /card_run_to {cpu, until, value}` runs a card CPU (`gs` by default) to a moment, the machine paused:
`until` `cycle` parks the card at the first instruction boundary at or after card cycle `value` of the ZX frame (a
cycle it already stands at or passed: the next frame's; `value` past the frame's card cycles is a 400); `int` at the
first instruction of the handler of its next accepted interrupt (where an `int` event breakpoint parks); `command`
pauses the machine after the main CPU's next OUT to the card's command port, before the card takes it (`command`: the
byte, in `stop` too; the stop has no `main`); `main_t` runs the main CPU to T-state `value` of the frame (the next
frame's when at or past it; a direct run of at most a frame, `stop.cpu` main). A breakpoint of any CPU on the way ends
it (`hit` false); none of the others within 5 s is a `timeout`. The reply: the card step's plus `until`, `hit`,
`target_cycle` / `target_t`; the message says where it stopped ("Ran cpu gs to card cycle 120000: stopped at card
cycle 120007, #0278"). 400 for no or an unknown `until` or `cpu` main, 409 when not paused or a step is under way.

`GET` / `PUT /debug/selected_cpu` (`{cpu: "main" | "gs" | "ms"}` or `?cpu=`): the CPU the debugger front-ends show,
one per machine, `{cpu, follows}`. A card shown follows the main CPU's steps of the paused machine (step, steps,
`run_tstates`, `run_frames`) in tight mode, so its registers and memory are the ones at the main CPU's moment. 400 for
no name or another one, 404 for a card CPU with no card in its slot.

`GET /debug/targets`: the CPUs a debugger can name now, `{selected, targets: [{cpu, available, card}]}`. `?cpu=` (or
the body's `cpu`) also goes on `GET /debug/snapshot` (`cpu` stays `z80`, `debug_cpu` names the CPU), `POST
/memory/find`, `POST /assemble`, the page reads `GET /memory/{type}/{page}/{offset}` and `GET /memory/page/{type}/{page}`
(a card CPU's own `rom` / `ram` page; a page write is a 400 `not_supported`) and `GET /memory/info`; `/calltrace`,
`/debug/pchist` and `/disasm/page` refuse a card CPU (400 `not_supported`). Every JSON error body (status >= 400) has
`code` beside `error` and `message`: `cpu_unavailable`, `invalid_argument`, `not_supported`, `not_found`, `not_paused`,
`run_control_held`, `revoked`, `refused`, `busy`, `internal` (a handler's own, else one from the status;
[protocol §4.5](../../../inprogress/2026-09-28-debugger-model/protocol.md#45-errors)).

Every `format=binary` answer is the bytes alone (`application/octet-stream`) with the headers `X-Unreal-Space`
(`cpu`, `ram5`, a region name), `X-Unreal-Address` and `X-Unreal-Length`, exposed to browser clients
(`Access-Control-Expose-Headers`). Errors stay JSON with a 4xx status. The JSON formats are unchanged.
PUT /api/v1/emulator/{id}/memory/{type}/{page}/{offset}   Write to physical page (body: {"data":[...],"force":true})
GET /api/v1/emulator/{id}/memory/info         Get memory configuration (page counts, bank mappings)
GET /api/v1/emulator/{id}/memcounters         Memory access statistics
GET /api/v1/emulator/{id}/calltrace           Call trace history (?limit=N)
GET /api/v1/emulator/{id}/disasm              Disassemble Z80 code (?address=&count=, default: PC; ?before=N rows above first, ?snap=1 the address moved to its row start; data rows kind data / cut: docs/emulator/design/debugger/disassembly-window.md)
GET /api/v1/emulator/{id}/disasm/page         Disassemble from physical page (?type=&page=&offset=&count=)
GET /api/v1/emulator/{id}/debug/snapshot      One coherent debugger picture (?disasm=N lines from PC, ?stack=N words, ?memory=space:addr:len repeatable or comma-separated, at most 8): seq, cpu, state, pause {reason, serial (one more at every stop; time travel moves and edits leave it), breakpoint_id, address}, consistency (paused | frame | stopped), regs (= /registers), prev_regs (at the previous stop), pages[], stack, time {frame, t, frame_t, line, dot}, disasm[] (= /disasm lines), memory[] {space, address, length, base64}; 503 when no coherent moment came within 500 ms
POST /api/v1/emulator/{id}/stepout | skip_until | steps | stepover | run_*   Run-control calls: 409 "Run-control held by <surface>" while another surface (GDB) holds the claim (every call that advances the CPU); the long ones run on a pool of 4 threads of their own, so the two HTTP workers keep answering meanwhile (same reply, sent when the call finishes)
GET  /api/v1/emulator/{id}/debug/timeline      The GS debugger's twin timeline (?cpu=gs|ms, span= ±T around NOW (default 60), recent= blocks per lane (64, at most 512), density= ticks (50), client= lease owner (rest), lease_ms= (30000; 0 until released), arm=false reads without a lease, wait_ms= paused: the wait for a coherent moment (500, 0..500; 0: one try, 503 at once - a GUI client)): {available, state, armed, cpu, lanes, now {frame, t, gap_t, main_t, main_frame, card_units, card_cycle}, position, window, recent {main, gs|ms: [{frame, t|units, pc, kind, at, duration_t, duration_units?, open?, text}]}, next, markers [{lane, kind breakpoint|host_port|int|nmi|clock_change, at, ...}], density, revision, text, started_now?, leases?}; paused: the blocks at a coherent moment (503 when none within wait_ms); running: the density only (never a pause); 404 without a card CPU
POST /api/v1/emulator/{id}/debug/timeline/arm  {"on": true|false, "client"?, "lease_ms"?} -> {armed, started_now, leases [{owner, left_ms}]}: take / renew or end a lease; the last release turns the histories it switched on back off
GET  /api/v1/emulator/{id}/debug/pchist        PC history, newest first (?depth=, default 32, at most 1024): {armed, started_now, total, capacity, entries [{address, kind rom|ram|cache, page}]} - one entry per instruction the CPU starts with its window's page; the first read starts recording (it costs nothing until then); POST {"enabled": false|true} stops / restarts it empty; also GET /debug/snapshot?pchist=N
GET  /api/v1/emulator/{id}/debug/wait          Long-poll (?since=seq, default the current one; ?timeout_ms=0..60000, default 10000): answers when the debugger snapshot's seq moves past since (a stop, a run start, a tool edit) or at the timeout -> {seq, changed, state, pause}; no server thread waits
GET  /api/v1/emulator/{id}/debug/event-kinds   The event-kind catalog: every event breakpoint kind and chip register kind, {available, events [{name, id, cpu main|gs (the default CPU), side card|host|machine, fires (it can fire on this machine), requires, description, value?, arg? (what the hit's value byte and arg carry)}], chips [{name, id, first, last, fitted, units?, description}]}; read-only, no topic (the set changes only with the machine). See breakpoints-and-traces §9
GET  /api/v1/emulator/{id}/debug/boards        The device boards: the hand-written ones (source device: gs, neogs*, gs_stats), then one per available device catalog report (source catalog, id = the catalog id: screen, fdc, next-regs, ...; GET /debug/boards/{board}[?values=1] reads one, a catalog board converted on read). See command-interface.md board
POST /api/v1/emulator/{id}/ports/out          A debugger's port write through the machine's decoder (body: {"port": "0x13AF", "value": "0x20"}, numbers or text 0x13AF / #13AF / 13AFh / decimal): every side effect of a CPU OUT (paging, TS-Conf registers, AY, border, a card's port), but no port or memory breakpoint fires, device waits are dropped and TTD keeps it as a tool edit; runs paused, stopped or between two frames of a running machine -> {port, value, moment: paused | stopped | frame}; 503 when no coherent moment came within 500 ms
POST /api/v1/emulator/{id}/memory/find        Search memory for a byte pattern (body: {"pattern_hex": "CD ?? 00" (?? any byte, A? any nibble) | "pattern": [..], "mask_hex": "FF 00 FF", "space": "cpu|ram|ram5|rom2|cache0|<region>" (a device memory by name or alias, GET /memory/regions), "start", "end", "max", "alignment"}); matches: address, page {kind, page} + offset, or region + offset, context_start, context (4 before, the match, 4 after)
GET  /api/v1/emulator/{id}/state/screen        Screen state: video mode, resolution, border, shadow screen, active screen + RAM pages, contention, flash (?verbose=true adds per-screen RAM page + Z80 mapping and decoded #7FFD)
GET  /api/v1/emulator/{id}/state/screen/mode   Video mode: picture format, memory layout, displayed RAM pages, #EFF7/#DFFD/#FF77
GET  /api/v1/emulator/{id}/state/screen/flash  FLASH phase and timing
GET  /api/v1/emulator/{id}/state/screen/digest  Stable screen-content digest (range or banks, border folding; ?mode=active follows the displayed surface)
GET  /api/v1/emulator/{id}/ports             Static port map + live routing flags (which devices answer which ports, under which gates); rows carry semantic `tags` (memory/rom/screen/sound_ay/…), the `latch` live-value binding (p7FFD, p1FFD, pEFF7, pFE = the ULA port, … or null), and for a latched row `latch_value` (last written) with `latch_fields` (decoded: border / mic / ear for #FE, ram_bank / … for #7FFD)
GET  /api/v1/emulator/{id}/state/paging      Unified paging state (P1-2): tagged latch rows with live values + §5.1 decoded bits, 4-bank table with ROM `name`/`role`/`signature` (§5.2 — role≠name is the wrong-ROM signal) and `writable` / `read_write` per window (does a CPU write reach the page, as the mapper decides: ROM, TS-Conf window 0 without W0_WE), `paging_locked`, `trdos_active`; on `PROFI` the `pDFFD` latch decodes to `extended_ram_bank`, `sco`, `worom`, `cpm`, `scr`, `video_512x240` (see [profi-1024.md](../../../hardware/profi-1024.md))
GET  /api/v1/emulator/{id}/video/beam         Current raster position and beam zone; layers[] = the layer pixel under the beam (id, x, x_end, y)
GET  /api/v1/emulator/{id}/video/layout       Current mode's layers (surface, beam window, dots per T) and framebuffer placement (mapped, family)
GET  /api/v1/emulator/{id}/video/pixel        ?x=&y=[&layer=] or ?t= - memory, registers and palette cell behind a pixel (sources[] with space/page/offset/bit_mask/role/z80[], colour_index, rgb, rendered_rgb); at t the border too. TS-Conf: layer 0 = the graphics mode, layer 1 = "tsu" (present while tiles or sprites are on) - the answer's layer names the object ("tsu.s0" / "tsu.t0" / "tsu.s1" / "tsu.t1" / "tsu.s2") with its tilemap word or three SFILE words (space sprite_ram), graphics byte and CRAM cell; a transparent TSU pixel answers available: false
GET  /api/v1/emulator/{id}/video/address      ?page=&offset= or ?z80= - areas[] of every layer the byte feeds (feeds_picture); ?space=sprite_ram&offset= (a sprite attribute word, TS-Conf SFILE word n at 2n) or ?space=palette&offset= (a 16-bit palette cell n at 2n): every pixel drawn with it
GET  /api/v1/emulator/{id}/video/text         [?layer=] - exact text grid of a text mode (ATMTX, ATMTL, TS-Conf text, the Sprinter's text squares): lines[] text/codes/attrs; unavailable in bitmap modes
GET  /api/v1/emulator/{id}/video/changes      [?frames=1|2] - video change log, every machine: per frame the latches at its start, writes[] (t, line, t_in_line, pc, changes {latch: "old -> new"}), tables (palette / mode_table write counts with first / last T)
GET  /api/v1/emulator/{id}/capture/framebuffer ?format=rgba|index&encoding=binary|base64 - the picture as raw pixels (R,G,B,A; the Sprinter's u16 pens with index); X-Width / X-Height headers
GET  /api/v1/emulator/{id}/memory/regions      Device memory regions: declared ones (the Sprinter's 256 KB video RAM "sprinter.vram" / "vram"; TS-Conf palette "tsconf.cram" / "cram" and sprite table "tsconf.sfile" / "sfile", 512 bytes each, word n at offset 2n, low byte first; "rtc.cmos" / "cmos" on every machine with a CMOS clock, a write is a guest write; ZX-Evo "evo-avr.eeprom" / "eeprom", 4 KiB) and every memory time travel records by its engine name ("sprinter.fastram", "gs.ram", "neogs.ram", "neogs.flash", "moonsound.wave", "vdac2.*" read-only, "smuc.eeprom", "evo.flash"): name, aliases, ttd_region, size, pages, writable, write path
GET  /api/v1/emulator/{id}/memory/region/{name} ?offset=&length=&format=hex|data|sparse|binary - read; /memory/page/{name}/{n} reads 16 KB pages of it
POST /api/v1/emulator/{id}/memory/region/{name} {"offset", "hex"|"data"} write through the device's path; {"action": "save"|"load", "path", ...}
GET  /api/v1/emulator/{id}/audio/mixer         Per-device mixer: master + host_output (held, holders / holds_taken by reason, stale_holds_cleared, frames_delivered / _audible / _held) + devices[] (source key, muted, solo, audible, volume, gain_db, peak, active, capturable, channels[] {key, channel, name, muted, solo, audible, volume, gain_db, peak?})
PUT  /api/v1/emulator/{id}/audio/mixer/{source} {"muted", "solo", "volume" | "gain_db"} - one device (master: muted) or channel (ay1.a, gs.3, moonsound_fm.7, ms_midi.10, next_dac.c; solo within its row; applied at the next frame start); POST too
GET  /api/v1/emulator/{id}/audio/mixer/{source} One row (source, name, muted, solo, audible, volume, gain_db, peak, active, channels[]) or channel; 404 when absent
GET  /api/v1/emulator/{id}/audio/levels        Every row's and channel's peak, active, mute, solo, audible, volume (compact; the WebSocket topic audio.mixer pushes the same)
GET  /api/v1/emulator/{id}/state/next         ZX Spectrum Next (also /state/next/regs, /state/next/mmu): machine type and timing, CPU clock, DivMMC, interrupts, CTC, SPI, the NextREG table, the 8K MMU slots
GET  /api/v1/emulator/{id}/state/next/reg-journal ?regs=07,02&sources=nextreg,port,copper,internal&since=&from=&to=&limit= - who wrote which NextREG, when (frame, T, PC), through the NEXTREG instruction, port #253B or the copper; value, previous, name, decoded (NR #02 / #03 / #07)
POST /api/v1/emulator/{id}/next/reg-journal   {"enabled": true|false, "clear": true, "capacity": N} - switch (off by default), clear or resize the NextREG write journal
GET  /api/v1/emulator/{id}/state/next/sd     ?kinds=command,read,write&card=0|1&since=&from=&to=&limit= - the Next SD cards (SDSC/SDHC, protocol state, blocks), the SPI engine and the SD journal: every command with argument and R1, every block read / written, with frame, T and PC
POST /api/v1/emulator/{id}/next/sd-journal   {"enabled": true|false, "clear": true, "capacity": N} - switch (off by default), clear or resize the SD journal
GET  /api/v1/emulator/{id}/bus               the bus analyzer's buses (zc.spi, next.spi, divmmc.spi, neogs.*, ATA ide0 / ide1): devices (an SD card's type, state, timing profile), trace and checks state
GET  /api/v1/emulator/{id}/bus/{bus}/events  ?kinds=select,deselect,byte,early,truncated,command,read,write,reg_read,reg_write,ata_command,data|spi|sd|ata&slot=&since=&from=&to=&limit= - the bus trace, each event with seq, frame, t, pc, source, slot
GET  /api/v1/emulator/{id}/bus/{bus}/findings ?rules=&since=&limit= - the checks' findings (early_access, select_mid_byte, deselect_mid_command, command_while_busy, command_drops_answer, crc_error, dma_collision, ata_data_without_drq, ata_command_drops_data, ata_write_while_busy, dma_register_while_busy) with severity, pc, detail
POST /api/v1/emulator/{id}/bus/{bus}/trace-journal {"enabled", "checks", "clear", "capacity", "protocol_only"} - trace / checks on, off (off by default; protocol_only: no single bytes, data words or status reads); bus "all" for every bus; does not change the machine
GET|POST /api/v1/emulator/{id}/bus/{bus}/sd-timing {"slot", "profile": "ideal|realistic|slow", "seed"} - an SD card's timing profile (POST changes the machine)
GET  /api/v1/emulator/{id}/bus/{bus}/export  ?format=vcd|jsonl&path=&kinds=&since=&limit= - the trace as VCD (SPI wires) or JSON lines; with path written on the emulator host
GET  /api/v1/emulator/{id}/state/next/divmmc ?kinds=map_in,esx_call&since=&from=&to=&limit= - the Next DivMMC (#E3, the automap latch, the DRIVE button), NR #B8-#BB decoded entry by entry and the DivMMC journal: what paged it in and out (fetch address, instant or delayed, #1FF8, RETN, NR #0A / #83, reset) and, for an entry at #0008, the esxDOS call (F_OPEN, F_READ ...) with the registers
POST /api/v1/emulator/{id}/next/divmmc-journal {"enabled": true|false, "clear": true, "capacity": N} - switch (off by default), clear or resize the DivMMC journal
GET  /api/v1/emulator/{id}/state/next/audio  the Next's sound as configured: config, selected_chip, chips (pan, mono, registers, periods, volumes), dac (a-d, left_sum, right_sum)
GET  /api/v1/emulator/{id}/state/next/input  the Next's joystick modes (NR #05 left / right and the port each answers), the NR #0B I/O mode, the Kempston port #1F decoded (selected_by_nr_05 / answers_here), #37, the extended keys held (NR #B0 / #B1) and the pads' MODE X Y Z (NR #B2)
GET  /api/v1/emulator/{id}/state/next/magic-port ?since=&limit= - the magic debug port: enabled, port, mode, bytes, items (the text a program wrote to it)
POST /api/v1/emulator/{id}/next/magic-port {"enabled": true, "port": 255, "mode": "hex|dec|ascii|line", "clear": true} - switch it, choose port and mode, clear the output (off by default)
GET  /api/v1/emulator/{id}/state/next/nmi ?kinds=int_ack,nmi_request&since=&from=&to=&limit= - the Next NMI sources (m1_button, drive_button: would_fire / blocked_by; io_trap: not modelled), in_service, the Multiface, NR #02 bits, the stackless NMI, the reset bits, the interrupts pending / in service by name, and the interrupt / NMI / reset journal
POST /api/v1/emulator/{id}/next/nmi-journal {"enabled": true|false, "clear": true, "capacity": N} - switch (off by default), clear or resize the interrupt / NMI / reset journal
GET  /api/v1/emulator/{id}/state/next/dma    the Next DMA as programmed and running (mode zxn|z80, ports a/b, direction, burst, prescaler, counters, src/dst + src_kind/dst_kind, holds_bus, status; zxnddma + the ddma part on the NEXT-DDMA core: #DF flags, 22-bit src/dst, 2D block, transparent / fill values, Layer 2 X,Y, the board's SRAM range); no side effect on its read sequence
GET  /api/v1/emulator/{id}/state/next/video  layer order, ULA/Layer 2/tilemap/sprites switches, clip windows, transparency, raster, timing
GET  /api/v1/emulator/{id}/state/next/palette ?palette=selected|0-7|name|all&range=0-255 - the 9-bit palettes; no palette index moves
GET  /api/v1/emulator/{id}/state/next/ports  ?port=6B&access=r|w - the internal port enable word (NR #82-#85) and which device answers the port
GET  /api/v1/emulator/{id}/state/next/nextreg ?reg=07&changed=true - one NextREG with decoded bits, or all; no side effect
GET  /api/v1/emulator/{id}/state/next/copper ?from=0&count=64&raw=true - the copper list as a disassembly, control mode, write address (not stepped), pc, around_pc
GET  /api/v1/emulator/{id}/state/next/sprites ?from=0&count=128&all=true - the sprite attributes decoded (visible ones unless all), switches, collision flags (not cleared), pattern memory summary
GET  /api/v1/emulator/{id}/state/next/pixel ?x=105&y=87&sx=0 - the pixel inspector of the last captured frame: winner, colour, per layer why it painted or not and where its byte came from (400 bad query, 409 not a Next / layer capture off / no frame yet)
POST /api/v1/emulator/{id}/next/layer-capture {"enabled": true|false} - switch the per-layer record of the Next screen (on by default); empty body = report: enabled, frames, last_frame, bytes (409 not a Next)
POST /api/v1/emulator/{id}/next/nextreg      {"reg": "07", "value": "03", "door": "nextreg|port|internal"} - write a NextREG through the board's write choke point where nothing else drives the machine (400 bad body, 409 not a Next, 503 no coherent moment in 500 ms)
GET  /api/v1/emulator/{id}/state/sprinter      Sprinter Sp2000 (also /state/sprinter/ports[/lookup], /text): PLD, windows, registers, clock + waits, video, accelerator, sound, Z84C15, BIOS
GET  /api/v1/emulator/{id}/state/sprinter/video   ?page=&all=&squares= - the mode table per square: map (one letter a square), picture_mode / picture_mixed / picture_brief, HOLD, frame, RGMOD, PORT_Y, palettes_used, squares[b][a]
GET  /api/v1/emulator/{id}/state/sprinter/palette ?k=0-7|all|used - pens (n, rgb "#RRGGBB" = R, G, B as video RAM holds them, vram address)
GET  /api/v1/emulator/{id}/state/sprinter/sound/ring  The Covox-Blaster ring: 256 words, play / write index
GET  /api/v1/emulator/{id}/state/sprinter/zx-mode ?deep=0 - the ZX (Spectrum) mode: active, config (options with evidence, best_match file + confidence), launcher (its .ZX text and option table in RAM), clock, frame / INT, rom, paging, ports (decodes + ttd_query)
GET  /api/v1/emulator/{id}/state/sprinter/pld-journal ?kinds=&since=&from=&to=&limit=&source=live|ttd - who changed the PLD setup, when (frame, T, line, PC), ttd_queries
POST /api/v1/emulator/{id}/sprinter/pld-journal   {"enabled": true|false, "clear": true} - switch / clear the PLD journal
GET  /api/v1/emulator/{id}/state/sprinter/bios    BIOS images, the one loaded (CRC-32), the configured one, start options
POST /api/v1/emulator/{id}/sprinter/bios          {"bios": "3.04|3.06|3.07|<file>", "fast_start", "accel_int_suspend", "reset": true} - select; the image loads at the reset
GET  /api/v1/emulator/{id}/video/temporal     ZX DLSS de-flicker status: algorithm ("" = off), active, inactive_reason, applicable, correcting, showing_processed, video_delay_frames, video_delay_ms, audio_extra_delay_frames, processed, corrected_frames, written, shown_raw, late, restarts, last_ms, average_ms, shown_frame and last_frame {pattern, period2..period5, field, field_stage, whole_paper, scene_average}, algorithms[], default_algorithm (fields: command-interface.md, video temporal)
PUT  /api/v1/emulator/{id}/video/temporal     {"algorithm": "mod-tpgwafsd"} switches it on, "" or "off" switches it off (POST too); answers the new status; 400 {error, message, algorithms[]} on an unknown name or a bad body
GET  /api/v1/emulator/{id}/frame_cost         Per-frame halt/run cost accounting (with waits on: last_frame.tstates_wait / tstates_work, waits {...})
GET  /api/v1/emulator/{id}/state/audio/ay      AY/SSG chips overview (core DeviceState report), active_chip (the one the ports talk to), each chip's latched_register
GET  /api/v1/emulator/{id}/state/audio/ay/{n}  One AY/SSG chip, registers and channels decoded, latched_register (+ name), selected
GET  /api/v1/emulator/{id}/state/audio/fm      TurboSound FM board latches + both YM2203 summaries (404 without TSFM)
GET  /api/v1/emulator/{id}/state/audio/fm/{n}  One YM2203 FM half: mode, timers, channels, operators, envelopes, key-on
GET  /api/v1/emulator/{id}/state/audio/gs      General Sound / NeoGS: mailbox, page, DAC channels, card CPU, "neogs" block (404 without a card; ?ram=1 adds the #4000-#7FFF window)
GET  /api/v1/emulator/{id}/state/audio/gs/zxdma?last=N&since=S  NeoGS ZX-DMA trace: a row a byte the host moved (seq, frame, host_t, card_time, direction, card_address, page, value, wait, host_pc, dropped), last_seq, text; recorded while the GS port trace captures (404 without a NeoGS)
GET  /api/v1/emulator/{id}/state/audio/gs/analysis?cpu=gs|ms  The card CPU analysis state: enabled, recording (bound), memory_bytes, cell_bytes, decay, card_resets, text (404 without a card or on the lightweight GS)
GET  /api/v1/emulator/{id}/state/audio/gs/coverage?cpu=&space=rom|ram&page=&ranges=&raw=1  Code / data log per physical page (exec, operand, read, write, jump, sub, dac, written), the firmware's handlers executed, the reads of never-written RAM with PC, text
GET  /api/v1/emulator/{id}/state/audio/gs/heatmap?cpu=&channels=&recent=&frames=&cells=&format=base64|hex|none  RAM heat map per channel (fetch, read, write, dac, sd_dma, zx_dma) and the ranges touched in the last N frames, text
POST /api/v1/emulator/{id}/control/audio/gs/analysis  {"action": "status|on|off|reset|release", "cpu": "gs|ms", "decay": 0-255}: the switch (off by default, free while off); 400 bad action or not available, 404 no card
GET  /api/v1/emulator/{id}/state/audio/covox   Covox / SoundDrive: fitment, ports this model decodes, Beta-128 shared ports, DAC latches (404 without Covox)
GET  /api/v1/emulator/{id}/state/audio/moonsound        MoonSound OPL4 overview: NEW/NEW2, latches, mix, wave memory, keyed channels (404 without the card)
GET  /api/v1/emulator/{id}/state/audio/moonsound/{part} part=fm: 18 FM channels, timers, register banks; part=pcm: 24 wavetable slots, envelopes
GET  /api/v1/emulator/{id}/state/audio/multisound ZX-MultiSound: slot, options, fit, shadowed built-ins, CPLD latches, ym.chips[2] {ssg: the AY chip report, fm: the TSFM chip report}, saa, gs (the GS report), dac[4], midi summary; 404 without the card
GET  /api/v1/emulator/{id}/state/audio/midi     MIDI line + SAM2695: parts[16] (program, preset, volume, pan, voices, keys / notes sounding), polyphony, effects, counters, bank; 404 without a synthesizer
POST /api/v1/emulator/{id}/control/audio/midi   {"action": "panic"}: every voice stops (a TTD live input); 404 without a synthesizer, 409 while a TTD replay owns input
GET  /api/v1/emulator/{id}/state/audio/channels  Audio overview (DeviceState::AudioChannels): beeper (peak, active, muted), AY tone generators, GS / Covox subsets, master (muted, sample_rate_hz, channels, bit depth), mixer[] devices
GET  /api/v1/emulator/{id}/state/devices       The device catalog: {available, reports[{id, title, available, summary, route, cli, script, mcp}]}, the reports this machine has; ?all=1 the absent ones too, with description (why)
GET  /api/v1/emulator/{id}/state/fdc           Beta Disk WD1793: registers, status bits, FSM, signals, drives, command history (404 without Beta Disk)
GET  /api/v1/emulator/{id}/history             Device histories by registry id: mode, limit, counts, stream (../debugger/device-history.md)
GET  /api/v1/emulator/{id}/history/{device}    One history: stats + records (?last=N); ?since=S: the first N records numbered after the cursor S, each with its seq, + next_since, missed, restarted (../debugger/device-history.md#reading-after-a-cursor)
POST /api/v1/emulator/{id}/history/{device}/config  {"mode": "off|ring|capture", "limit", "stream", "stream_limit", "filter": "side=host out=true"}
POST /api/v1/emulator/{id}/history/{device}/clear
POST /api/v1/emulator/{id}/history/{device}/pause   Hold: nothing recorded, the records kept (/resume goes on)
GET  /api/v1/emulator/{id}/state/ide           IDE board: scheme, latches, both units' task file and command, CD sense (404 without a board)
GET  /api/v1/emulator/{id}/state/cdaudio       CD drives' audio: disc and tracks, status (11h-15h), head (LBA, MSF, track, index), play range, page 0Eh volume, mixer row (available=false without a CD drive)
POST /api/v1/emulator/{id}/cdaudio/{verb}      CD audio control: status | play (track, to | lba, frames | msf, end) | pause | resume | stop | volume (left, right, route, sotc) | mixer (volume, mute, solo); drive picks the drive. 409 recording / no-disc / not-playing, 404 no-cd-drive
GET  /api/v1/emulator/{id}/state/tsconf        TS-Conf machine: build (vdac, vdac_ver, blt2 - [MISC] TS_VDAC), memory map (+ fm_maps raw), video (mode, geometry, TSU, the engine's line with t0_gpage / t1_gpage), interrupts, DMA (live and programmed addresses, ctrl decoded), clock, sys_config / cache_en, SD, regs[72] = the register file as last written (404 on other machines)
GET  /api/v1/emulator/{id}/state/tsconf/tsu    TS-Conf TSU objects and palette for debug views: t_config, tilemap_page, sprite_page, tile_layers[] (t0 / t1: enabled, draw_tile_zero, graphics_page, x_offset, y_offset, palette bits), sprites[] (all 85 descriptors: active, leap, layer s0 / s1 / s2, x, y, width, height, flips, tile, bitmap_x, bitmap_y, palette, words[]), active_sprites, cram[] (256 cells: value, rgb) (404 on other machines)
GET  /api/v1/emulator/{id}/vdac4/state         TS-Conf VDAC4 board (Tang + ESP32-S3) [?log=N recent ESP log lines, default 50, max 256]: tang {personality (ts / loading / ft / q2), armed, esp_host, ram_g_3mb, ft_cfg, q2 {frames, latched, commands, words, bad_words, bad_command, mark, width, height, queued, busy_ms, swap_wait_ms, overflows}}, esp {phase, ms, boots, boot_nonce, last_step, last_error, resources, clock_restarts, clock_offset_us, psram_free, cores[{name, size, usercode}]}, data {files[{app, name, size, index}], open, reading, requests, repeats, failures, bytes, longest_ms, usb {ready, open, reads, bytes, ms, failures, cache {open, opens, reads, read_bytes, writes, write_bytes, kept, failures, ms}}}, app {running, module, name, version, command_first, command_last, error}, link {pending_from_z80, pending_to_z80, send_blocked, bad_checksums, resyncs, dropped_frames}, packets {count, recent[]}, audio {input_rate, output_rate, queued, underruns, dropped, sound}, threads {esp_thread, ft_thread, ft_draw_thread, ft_draw_threads, esp_latency_ms, esp_jobs, esp_threaded_jobs, esp_waits, esp_wait_ms, esp_job_ms, ft_ops, ft_reads, ft_apply_ms, ft_producer_wait_ms, ft_owner_waits, ft_owner_wait_ms}, log[]; 409 "No VDAC4 Board" with the reason. Never parks the emulation thread (safe to poll)
GET  /api/v1/emulator/{id}/vdac4/esp/memory    VDAC4 ESP memory, read-only [?address=A (32-bit, 0x hex)&size=N (default 16, max 4096)&app=1 (A is an address of the running app's ELF image)]: {address, size, app, hex}; 400 bad range / no app / unmapped, 409 no board
GET  /api/v1/emulator/{id}/state/profi         ZX Profi board chips: port_map, ppi8255, pit8253, usart8251 (404 with the reason on other machines)
GET  /api/v1/emulator/{id}/state/rtc           CMOS clock: chip, ports, time base, time, registers A-D, alarms, cell dump (404 with the reason without one)
GET  /api/v1/emulator/{id}/state/execution     Execution arbiter: phase, intent and who set it, main loop, the command holding the CPU, queue, claim, counters, driver_violations
POST /api/v1/emulator/{id}/control/session     Open an automation session {client, surface webapi|mcp, lease_seconds 60}: returns session (send it as X-Unreal-Session); takes over another client's implicit session (took_over names it), never an explicit one; 409 held_by_other {holder} / revoked_cooldown (retry: false)
GET  /api/v1/emulator/{id}/control/session     Who holds run control (surface, client, peer: where it connects from, implicit, lease_seconds_left, holder), since when, clients in a re-take cooldown; yours, and session (the id) only for the asker's own implicit session
DELETE /api/v1/emulator/{id}/control/session   End the session in X-Unreal-Session; without it (or with one that holds nothing) the asker's own implicit session; released: false + message (who holds it) otherwise
     (a change refused by the automation gate: 409 held_by_other {message: who holds it and how to resolve it, holder: {surface, client, peer, implicit, lease_seconds_left}}; an implicit holder is taken over by an explicit take; a session header that does not hold the instance is no pass, the gate applies)
     (a debugger client - X-Unreal-Source: debugger on every request, on a WebSocket at its upgrade: unreal-debugger --connect, unreal-tui-debugger[-tsconf] - is the user's own hands like the GUI: its changes open no session, block neither the GUI nor the other debuggers, every client sees them on the topics; while any session holds the instance they are refused 409 held_by_other, as the GUI is locked)
     (any request with X-Unreal-Session of a session the user took back at the GUI: 409 revoked_by_user, retry: false - stop, do not retry)
     Companion clients (a paired device acting as the user's hands, docs/inprogress/2026-10-16-companion-client/protocol.md):
     with Authorization: Bearer <token> a change opens no session (no remote control at the GUI, no lock); any action
     within the companion's scopes (run, input, media, machine, rewind, debug, takeback); 403 companion_forbidden
     {required_scope} out of them, 409 held_by_session {holder, take_back} while a session holds the machine, 409
     not_now for a step / direct run / register write while it runs, 401 companion_unknown for an unknown token
POST /api/v1/emulator/{id}/control/take-back   A companion with the takeback scope ends the session holding the machine (as the GUI's Take back control); 409 nothing_held
POST /api/v1/emulator/{id}/control/allow-again A companion with the takeback scope lifts the re-take cooldowns (as the GUI's Allow again)
GET  /api/v1/companions                        Companions (id, name, device, scopes, source, paired_ms, last_seen_ms) and pending pairings; never a token or a code
DELETE /api/v1/companions                      Revoke every companion
POST /api/v1/companions/pairings               A device asks to pair {name, device, scopes}: 202 {pairing_id, code, expires_in}; from this host (loopback, no Origin) approved at once, else the user allows it at the GUI; 503 pairing_unavailable without a GUI
GET  /api/v1/companions/pairings/{pid}         Poll: pending | approved (token, once) | denied | expired; DELETE cancels
GET  /api/v1/companions/me                     The companion (with its token): scopes, per instance state, who holds control (can_act, can_take_back) and actions {name: {available, scope, reason}} - what it may do now; DELETE unpairs itself
GET  /api/v1/companions/events                 WebSocket: the token on the handshake or {"op":"auth"}; then hello (= me), and each changed instance entry (op emulator / emulator_gone), revoked; instead of polling me
GET  /api/v1/companions/{cid}                  One companion by id or name; DELETE revokes it
GET  /api/v1/emulator/{id}/state/network       Network adapters: card ports, W5300 registers and sockets, virtual network (leases, sockets, guest servers, counters, recent activity), expansion slots (slots[]: a UART card's uart / peer / esp or modem - a Hayes modem's mode, call, DCD / RI / DSR / CTS, settings, counters, journal; SprinterSerial's second UART in channel_b), a serial port's modem peer in com.modem; 404 without an adapter
POST /api/v1/emulator/{id}/keyboard/route      {"route": "auto|matrix|ps2|both"} - where host and injected keys go (ZX matrix, PS/2 controller of a ZX-Evo / ATM Turbo 2+, both); 409 while TTD records. GET /keyboard/status shows host_route
POST /api/v1/emulator/{id}/network/config      {"card": "none|zxnetusb|zxwifi|atm2ioesp (a list with ',')", "atm2ioesp": "at|espnet|...", "atm2ioesp_address": "0xF0|0xF8", "host_access": true, "dns_mode": "host", "hosts": "name=ip,..", "forwards": "tcp:host:guest,..", "remote_access": true, "connect_timeout_ms": n, "com_port": "loopback|tcp:host:port|serial:dev[,baud]|espnet[,baud]|at[,firmware][,baud]|none", "zx_wifi": "at|espnet|...", "com_modem_lines": false, "esp_chip": "esp32|esp8266|esp8266-at221|esp8266-at222", "isa1_peer": "at|modem[,guest port]|loopback|tcp:host:port|serial:dev[,baud]", "isa2_peer": "...", "isa1_peer_b": "... (SprinterSerial COM2)", "isa2_peer_b": "...", "modem_phonebook": "5551234=host:port,...", "avr_firmware": "baseconf|base2010..base2023|ts|ts2013|ts2016-02|ts2016-04", "kbc_firmware": "none|v22-7..v41", "zifi": "none|at[,firmware]|zifi-native[,s3|esp01s]|loopback|tcp:host:port|serial:dev[,baud]"} (remote_access: the host listeners of guest servers bind 0.0.0.0 (true, default: the LAN can connect) or 127.0.0.1 (false); alone it keeps every connection; state: settings.remote_access, virtual_network.listen_address; zifi: TS-Conf / ZX-Evo TS firmware, the ZiFi board's ESP, state block zifi; com_port: the machine's own serial port, the ZX-Evo AVR's, the ATM Turbo 2+ keyboard controller's RS-232 or the ZX Profi v5's 8251 (state: machine_serial); zx_wifi: the ZX-WiFi card's 16550; replaceIfIncompatible / dryRun / mediaDisposition as for /slots) - change [NETWORK] settings: a card value that changes the ZX-bus cards (zxnetusb, zxwifi) is a slot change applied by a restart (owner decision Q11; the reply is the slot change envelope with plan, restart.emulatorId and network {cardChange, settingsApplied, note}; 409 refused with the plan without replaceIfIncompatible), the other keys go to the restarted machine; without a card change they apply in place (status accepted); 409 while a TTD recording you started runs or the machine is in recorded history (status recording); a background (black box) session ends instead; remote_access alone is always accepted
GET  /api/v1/emulator/{id}/rtc/cells?start=&count=   CMOS cells as the guest reads them (peeked): {start, count, bytes[], hex}
POST /api/v1/emulator/{id}/rtc/cells           {"start": n, "bytes": [..]} - write like the guest; answers the cells read back
GET  /api/v1/emulator/{id}/state/isa           ISA slots (Sprinter): summary (one line per slot), #9FBD latch (value, a19_a14, aen, reset), window 3 (mapped, slot, space, page), slots[] (slot, page_io, page_mem, configured, card, enabled + why, resources (I/O ranges, memory windows, IRQ, irq_route, DMA), z80_access (the page / latch / #1FFD path), not_fitted, summary_line, the card's own fields (the ZX-bus adapter's zx_bus: the General Sound / NeoGS behind it - personality, ports #B3 / #BB / #33, cpu_addresses, status flags, machine_reset, reset_held / reset_pulses; or why its ZX-bus is empty), irq_line (the slot's IRQ line: driver, level, PIO port B bit and setup, pending / under service, reaches_cpu), counters incl. irq_rises / irq_falls / irq_pio_requests / irq_acknowledged / irq_service_ends), pio_port_b, irq_summary, conflicts; 404 on other machines
GET  /api/v1/emulator/{id}/state/isa/journal?last=N   The ISA access journal (512 entries): frame, t, pc, slot, access (read / write / stall), space, isa_address, cpu_address, what (the card's register name), value; event "irq" entries for the interrupt lines (edges, PIO requests, acknowledges, RETI), also in irq_events (their own 128-entry ring: a card that is polled does not flush them)
GET  /api/v1/emulator/{id}/network/frames      The Ethernet gateway's frame capture (last 256, both ways): ?link=isa2.eth, last=N, format=json|pcap; JSON frames[] (index, frame, direction, port, length, summary, hex)
POST /api/v1/emulator/{id}/network/frame       {"link": "isa2.eth", "hex": "..."} - a frame towards a card at the next frame boundary (a tool edit while TTD records)
POST /api/v1/emulator/{id}/control/isa         {"action": "io_read|io_write|io_peek|mem_read|mem_write|mem_peek|reset|latch|journal_clear|journal_on|journal_off", "slot": 1|2, "address": "#30A", "value": n} - one ISA cycle at a 20-bit address (an empty slot reads #FF), a RESET DRV pulse or a latch write; a tool edit while TTD records
GET  /api/v1/emulator/{id}/state/contention    Memory contention: rule, switch, effective, interface, I/O rule, contended slots, per-kind waits (debug mode)
GET  /api/v1/emulator/{id}/state/interrupts    Frame INT pulses: tracking, raised, accepted, retriggered, missed by reason, masked, latency
```

The ZX DLSS de-flicker blends frames that flicker between two pictures (a
"gigascreen" effect) into one steady picture before it is shown. It looks at
the frames that follow, so while it is on the picture is shown later by the
algorithm's look-ahead and the sound is delayed by the same extra amount:
`mod-tpgwafsd` (the default) gives `video_delay_frames` 7 (about 143 ms on a
Pentagon) with the default A/V delay of 2, and `audio_extra_delay_frames` 5.
Emulation itself is not delayed. The same status is CLI `video temporal`,
Lua / Python `video_temporal()`, MCP `capture_media` `temporal_status`.

```
GET  /api/v1/emulator/{id}/video/window       GUI window display settings: backend (gpu / software), gpu_available, gpu, renderer (gl / vulkan), renderers[], renderer_active, crt, crt_profile, crt_profiles[], blending, blending_frames, blending_weights, blending_decay, smooth_motion, effects_device, present_policy, display_rate, lip_sync_offset_ms, present {presenter (metal / dxgi / gl-timed / vulkan / gl / software), fixed_display, vrr, vrr_support {state (yes / no / unknown), reason}, sync {mode, reason}, refresh_hz, clock (audio / emulated / latch / none), low_latency (the frame on screen shown at once by the feature lowlatency: error_ms is the hand-over to the screen, late and lead_ms judge nothing), timed_at (screen: a native presenter's screen times; paint: the software screen's paints of new frames, error_ms paint time minus the time asked for, no screen times; "": none), timing {delay_clamped (the sound comes later than the screen holds its frames: the picture leads it), max_delay_ms, clamped_frames, early, carried, cuts, carry_ms}, presented, shown, dropped, repeated (new frames whose picture repeated the one on screen: not uploaded, not presented on the GPU screen, not painted on the software screen), late, beat {frames, off (outside the beat pattern)}, lead_ms, error_ms, sound_offset_ms {p50, p99}, gpu_wait_ms, gpu_ms {smooth, smooth_cpu, picture: {p50, max, longest, measured}}, smooth {mode, device, game, frames, pictures, renders, blended, interpolated, motion_fields, on_device, held_flicker, lite, stepped_down, too_slow, behind, starved}, display {state, reason, hz, original_hz, machine_hz}}, emulator (the instance the window shows), fullscreen, view (full | screen | content), views[], scale (1..4; 0 resized by hand / maximized / full screen), integer_scale, toolbar, status_bar, hud, hud_theme, hud_themes[], hud_notices {id: bool}, osd_keyboard, osd_keyboard_picture, osd_keyboard_pictures[], osd_keyboard_style, osd_keyboard_styles[], next_layers, next_layers_mode, next_layers_shown {ula, layer2, tilemap, sprites}
PUT  /api/v1/emulator/{id}/video/window       any of {"gpu": bool, "renderer": "gl"|"vulkan", "crt": bool, "crt_profile": "basic", "blending": bool, "blending_frames": 2..5, "blending_weights": "equal"|"exponential", "blending_decay": 0.1..0.9, "smooth_motion": "off"|"blend"|"interpolate"|"interpolate-lite"|"auto", "effects_device": "gpu"|"cpu", "present_policy": "auto"|"vrr"|"vsync", "display_rate": "keep"|"match", "lip_sync_offset_ms": -200..200, "fullscreen": bool, "view": "full"|"screen"|"content", "scale": 1..4, "integer_scale": bool, "toolbar": bool, "status_bar": bool, "hud": bool, "hud_theme": "retro_zx", "hud_notices": {"ram-page": false} (or "hud_notice.<id>": bool), "osd_keyboard": bool, "osd_keyboard_picture": "pentagon2plus", "osd_keyboard_style": "photo"|"schematic"|"hybrid", "next_layers": bool, "next_layers_mode": "layers"|"composed"|"winner", "next_layers_shown": {"sprites": false} (or "next_layer.<name>": bool)} (POST too); applied the way the View menu does, answers the settings after the change; a custom shader is `"crt_profile": "shader:<name>"` (offered when the host has a GPU; needs `gpu` on, in the same request or before: 409 unavailable otherwise); the window's display, not the machine: no control session opened or needed; 400 bad-parameter, 409 no-window (headless) / unavailable (gpu without OpenGL, a keyboard picture on a machine without one), {error, kind}
GET  /api/v1/emulator/{id}/video/window/crt_params        the active CRT profile's parameters: {profile, kind (preset | profile | none), parameters [{name, description, value, initial, minimum, maximum, step}]}
PUT  /api/v1/emulator/{id}/video/window/crt_params        {values: {name: number}, steps: {name: steps}, reset: true | name | [names]} (POST too): reset, then set (clamped), then move by a dial's steps; answers the parameters; 400 an unknown name (lists them), 409 no-window / unavailable (a profile without parameters)
POST /api/v1/emulator/{id}/video/window/crt_params/reset  every parameter back to its initial value
GET  /api/v1/emulator/{id}/video/viewport                 the overscan frame and its crop: {overscan, overscan_available, viewport (full | symmetric | standard | screen_only | custom), viewports[], framebuffer, display, video_mode, crop {x, y, width, height}}; the machine's, answers headless too
PUT  /api/v1/emulator/{id}/video/viewport                 {"viewport": "standard" | "next" | "prev" | ...} (POST too); a crop other than full needs overscan on (409 unavailable); answers the report + changed; changes the picture, not the machine: no control session
POST /api/v1/emulator/{id}/video/window/record         GUI window recording (the picture as drawn, CRT and all, + the on-screen keyboard) through ffmpeg: {"path", "keyboard": "default"|<picture id>, "codec": "prores"|"h264", "audio": true (the machine's sound, frame for frame), "fps" (left out = the machine's rate; only with audio false), "scale": 1..4, "hardware", "engine": "native"|"ffmpeg", "fit", "picture_height": 0..4320 (the CRT drawn at that height), "width", "height", "layout": "below"|"side", "transfer": "auto"|"picture"|"nv12"|"yuv444" (what ffmpeg gets: the window's picture, scaled by ffmpeg, or the frame at the file's size as NV12 / planar YUV444; auto, the default: nv12 where the file is 4:2:0 anyway, yuv444 for a 4:4:4 encoder up to 1080p)}; answers {recording, path, keyboard, frames, width, height, fps, audio, sample_rate, audio_samples, transfer (as asked, or "nvenc": the NV12 frames go to NVENC in process on Linux / Windows, ffmpeg only muxes at the end)}; 409 no-window / unavailable, 400 bad-parameter
GET  /api/v1/emulator/{id}/video/window/record         its status, the same fields
POST /api/v1/emulator/{id}/video/window/record/frames  {"frames": N}: a paused machine runs N frames, each one recorded before the next (every frame whatever the load); adds "ran"; 409 not-paused / unavailable / run-control-held
POST /api/v1/emulator/{id}/video/window/record/stop    closes the file (waits for ffmpeg, muxes the sound in). Recipe: .recipe/media/window-recording.md
```

The window belongs to the GUI, which registers it with the core; headless every call answers 409 `no-window`. The
same settings are CLI `video window`, Lua / Python `window_display()` / `window_display_set()`, MCP `capture_media`
`window_display` / `window_display_set` (and the `crt_params` / `viewport` verbs beside them); screenshot
`source=window` shows their effect. `PUT /state/screen/overscan` answers the `viewport` it set too.

The device reports (AY, FM, GS, Covox, MoonSound, FDC) are built once in the core
(`core/src/emulator/state/devicestate.h`) and are byte-for-byte the same
data the CLI, Lua, Python and MCP return — see
[command-interface.md §3.3](./command-interface.md#33-device-state-reports-ay--ssg-turbosound-fm-beta-disk-fdc)
for the field list. The three screen reports come from the same core
(`DeviceState::Screen` / `ScreenMode` / `ScreenFlash`, fields in
[command-interface.md §6.6](./command-interface.md#66-screen-configuration)); `/state/screen` keeps `is_128k` and `display_mode`, and
`/state/screen/mode` its per-mode flags (`eff7_16col`, `eff7_hwmc`, `eff7_512`, `overscan`,
`profi_hires`, and `framebuffer` / `raster` / `sprinter_modes` / `video_mode_brief`), now built by `DeviceState::ScreenMode`
so CLI, Lua and Python carry them too. `/state/screen/digest` is `DeviceState::ScreenDigestReport` (on the Sprinter
the default and active modes hash its video RAM: `active_surface.memory = "vram"`); `/audio/capture` takes
`"source"` (a mixer key) to record one device. Every endpoint also has an active-emulator form without
`{id}` (`/api/v1/emulator/state/audio/fm`, `/api/v1/emulator/state/fdc`).

### Labels & Symbols
```
GET    /api/v1/emulator/{id}/labels            List labels (filters: ?module=&type=&bank=&from=&to=&active=)
POST   /api/v1/emulator/{id}/labels            Add label (body: {"name", "address", "type", ...})
DELETE /api/v1/emulator/{id}/labels            Clear all labels
GET    /api/v1/emulator/{id}/labels/resolve    Resolve by name or address (?name= or ?address=): exact label, aliases at the address, nearest below/above
GET    /api/v1/emulator/{id}/labels/{name}     Get label by name
DELETE /api/v1/emulator/{id}/labels/{name}     Remove label
PUT    /api/v1/emulator/{id}/labels/{name}     Update label (body: {"address", "type", ...})
```

### Assembler & Source Listings
```
POST /api/v1/emulator/{id}/assemble            Assemble Z80 source (body: {"code", "address", "write": false})
POST /api/v1/emulator/{id}/listing/load        Load sjasmplus debug info: .lst or .sld, its pair beside it too (body: {"path"})
GET  /api/v1/emulator/{id}/listing/status      What is loaded, the device's pages, the build's bytes against memory
GET  /api/v1/emulator/{id}/listing/source_at   Source line of the byte at an address in the page mapped there (?address=, default: PC; ?context=5)
POST /api/v1/emulator/{id}/listing/step_line   Run until the source line changes (body: {"max_tstates": N})
POST /api/v1/emulator/{id}/listing/run_to_line Run to first code byte of a line (body: {"line": N})
```

The bodies and refusals come from one layer, `SourceControl` ([command-interface §7.4](command-interface.md#74-source-listing-commands)):
a line is `{line, file, has_code, address, address_end, size, page, source, column, column_end, macro_file,
macro_line, data, check, stale}`; `stale` is true when the bytes in memory are not the build's. Nothing loaded is 409
`No listing loaded`, an address no line covers 404, an unreadable file 400.

### Screenshots

```
GET /api/v1/emulator/{id}/capture/screen?area=full|screen&format=png|gif&source=presented|live|window&path=<file>
GET /api/v1/emulator/{id}/capture/framebuffer?format=rgba|index&encoding=binary|base64   (raw pixels of the same frame)
```

`capture/screen` is a screenshot of the **presented frame** (the finished, tear-free frame the window shows, a couple of frames behind the machine, more with ZX DLSS). `area=full` (default) is the whole frame with its border (352x288 on a Spectrum, 736x288 on the Sprinter, the whole picture of an FT812 card, e.g. 1024x768); `area=screen` is the working picture the frame's own geometry names (the paper of a Spectrum, the graphics window of a TS-Conf, the whole FT812 picture; on a hires mode it can be the whole frame, then both give the same image). `format=png` (default, lossless) or `gif` (256 colors). `path=` (alias `filename=`) writes the image on the server (folders are created) instead of returning it. `mode=full|screen` is a deprecated alias of `area`; the pair must not disagree. `source=presented` (default) is the frame above; `source=live` is the frame as drawn right now (no present delay, no ZX DLSS): a running machine's emulation thread copies it at the end of its next frame (409 `no-frame` if none arrives within 1 s), a paused machine is read directly and the answer adds `frame.beam {line, tstate}` and `frame.partial` (the beam stopped inside a frame drawn per T-state). The master of a ZX-Poly group answers with the group's composed display frame (`frame.source: composed`, 2x, the working picture 512x384).

`source=window` is the picture as the unreal-qt window draws it: the shape it gives the frame (its own 4:3 for the VDAC2's FT812 picture), the CRT shader and the HUD, in display pixels, letterbox excluded; the answer adds `window` (`viewport`, `picture`, `device_pixel_ratio`, `backend`). Only for the instance the GUI shows and `area=full`; headless or another instance is 409 `no-window`. The core only declares the interface (`IWindowViewProvider`); the GUI registers the grab.

```bash
curl -s "http://localhost:8090/api/v1/emulator/$EMU/capture/screen" | jq 'del(.data)'
# {"status":"success","format":"png","area":"full","width":352,"height":288,"size":2331,
#  "crop":{"x":0,"y":0,"width":352,"height":288},
#  "screen_window":{"x":48,"y":48,"width":256,"height":192},
#  "source":"presented",
#  "frame":{"width":352,"height":288,"mode":"Pentagon128K","source":"native","frame_number":4711}}
curl -s "http://localhost:8090/api/v1/emulator/$EMU/capture/screen?area=screen&path=scratch/shot.png" | jq .
```

The answer always says what it is: `frame` (size, video mode, `source` `native` or `external` for a video card's picture, the emulated `frame_number`), `screen_window` (the working picture inside the frame) and `crop` (the returned image's rectangle inside the frame). Errors are JSON `{error, message, kind}`: 400 `bad-parameter` (an unknown `area`, `mode` or `format`: the message lists the allowed words; or `area` and `mode` disagree), 404 `not-found`, 409 `no-frame` (no frame presented yet), 500 `bad-geometry` / `encode-failed` / `io-failed`, 503 while the emulator shuts down. The same screenshot is on every surface: CLI `capture screen`, Lua `screenshot{}`, Python `capture_screen()`, MCP `capture_media` screenshot, Qt Tools > Save Screenshot As. See [command-interface.md](./command-interface.md).

**One layer of a Next frame** - `GET /capture/screen?layer=ula|layer2|tilemap|sprites|ids` (`composed` is the ordinary screenshot above) answers with the layer of the LAST COMPLETED frame of a ZX Spectrum Next, exactly as it was drawn: the screen records the layers while it draws, per line segment, so copper bars, split screens and palette tricks are right (a re-render from the registers of the request would not be). `ula` includes the border and LoRes; the PNG has alpha 0 where the layer does not paint (`alpha=false` flattens those pixels onto the fallback colour NR #4A and makes the image opaque); `format=rgba` returns the raw R G B A bytes (640 x 512 x 4) instead of a PNG; `ids` colours every pixel by the layer that won it and the answer carries the `legend` (`id`, `name`, `colour`). The geometry is the 640x512 grid of the screenshot (at (32, 32) of its 720x576 frame; (40, 48) on the Pentagon timing), so a layer image overlays the composed screenshot pixel for pixel at that offset. The answer adds `layer`, `alpha`, `frame {sequence, frame_number}` (the n-th frame recorded; the emulator frame it was) and no `crop` / `screen_window`. 400 `bad-parameter` (unknown layer, format or alpha; `area` other than full), 409 `not-next`, `layer-capture-off` (POST `next/layer-capture {"enabled":true}`) or `no-frame` (on, but no frame completed yet; a paused machine answers from its last frame). `GET /capture/next-layers` returns `ula layer2 tilemap sprites ids` of the same frame in one JSON (`layers.<name> {size, data}`, `legend`). The record is on by default (ini `[NEXT] LayerCapture=on|off`, cost about 4 % of a frame, 3.1 MB); `POST /next/layer-capture` switches it. CLI `capture screen --layer=`, Lua `capture_screen_layer()`, Python `capture_screen_layer()`, MCP `capture_media` screenshot with `layer`.

### Analysis & Capture
```
POST /api/v1/emulator/{id}/coverage/start      Activate coverage analyzer (body: {"keep": false})
POST /api/v1/emulator/{id}/coverage/stop       Deactivate (data retained)
POST /api/v1/emulator/{id}/coverage/clear      Clear collected data
GET  /api/v1/emulator/{id}/coverage            Coverage summary (executed count, ranges)
GET  /api/v1/emulator/{id}/coverage/gaps       Executed ranges and gaps (?start=&end=&max=)
POST /api/v1/emulator/{id}/coverage/export     SkoolKit code execution map (body: {"format": "skoolkit-map", "start", "end", "path", "merge"})
POST /api/v1/emulator/{id}/ay/log              AY log control (body: {"action": "start|stop|clear", "capacity"})
GET  /api/v1/emulator/{id}/ay/log              Get AY log entries (?count=&offset=); the face of the AY device history (/history/ay)
POST /api/v1/emulator/{id}/audio/capture       Audio capture control (body: {"action": "start|stop|clear", "seconds"})
GET  /api/v1/emulator/{id}/audio/capture/status   Capture state and level statistics
GET  /api/v1/emulator/{id}/audio/capture/result   Captured samples (?format=wav&path=... to export)
POST /api/v1/emulator/{id}/video/record        Video recording control (body: {"action": "start|stop|pause|resume|toggle|status", "preset", "mode": "single|multi|audio", "container",
                                               "format", "filename", "fps", "scale", "region",
                                               "audio": "aac" (optional, default video only), "video_bitrate", "audio_bitrate",
                                               "profile": "native|1080p|1440p|4k" (a fixed frame, h264/h265 only),
                                               "acceleration": "auto|hardware|software"})
GET  /api/v1/emulator/{id}/video/record/status    Recording state, stats and the audio track (audio_codec,
                                               audio_sample_rate, audio_channels, audio_samples_recorded, audio_duration; profile, acceleration)
GET  /api/v1/recording/presets                  The core's recording presets (id, title, mode, format, container, audio, bitrates, fps, scale)
GET  /api/v1/recent[?kind=]                     The files opened lately (snapshot, tape, disk, rzx, image, cd), newest first
DELETE /api/v1/recent[?kind=]                   Forget them (open one: POST /api/v1/controllers/actions/media.open_recent)
```

#### Disassembly Response

Each instruction entry contains the following fields (optional fields are omitted when not applicable):

| Field | Description |
| :--- | :--- |
| `address` | Z80 address of the instruction (first prefix/opcode byte) |
| `bytes` | Instruction bytes as uppercase hex string |
| `mnemonic` | Formatted disassembly. When a label exists for a jump/call/memory target, both the label and the address are printed: `call TEST_ROUTINE (#8010)` |
| `size` | Instruction length in bytes (1-4, includes prefixes) |
| `label` | Label at the instruction address itself, if any |
| `target` | Resolved jump/call target address (JR/DJNZ targets are computed as `address + size + signed offset`). Omitted for indirect jumps (`jp (hl)`/`jp (ix)`/`jp (iy)`) unless runtime registers were available to resolve them |
| `targetLabel` | Label at `target`, if any |
| `displacement` | Signed IX/IY displacement (`-128..127`) for indexed instructions; requires runtime registers |
| `effectiveAddress` | Effective address (`IX+d`/`IY+d`) for indexed instructions; requires runtime registers |
| `effectiveAddressLabel` | Label at `effectiveAddress`, if any |

`/disasm` decodes with live runtime context (registers and memory), so runtime-dependent fields are populated. `/disasm/page` performs static decoding from a physical page, so `displacement`/`effectiveAddress` are omitted there.

**Example:**
```json
{
  "instructions": [
    {"address": 32768, "bytes": "CD1080", "mnemonic": "call TEST_ROUTINE (#8010)", "size": 3, "target": 32784, "targetLabel": "TEST_ROUTINE"},
    {"address": 32771, "bytes": "DD46FB", "mnemonic": "ld b,(ix-#05)", "size": 3, "displacement": -5, "effectiveAddress": 65531, "effectiveAddressLabel": "BUFFER_END"},
    {"address": 32774, "bytes": "18F8", "mnemonic": "jr TEST_START (#8000)", "size": 2, "target": 32768, "targetLabel": "TEST_START"}
  ]
}
```

#### Physical Page Types
- `ram` - RAM pages (0-255)
- `rom` - ROM pages (0-63)
- `cache` - Cache/SIMM pages (0-3)
- `misc` - Miscellaneous pages (0-3)

#### Memory Write Request
```json
{
  "data": [0x00, 0x01, 0x02],
  "force": true
}
```
Or use hex string format:
```json
{
  "hex": "00 01 02 03",
  "force": true
}
```
> **Note**: `force` is required for ROM writes.

While a time-travel (TTD) recording runs, a memory write (`PUT /memory/{addr}`) and a physical page write (`PUT /memory/{type}/{page}/{offset}`) record a `debugger_edit` marker, a replay barrier, and briefly pause a running emulator for the edit so the recording sees it. No marker is written when no recording runs.

### Analysis layers

The L0 access facts, the L1 code behaviour and the L2 structure of the [analysis layers](../../analysis/analysis-layers.md)
(`analysis_api.cpp` over the shared core handler `analysis::Execute`; OpenAPI tag `Analyzers`). Every answer carries
`text`, the CLI's lines; refusals are `{"error", "message"}` with 400 (unknown option, bad value), 404 (no such label,
no routine there), 409 (`explain` at level `counters`, a build already running, no recording, `cancel` with no
build, `query` / `export` before a build, a file `export` cannot write), 503 (no tracker, no TTD engine).

```
POST /api/v1/emulator/{id}/analysis/start     {level?: "facts"|"counters", mode?: "z80"|"physical", record?: bool}: status
POST /api/v1/emulator/{id}/analysis/stop      the facts stay readable (a recording start made stops): status
GET  /api/v1/emulator/{id}/analysis/status    {state, level, mode, frame, recording, facts {allocated, bytes,
                                               z80_bytes_touched, pages}, l1 {progress, ready}, text}
POST /api/v1/emulator/{id}/analysis/build     {frames?, from_frame?, from_tinframe?, to_frame?, path?,
                                               wait?: ms <= 30000}: the L1 build job (a window: one stage,
                                               analysis-layers.md#stages-and-windows)
                                              {sessions: ["a.ttd", "current"], ignore_readers?: "5B00-5BFF"}:
                                               one L1 over several recordings, a depacker's reads left out
                                               (analysis-layers.md#several-sessions)
                                              {job, state, bundle, progress, ready, text}; async: true instead
                                              of wait answers 202 with the job (Jobs below); trace, experiment
                                              and cover take async too
POST /api/v1/emulator/{id}/analysis/cancel    cancel the running build: {job, state, text}
GET  /api/v1/emulator/{id}/analysis/explain?address=$80BC[&page=ram:3][&what=auto|routine|byte]
                                              routine (L1 ready, auto or what=routine): {what: "routine", address,
                                               routine {entry, page, kinds, ...}, sheet_bytes, text: the fact sheet}
                                              byte (what=byte or no L1): {what: "byte",
                                               address, mode, bank | page, label, accessed, kinds, kinds_mask,
                                               first_frame, last_frame, last_reader, multi_reader, last_writer,
                                               multi_writer, written {distinct, min, max}, counters, text}
GET  /api/v1/emulator/{id}/analysis/query?kind=records&range=8000-83FF&limit=20
                                              L2 claims: kind all (default) | conflicts | a region kind (code, data,
                                               text, buffer, init_table, records, variable, pointer_table,
                                               handler_table, ...); {kind, range, regions [{start, end, page, size, kind,
                                               detector, confidence, status, label, title, stride, count, ...}] |
                                               conflicts [{a, b}], count,
                                               truncated, text}
POST /api/v1/emulator/{id}/analysis/export    {format: ctl|skool|fields|geometry|layout|symbols|map, path?,
                                               ranges?: "5900-59FF,8000-FFFF", width?: 1..64}: the L2 draft
                                              {format, entries, bytes, ranges, path, content (no path), text}
POST /api/v1/emulator/{id}/analysis/gallery   {address?, kind?: all|font|sprite|tile|screen|level_map, scale?: 1..8,
                                               path?, limit?}: the L2 graphics; no address: {regions [...], count,
                                               truncated, text}; an address (or a label): the region starting there
                                               (else covering it) drawn as a PNG {region, width, height, frames,
                                               scale, bytes, mime_type, png (base64; empty with a path), path, text}
GET|POST /api/v1/emulator/{id}/analysis/findings  {op?: list|add, kind?, status?, range?, limit?, format?: table|markdown|
                                               jsonl, path?; add: claim, evidence?, by?, title?}: the L3 findings
                                               register {count, total, by_kind, by_status, findings [...], content, text}
GET|POST /api/v1/emulator/{id}/analysis/review    {op?: next|list|show|resolve, id?, verdict?: ok|wrong|skip, label?,
                                               title?, comment?, by?, experiment? (a spec object), ranges?, limit?}:
                                               the review queue {item, sheet, sheet_bytes, queue | items | finding, text}
POST /api/v1/emulator/{id}/analysis/experiment  {spec: an object or an array (or their JSON text), path?, parallel?,
                                               finding?, keep_branches? (asked | observed | all), run?}: runs on muted
                                               clones {results [...], observed, refuted, errors, workers,
                                               peak_concurrency, seeks, micros, branches_kept, branch_run, text}; a
                                               kept experiment becomes a TTD branch of this instance (result.branch)
POST /api/v1/emulator/{id}/analysis/cover      {budget?, per_branch?, frames?, parallel?, limit?, ranges?}: directed
                                               coverage {candidates, tried, flipped, attempts, new_code, branches [...],
                                               text}
POST /api/v1/emulator/{id}/analysis/trace      {path, from_frame?, from_tinframe?, to_frame?, to_tinframe?,
                                               max_cycles?, kinds?, pc?, addresses?}: the CPU access trace of a window, written to path
                                               (kinds / pc / addresses: a filter, only these records)
                                               {path, from_frame, from_tinframe, to_frame, to_tinframe, instructions,
                                               cycles, fetches, reads, writes, ports, bytes, truncated, text}
```

### Memory markup

What each byte is (code, data, text, sprite, ...) by layer, bundle < runtime < analysis < profile < user: the
[memory markup](../../../inprogress/2026-11-05-software-metadata-profile/README.md) (`markup_api.cpp` over the shared core handler `markup::Execute`; OpenAPI tag `Analyzers`).
Every answer carries `text`, the CLI's lines; refusals are `{"error", "message"}` with 400 (unknown option, bad
value), 404 (no such label or profile), 409 (nothing to save, no program to key a new profile), 503 (`save-profile` in
a process without software profiles: only unreal-qt keeps them). Addresses: `$8000`, `#8000`, `0x8000`, `8000h`,
decimal or a label. A WebSocket `call` runs the same routes; the topic `debug.markup` pushes the layers' counts.

```
GET    /api/v1/emulator/{id}/markup?range=8000-80FF | from=&to=, layer=?, limit=? (200, <= 4096)
                                              the CPU range (default the 64K): {from, to, revision, count, truncated,
                                               spans [{from, to, kind, layer, source, title, confidence, start}],
                                               anchors ["$8000", ...] (instruction starts known), comments [{address,
                                               layer, text}], text}; layer: only the spans that layer wins
GET    /api/v1/emulator/{id}/markup/layers   {layers [{layer, source, claims, entries, comments}] lowest first,
                                               runtime: facts | facts-physical | coverage | none, revision, text}
PUT    /api/v1/emulator/{id}/markup          {range | from, to?, kind, title?, cpu?}: the user layer marks the range
                                               on the pages mapped now (cpu: true on the CPU addresses)
                                               {from, to, kind, cpu, revision, text}
DELETE /api/v1/emulator/{id}/markup?range= | from=&to=   the user layer forgets its claims there
PUT    /api/v1/emulator/{id}/markup/comment  {address, text?}: the user layer's comment (empty text removes it)
DELETE /api/v1/emulator/{id}/markup/layers?layer=user   empty a layer (user by default; analysis: back to the
                                               last L2 build)
POST   /api/v1/emulator/{id}/markup/save-profile  {profile?, analysis?: "all" | "code,sprite" | [kinds],
                                               confidence? (700), keep?}: the user layer and the analysis claims
                                               chosen into the memory section of the profile named, else the matched
                                               one, else a new user game profile keyed by the loaded program; the
                                               user layer is emptied unless keep (or the profile does not lie over
                                               the machine) {profile, path, created, applied, regions, comments,
                                               added_regions, added_comments, skipped, saved_user_claims,
                                               saved_comments, saved_analysis_claims, kept_user_layer, text}
```

### CPU time profile

The [CPU time profile](../../analysis/cpu-profile.md) (`profile::Execute`, the CLI's `cpuprofile`): every answer has
`text`; refusals are 400 (bad option or value), 404 (no such mark), 409 (not possible now), 503 (no debug manager).
The reads also take a POST with a JSON body.

```
POST /api/v1/emulator/{id}/cpuprofile/start   {stack?, beam?, frames?, ring_kib?, stream?, reset?}: the CPU held for
                                              the switch; the status
POST /api/v1/emulator/{id}/cpuprofile/stop    the status (the counters stay readable)
POST /api/v1/emulator/{id}/cpuprofile/reset   a fresh window, marks dropped
POST /api/v1/emulator/{id}/cpuprofile/mark    {name, drop?}: a baseline for since=
GET  /api/v1/emulator/{id}/cpuprofile/status  {active, settings, frames, tstates, instructions, acknowledges,
                                              routines, pages, depth, discontinuities, frames_kept, marks, text}
GET  /api/v1/emulator/{id}/cpuprofile/report?since=&top=&sort=self|inclusive|calls&callers=&beam=
                                              {window, routines [{name, entry, page, kinds, self, inclusive,
                                              self_permille, calls, callers, notes, ...}], text}
GET  /api/v1/emulator/{id}/cpuprofile/frames?last=&top=   {frames [{frame, tstates, routines [[id, self, incl]]}],
                                              names, text}
POST /api/v1/emulator/{id}/cpuprofile/export  {format: kit|json|entries|sym|ann, path?, since?}: written to path or
                                              answered in content
```

### Settings Management
```
GET  /api/v1/emulator/{id}/settings            All settings, grouped (io_acceleration, disk_interface, audio) plus turbo_mode, speed, effective_speed, turbo_active, turbo_audio
GET  /api/v1/emulator/{id}/settings/{name}     One setting value (fast_tape, turbo_tape, fast_disk, turbo_mode, speed, turbo_audio, turbo_active, trdos_traps, audio_rate, ...)
PUT  /api/v1/emulator/{id}/settings/{name}     Update a setting (body: {"value": ...})
```

Settings are per-instance and runtime-only — nothing is written to the ini.

**Speed and turbo.** The same switches as CLI `setting speed` / `setting turbo_audio` and Lua/Python `set_speed` / `get_speed`:

| Setting | Value | PUT answers |
| :--- | :--- | :--- |
| `speed` | Host speed multiplier `1`, `2`, `4`, `8` or `16` (a JSON number, or a decimal or `"0x.."` string). The emulated machine runs N times faster; applied at the next frame. `GET /settings/speed` also lists `allowed`. | 400 for any other value. 409 for anything but `1` while a TTD recording runs. A change on a stopped or loaded TTD session drops that session's history (frame timing is part of the recording); re-selecting the current speed changes nothing. |
| `turbo_mode` | Bool: run as fast as the host allows (the `turbomode` feature). | 409 for `true` while a TTD recording runs. |
| `turbo_audio` | Bool: keep generating audio (at a raised pitch) in turbo mode. Off by default. Applied at once if turbo is running. | — |
| `effective_speed` | Read-only number: host `speed` x the machine's own hardware turbo (TS-Conf 3.5/7/14 MHz, Scorpion, ATM). Only `speed` is locked to 1 while TTD records; a guest switching its hardware turbo (Wild Commander does, around SD I/O) moves this one, and wall-clock speed stays 1x. | 400 (read-only). |
| `turbo_active` | Read-only bool: the engine runs unthrottled right now, because of `turbo_mode` or because turbo tape is warping a load. | 400 (read-only; switch turbo with `turbo_mode`). |

```json
PUT /api/v1/emulator/{id}/settings/speed
{"value": 4}
// -> {"name": "speed", "value": 4, "message": "Speed multiplier set to 4x (applied at the next frame)", "emulator_id": "..."}
```

`fast_tape`, `turbo_tape` and `fast_disk` in `GET /settings` show the state in effect: they read as `false` while TTD holds them off (see Feature Management below).

**audio_rate** controls the core audio sample rate — the rate the DSP stack
and every capture/recording run at. The value is one of 44100, 48000, 88200,
96000, 176400, 192000 or `"auto"`:

```json
PUT /api/v1/emulator/{id}/settings/audio_rate
{"value": 96000}          // pin: overrides even a connected audio device
{"value": "auto"}         // release: follow device rate > [SOUND] CoreRate > 44100
```

- Applied at the next frame boundary; deferred while a recording is in progress.
- Unsupported values fail with HTTP 400.
- Same switch everywhere: CLI `setting audio_rate`, Lua/Python `set_audio_rate`.
- `POST /video/record` has no audio-rate option — pin via this endpoint first
  when a recording must be stamped with a specific rate:
  `PUT /settings/audio_rate {"value":48000}` → `POST /video/record {"action":"start"}`.

`GET /settings` returns the audio group alongside the others:

```json
"audio": { "audio_rate": "auto", "core_rate_hz": 44100 }
```

The live core rate is also visible in `GET /state/audio/channels` →
`master.sample_rate_hz` (it follows the pin).

### Feature Management
```
GET      /api/v1/emulator/{id}/features          Every feature with its state in effect
GET      /api/v1/emulator/{id}/feature/{name}    One feature (id or alias)
PUT|POST /api/v1/emulator/{id}/feature/{name}    Enable/disable (body: {"enabled": true})
```

The list carries `id`, `alias`, `enabled`, `description` and `mode` per feature. MCP: `emulator_manage` `features` /
`feature` (`name`, `enabled`). The Kempston mouse (`kempstonmouse`, on by default) answers `#FADF` / `#FBDF` / `#FFDF`;
`PUT /feature/kempstonmouse {"enabled": false}` frees those ports for a program that reads `#DF` itself.

The features, their aliases and defaults are listed in [command-interface.md §5](./command-interface.md#5-feature-management--configuration). Time-travel debugging holds some features off: `fastdisk` while a recording runs, history is replayed, or the machine sits in history; `fasttape`, `turbotape` while history is replayed or the machine sits in history (the engine's recording keeps them: the tape trap is a recorded edit). A held feature reads as `enabled: false` in both GET routes. Enabling it answers **409 Conflict** (`{"error": "Conflict", "message": "Cannot enable 'turbomode' while TTD recording is active or history is being replayed"}`); an unknown feature answers 404 with `available_features`; a body without `enabled` answers 400. Disabling always succeeds.

### Breakpoints
```
GET    /api/v1/emulator/{id}/breakpoints                   List all breakpoints
POST   /api/v1/emulator/{id}/breakpoints                   Add breakpoint
DELETE /api/v1/emulator/{id}/breakpoints                   Clear all
DELETE /api/v1/emulator/{id}/breakpoints/{bp_id}           Remove specific
PUT    /api/v1/emulator/{id}/breakpoints/{bp_id}/enable    Enable
PUT    /api/v1/emulator/{id}/breakpoints/{bp_id}/disable   Disable
GET    /api/v1/emulator/{id}/breakpoints/status            Last triggered breakpoint info (+ last_triggered_hit_count)
POST   /api/v1/emulator/{id}/breakpoints/hits/reset        Hit counters to 0 and per-hit records emptied ({"id": N}: one; no id: all)
GET    /api/v1/emulator/{id}/breakpoints/{bp_id}/hits      ?cpu=&from=&limit=: the counts and the per-hit record of a
                                                           breakpoint that only counts ({stop: false, hit_log: N,
                                                           hit_log_keep: "first"|"last"} on POST; default the first
                                                           1000 hits): {hit_count, match_count?, log {capacity, keep,
                                                           total, stored, dropped, oldest} | null, hits [{index, hit,
                                                           frame, t, pc, address, value?, kind, cpu_time?}],
                                                           first_index, more, next_from?}; never pauses the machine
GET    /api/v1/emulator/{id}/breakpoints/active?select=    Is a selection on (all, an id, a kind, group:<name>)
PUT    /api/v1/emulator/{id}/breakpoints/active            {select, active: true | false | "toggle"}: switch a selection
POST   /api/v1/emulator/{id}/breakpoints/remove            {select}: remove a selection
GET    /api/v1/emulator/{id}/breakpoints/export?cpu=&select= The user breakpoints of every CPU (or one CPU / a
                                                           selection) as the JSON document {format:
                                                           "unreal-ng-breakpoints", version: 1, breakpoints}
POST   /api/v1/emulator/{id}/breakpoints/export            {path, cpu?, select?}: write it to a file -> {ok, path, count}
POST   /api/v1/emulator/{id}/breakpoints/import            The document, or {document | path, replace?, cpu?, select?}:
                                                           all or nothing -> {ok, imported, removed, skipped, ids
                                                           [{index, cpu, id}]}; 400 / 404 {code, errors [{index, code,
                                                           message}]} ([format](../debugger/breakpoints-and-traces.md#11-import-and-export))
GET    /api/v1/emulator/{id}/breakpoints/groups            The groups: {groups: [{name, total, active, ids}]}
PUT    /api/v1/emulator/{id}/breakpoints/{bp_id}/group     {group}: move to a group ("" / "default": back)
PUT    /api/v1/emulator/{id}/breakpoints/{bp_id}/note      {note}: the annotation ("" clears)
PUT    /api/v1/emulator/{id}/breakpoints/{bp_id}/condition {condition, dialect?}: set or ("" ) clear a condition
```

A selection names the user's breakpoints only: `all`, an id, a kind (`exec`, `read`, `write`, `mem`, `port`, `in`,
`out`, `nextreg`, `nextreg_read`, `nextreg_write`, `beam`, `copper`, `magic`, `keyboard`) or `group:<name>`; the body
may give `id`, `kind` or `group` on its own instead. A keyboard breakpoint is `POST /breakpoints {"type": "keyboard",
"key": "space", "on": "press" | "release" | "both"}` (`key` "any" or none: any key): it stops on the first keyboard
read that sees the key change. Each route is a WebSocket `call` too; a change is pushed as `breakpoints_changed`.

```
```

#### Add Breakpoint Request
```json
{
  "type": "execution|read|write|rw|port_in|port_out|port|nextreg_write|nextreg_read|nextreg|beam|copper",
  "address": 32768,
  "address_end": 33023,
  "page": {"kind": "ram", "page": 32},
  "slot_only": false,
  "port_mask": 255,
  "hits": ">=5",
  "condition": "A == 7",
  "condition_dialect": "c",
  "note": "optional annotation",
  "group": "optional group name"
}
```

Everything but `type` and `address` is optional (the debugger protocol's Breakpoint fields):

| Field | Meaning |
|:--|:--|
| `address_end` | Range end, inclusive. A range costs the hot path what one address costs, however many there are. |
| `page` | `{kind: ram \| rom \| cache, page}` (or the text `"ram32"`): a **physical** breakpoint on that page at offset `address & #3FFF`. It fires through whatever slot shows the page: TS-Conf code paged into `#C000` or `#8000`, the 128K's RAM 5 at `#4000` and `#C000`. With a range, the range stays inside the page. 400 for a page the machine does not have. |
| `slot_only` | With `page`: only through the slot of `address` (the old "while page X is at this address"). |
| `port_mask` | Ports: matches when `(port & port_mask) == (address & port_mask)`; `255` catches `#FE` on any high byte. |
| `doors`, `value`, `value_mask` | ZX Next `nextreg*` only: `address` is the register (`address_end` a range); `doors` a comma separated list or array of `nextreg` (the NEXTREG instructions), `port` (OUT `#253B`), `copper` (a copper MOVE), default all (a read always comes through the port); `value` stops only on that byte, `value_mask` compares only those bits (default `255` with a value). The reply and the list carry `doors`, `value`, `value_mask`. |
| `hc` | ZX Next `beam` only: `address` is the line of the copper's counter (NR #64 applied), `hc` the pixel clock in the row (0..511, default 0). A `copper` breakpoint takes `address` = list index (0..1023), `address_end` a range. |
| `hits` | `"5"` stops on the 5th hit only, `">=5"` from the 5th on, `"%5"` every 5th. Every matching access is counted (`hit_count`). The same as `hit_mode` (`always` / `equal` / `at_least` / `multiple`) + `hit_target`. Stepping on from the breakpoint the machine stopped at is not counted again. |
| `stop` | `false`: the breakpoint only counts its hits (`hit_count`) and never stops; memory, port, event and chip register breakpoints (400 for the others). The reply and the list carry `stop`. |
| `condition`, `condition_dialect` | Memory and port breakpoints: stop only when the expression holds (`"VAL == 0"`, `"(VAL & 7) == 2"`, `"A == 7 && M(#5C3A) != 0"`); the Unreal order and decimal numbers (hex `#FF`, `$FF`, `0xFF`), `condition_dialect` `"c"` for C's precedence ([the language](../../../features/conditional-breakpoints.md)). A bad condition is 400 with the reason and the column, nothing is added. The reply and the list carry `condition` in the canonical form, `match_count` (every match; `hit_count` then counts the matches where it held, and `hits` works on them) and, after a run-time failure, `condition_error` (the breakpoint is skipped, never stops; enabling it or a new condition clears it). `PUT .../condition` changes it later (404 for an unknown id, 400 keeps the old one). |

Errors (400) name the problem: a range ending before it starts, a page range leaving its page, a missing
page, a mask on a memory breakpoint, a hit policy without a target. The reply and the list carry
`address_end`, `page` + `slot_only`, `port_mask`, `hit_mode`, `hit_target` and the live `hit_count`.

`note` and `group` (optional) are stored with the breakpoint and echoed in the reply; a group is created
on use (default `default`). Adding a breakpoint that already exists returns its id and applies them to it.

### Script callbacks

A Lua or Python script registers a [callback](../../../features/script-callbacks.md) (`on_tap`, `on_breakpoint`,
`on_game_event`); a remote client cannot (a function lives in a script), but it lists and manages them, with the
semantics of Lua's `callbacks()`, `callback_resume`, `callback_remove` and `callback_policy`:

```
GET    /api/v1/emulator/{id}/callbacks                     {count, hooks?, callbacks: [...]}: every callback with its statistics
POST   /api/v1/emulator/{id}/callbacks/{cb_id}/resume      A suspended one active again, fresh statistics (409: disabled)
DELETE /api/v1/emulator/{id}/callbacks/{cb_id}             Remove it and its tap (the script is not told)
PUT    /api/v1/emulator/{id}/callbacks/{cb_id}/policy      {policy: suspend | disable | ignore | unpaced}
```

A callback has the Lua table's fields: `id, on` (`tap`, `breakpoint`, `game_event`), `owner` (`lua`, `python`),
`label, target` (`"tap write #5C78 if MDT == 0"`, `"breakpoint 3"`, `"event died"`), `breakpoint`, `event`,
`policy, state` (`active`, `suspended`, `disabled`), `reason`, `budget_us, ring, pending, hits, dropped, calls,
errors, overruns, total_us, max_us, p99_us`, `last_overrun_frame` / `last_overrun_us` (after an overrun) and
`last_error` (after an error); a frame or sync hook also has `mode` (`frame`, `sync`; else `deferred`), `aborted`
and `instructions`; the optional ones are absent until they apply. With hooks the list has `hooks`: `{unpaced,
unpaced_spans, last_frame_us, max_frame_us, frames_over_share, frame_share_percent}`. Resume and policy answer
`{status, message, callback}`, remove `{status, message, id, removed}`; an unknown callback is 404, a bad id or
policy 400 (`unpaced` for a deferred callback too). Each route is a WebSocket `call`; a change is pushed as `callbacks_changed` on `debug.events`. The
changing routes pass the automation gate as the breakpoint routes do.

### Analyzers
```
GET    /api/v1/emulator/{id}/analyzers                       # List all analyzers
GET    /api/v1/emulator/{id}/analyzer/{name}                 # Get analyzer status
PUT    /api/v1/emulator/{id}/analyzer/{name}                 # Enable/disable analyzer
GET    /api/v1/emulator/{id}/analyzer/{name}/events          # Get semantic events
DELETE /api/v1/emulator/{id}/analyzer/{name}/events          # Clear events
POST   /api/v1/emulator/{id}/analyzer/{name}/session         # Session control (activate/deactivate)
GET    /api/v1/emulator/{id}/analyzer/{name}/raw/fdc         # Get raw FDC events
GET    /api/v1/emulator/{id}/analyzer/{name}/raw/breakpoints # Get raw breakpoint events
```

**Example - List Analyzers**:
```bash
curl http://localhost:8090/api/v1/emulator/{id}/analyzers
```
Response:
```json
{
  "emulator_id": "550e8400-...",
  "analyzers": [
    {"id": "trdos", "enabled": false}
  ]
}
```

**Example - Enable TRDOSAnalyzer**:
```bash
curl -X PUT http://localhost:8090/api/v1/emulator/{id}/analyzer/trdos \
     -H "Content-Type: application/json" \
     -d '{"enabled": true}'
```

**Example - Get Events**:
```bash
curl http://localhost:8090/api/v1/emulator/{id}/analyzer/trdos/events?limit=50
```
Response:
```json
{
  "emulator_id": "550e8400-...",
  "analyzer_id": "trdos",
  "events": [
    {"timestamp": 1234567, "type": 1, "formatted": "[0001234] TR-DOS Entry (PC=$3D00)"}
  ],
  "total_events": 47
}
```

**Example - Session Control (Activate)**:
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/analyzer/trdos/session \
     -H "Content-Type: application/json" \
     -d '{"action": "activate"}'
```
Response:
```json
{
  "emulator_id": "550e8400-...",
  "analyzer_id": "trdos",
  "action": "activate",
  "success": true,
  "message": "Session activated"
}
```

> [!NOTE]
> Session control actions:
> - `activate` - Activates analyzer and clears event buffers for fresh session
> - `deactivate` - Deactivates analyzer and closes session

**Example - Get Raw FDC Events**:
```bash
curl "http://localhost:8090/api/v1/emulator/{id}/analyzer/trdos/raw/fdc?limit=5"
```
Response:
```json
{
  "emulator_id": "550e8400-...",
  "analyzer_id": "trdos",
  "total_events": 96,
  "showing": 5,
  "events": [
    {
      "tstate": 15386112,
      "frame_number": 22725,
      "pc": 16075,
      "sp": 65320,
      "af": 6172,
      "bc": 2057,
      "de": 23802,
      "hl": 23802,
      "command_reg": 0,
      "status_reg": 32,
      "track_reg": 1,
      "sector_reg": 14,
      "data_reg": 9,
      "system_reg": 0,
      "iff1": 1,
      "iff2": 1,
      "im": 1,
      "stack": [91, 62, 155, 1, 147, 62, 9, 2, 134, 30, 97, 94, 33, 2, 66, 19]
    }
  ]
}
```

> [!IMPORTANT]
> **JSON Format**: All values are JSON numbers (not hex strings) for programmatic use.
> - PC, SP, registers: numeric (e.g., `"pc": 16075` = 0x3ECB)
> - Stack bytes: array of numbers (e.g., `[91, 62, ...]`)
>
> **Raw FDC Events** include:
> - Full Z80 main registers (AF, BC, DE, HL)
> - FDC register snapshot (command, status, track, sector, data, system)
> - 16-byte stack snapshot for call chain reconstruction
> - Timing (tstate, frame_number)

**Example - Get Raw Breakpoint Events**:
```bash
curl "http://localhost:8090/api/v1/emulator/{id}/analyzer/trdos/raw/breakpoints?limit=2"
```
Response:
```json
{
  "emulator_id": "550e8400-...",
  "analyzer_id": "trdos",
  "total_events": 7,
  "showing": 2,
  "events": [
    {
      "tstate": 6243328,
      "frame_number": 12486,
      "address": 119,
      "pc": 119,
      "sp": 65326,
      "af": 12570,
      "bc": 6,
      "de": 0,
      "hl": 0,
      "af_": 0,
      "bc_": 0,
      "de_": 0,
      "hl_": 0,
      "ix": 23610,
      "iy": 23738,
      "i": 63,
      "r": 18,
      "iff1": 1,
      "iff2": 1,
      "im": 1,
      "stack": [61, 47, 0, 0, 0, 0, 97, 94, 33, 2, 66, 19, 97, 94, 9, 19]
    }
  ]
}
```

> [!IMPORTANT]
> **Raw Breakpoint Events** include complete Z80 state:
> - Main registers: AF, BC, DE, HL
> - Alternate registers: AF', BC', DE', HL'
> - Index registers: IX, IY
> - Special registers: I, R
> - 16-byte stack snapshot
> - Timing information (tstate, frame_number)

### Memory Profiler

> **Status**: ✅ Implemented (2026-01)

Track memory access patterns (reads/writes/executes) across all physical memory pages (RAM/ROM/Cache).

```
POST /api/v1/emulator/{id}/profiler/memory/start      Start profiler, enable feature
POST /api/v1/emulator/{id}/profiler/memory/stop       Stop profiler, preserve data
POST /api/v1/emulator/{id}/profiler/memory/pause      Pause profiler, retain data
POST /api/v1/emulator/{id}/profiler/memory/resume     Resume paused session
POST /api/v1/emulator/{id}/profiler/memory/clear      Clear all profiler data
GET  /api/v1/emulator/{id}/profiler/memory/status     Get profiler status
GET  /api/v1/emulator/{id}/profiler/memory/pages      Get per-page access summaries (?limit=N)
GET  /api/v1/emulator/{id}/profiler/memory/counters   Get address-level counters (MemoryCounters):
     ?space=cpu|phys|ram|ram5  &start=&length= (or &end=)  &addresses=0x5C00,0x8000-0x80FF
     &format=top|sparse|dense|binary  &kinds=r|w|x mix  &min=  &limit=
     (older form without space / addresses: ?mode=z80|physical&page=N&start=&end=&format=dense|sparse)
GET    /api/v1/emulator/{id}/profiler/memory/watches        Every watch with reads, writes, executes, callers, values
POST   /api/v1/emulator/{id}/profiler/memory/watches        Add a watch: {"name","start","length"} or {"name","port","mask"},
                                                            + "callers", "values", "max_callers", "max_values"
DELETE /api/v1/emulator/{id}/profiler/memory/watches        Remove every watch
DELETE /api/v1/emulator/{id}/profiler/memory/watches/{name} Remove one watch (404 when there is none)
POST /api/v1/emulator/{id}/profiler/memory/save       Save access data to file (body: {"path": "...", "format": "yaml"})
```

**Status Response**:
```json
{
  "emulator_id": "550e8400-...",
  "session_state": "capturing",
  "feature_enabled": true,
  "tracking_mode": "physical"
}
```

**Pages Response** (`?limit=20`):
```json
{
  "emulator_id": "550e8400-...",
  "pages": [
    {"page": 0, "type": "RAM", "reads": 15234, "writes": 1200, "executes": 45000},
    {"page": 1, "type": "RAM", "reads": 8900, "writes": 500, "executes": 12000}
  ]
}
```

**Counters Response** (`?page=5&mode=physical`):
```json
{
  "emulator_id": "550e8400-...",
  "mode": "physical",
  "page": 5,
  "counters": {
    "reads": [0, 0, 15, 230, ...],
    "writes": [0, 0, 0, 5, ...],
    "executes": [100, 200, 0, 0, ...]
  }
}
```

**Counters Response** (`?space=phys&format=top&kinds=w&limit=2`): `cells` are `[address, reads, writes, executes]`;
in `phys` a fifth element names the cell's page (`address % 0x4000` is the offset in it). `format=dense` answers
`counters {reads, writes, executes}` instead. `format=binary` answers `application/octet-stream`: the dense window as
three little-endian `uint32` arrays (reads, writes, executes), with the headers `X-Space`, `X-Start`, `X-Length`,
`X-Layout` and `X-Session-State`.

```json
{
  "emulator_id": "550e8400-...",
  "space": "phys", "space_size": 6373376, "format": "top", "kinds": "w",
  "session_state": "capturing", "allocated": true,
  "start": 0, "length": 6373376,
  "totals": {"reads": 1203344, "writes": 91822, "executes": 2210334},
  "cells": [[89088, 0, 4410, 0, "ram5"], [89089, 0, 4410, 0, "ram5"]],
  "count": 2, "min": 1, "limit": 2, "matched": 7012, "truncated": true
}
```

**Watches Response** (`GET .../profiler/memory/watches`; a POST answers the same with the added watch):

```json
{
  "moment": "frame",
  "count": 1,
  "watches": [
    {"name": "kempston", "kind": "port", "port": 31, "mask": 255, "reads": 1250, "writes": 0,
     "callers_tracked": true, "values_tracked": true, "max_callers": 100, "max_values": 256,
     "callers": [[34816, 1250]], "values": [[0, 1240], [16, 10]]}
  ]
}
```

`callers` and `values` are `[key, count]`, most frequent first. A machine busy past 500 ms answers 503. A bad
watch answers 400, and a missing name 404. The `debug.watches` topic of `/api/v1/ws` pushes the totals.

### Call Trace Profiler

> **Status**: ✅ Implemented (2026-01)

Track CPU control flow events (CALL, RET, JP, JR, RST, etc.).

```
POST /api/v1/emulator/{id}/profiler/calltrace/start    Start profiler, enable feature
POST /api/v1/emulator/{id}/profiler/calltrace/stop     Stop profiler, preserve data
POST /api/v1/emulator/{id}/profiler/calltrace/pause    Pause profiler, retain data
POST /api/v1/emulator/{id}/profiler/calltrace/resume   Resume paused session
POST /api/v1/emulator/{id}/profiler/calltrace/clear    Clear all profiler data
GET  /api/v1/emulator/{id}/profiler/calltrace/status   Get profiler status
GET  /api/v1/emulator/{id}/profiler/calltrace/entries  Get trace entries (?count=N, default 100)
GET  /api/v1/emulator/{id}/profiler/calltrace/stats    Get call/return statistics
```

**Status Response**:
```json
{
  "emulator_id": "550e8400-...",
  "session_state": "capturing",
  "feature_enabled": true,
  "entry_count": 4500,
  "buffer_capacity": 10000
}
```

**Entries Response** (`?count=50`):
```json
{
  "emulator_id": "550e8400-...",
  "requested_count": 50,
  "returned_count": 50,
  "entries": [
    {"type": "CALL", "from_pc": 0x1234, "to_pc": 0x5678, "sp": 0xFFFE, "frame": 1200, "tstate": 45000},
    {"type": "RET", "from_pc": 0x567A, "to_pc": 0x1237, "sp": 0x0000, "frame": 1200, "tstate": 45100}
  ]
}
```

**Stats Response**:
```json
{
  "emulator_id": "550e8400-...",
  "total_calls": 12500,
  "total_returns": 12480,
  "total_jumps": 45000,
  "call_depth_max": 24,
  "top_targets": [
    {"address": 0x0038, "count": 5000, "type": "RST"},
    {"address": 0x1234, "count": 2500, "type": "CALL"}
  ]
}
```


### Opcode Profiler

> **Status**: ✅ Implemented (2026-01)

Track Z80 opcode execution statistics and capture execution traces.

```
POST /api/v1/emulator/{id}/profiler/opcode/start      Start profiler, enable feature
POST /api/v1/emulator/{id}/profiler/opcode/stop       Stop profiler, preserve data
POST /api/v1/emulator/{id}/profiler/opcode/pause      Pause profiler, retain data
POST /api/v1/emulator/{id}/profiler/opcode/resume     Resume paused session
POST /api/v1/emulator/{id}/profiler/opcode/clear      Clear all profiler data
GET  /api/v1/emulator/{id}/profiler/opcode/status     Get profiler status
GET  /api/v1/emulator/{id}/profiler/opcode/counters   Get opcode counters (?limit=N, default 100)
GET  /api/v1/emulator/{id}/profiler/opcode/trace      Get execution trace (?count=N, default 100)
```

**Start Profiler**:
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/profiler/opcode/start
```
Other actions: `stop`, `pause`, `resume`, `clear`

**Status Response**:
```json
{
  "emulator_id": "550e8400-...",
  "feature_enabled": true,
  "capturing": true,
  "total_executions": 15234567,
  "trace_size": 10000,
  "trace_capacity": 10000
}
```

**Counters Response** (`?limit=50`):
```json
{
  "emulator_id": "550e8400-...",
  "total_executions": 15234567,
  "count": 50,
  "counters": [
    {"prefix": 0, "prefix_name": "none", "opcode": 126, "count": 2156789},
    {"prefix": 203, "prefix_name": "CB", "opcode": 110, "count": 1500000}
  ]
}
```

**Trace Response** (`?count=100`):
```json
{
  "emulator_id": "550e8400-...",
  "requested_count": 100,
  "returned_count": 100,
  "trace": [
    {"pc": 0x1234, "prefix": 0, "opcode": 126, "flags": 68, "a": 66, "frame": 1200, "tstate": 45000}
  ]
}
```

### Unified Profiler Control

> **Status**: ✅ Implemented (2026-01)

Control all profilers (opcode, memory, calltrace) simultaneously.

```
POST /api/v1/emulator/{id}/profiler/start      Start all profilers
POST /api/v1/emulator/{id}/profiler/stop       Stop all profilers
POST /api/v1/emulator/{id}/profiler/pause      Pause all profilers
POST /api/v1/emulator/{id}/profiler/resume     Resume all profilers
POST /api/v1/emulator/{id}/profiler/clear      Clear all profiler data
GET  /api/v1/emulator/{id}/profiler/status     Get status of all profilers
```

**Start All Profilers**:
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/profiler/start
```

**Status Response** (all profilers):
```json
{
  "opcode": {"session_state": "capturing", "total_executions": 1523456},
  "memory": {"session_state": "capturing", "feature_enabled": true},
  "calltrace": {"session_state": "capturing", "entry_count": 450}
}
```


### Snapshots

#### List Breakpoints Response
Response contains type-specific fields based on breakpoint type:

**Memory Breakpoint** (execute/read/write):
```json
{
  "count": 2,
  "breakpoints": [
    {
      "id": 1,
      "type": "memory",
      "address": 32768,
      "execute": true,
      "read": false,
      "write": false,
      "active": true,
      "note": "entry point",
      "group": "default"
    }
  ]
}
```

**Port Breakpoint** (in/out only):
```json
{
  "id": 2,
  "type": "port",
  "address": 254,
  "in": true,
  "out": true,
  "active": true,
  "note": "ULA port",
  "group": "io"
}
```

#### Breakpoint Status Response
```json
{
  "is_paused": true,
  "breakpoints_count": 3,
  "last_triggered_id": 1,
  "last_triggered_type": "memory",
  "last_triggered_address": 32768,
  "paused_by_breakpoint": true
}
```

## Input API

### 9. Keyboard Inputjection

> **Status**: ✅ Implemented (2026-01)

Programmatic keyboard input injection for automation and testing.

```
POST /api/v1/emulator/{id}/keyboard/tap         Tap key (press + auto-release)
POST /api/v1/emulator/{id}/keyboard/press       Press and hold key
POST /api/v1/emulator/{id}/keyboard/release     Release held key
POST /api/v1/emulator/{id}/keyboard/set         The complete held-key state: {"keys": ["w","o"]} ([] releases all)
POST /api/v1/emulator/{id}/keyboard/combo       Tap modifier+key combo (e.g., SS+P for quote)
POST /api/v1/emulator/{id}/keyboard/schedule    Timed keys the next run plays: {"keys": "10:p*20, 40:o*30"}
POST /api/v1/emulator/{id}/keyboard/macro       Execute predefined macro
POST /api/v1/emulator/{id}/keyboard/type        Type text sequence
POST /api/v1/emulator/{id}/keyboard/release_all Release all pressed keys and drop a queued sequence: {success, sequence_dropped, message}
POST /api/v1/emulator/{id}/keyboard/abort       Abort current sequence
GET  /api/v1/emulator/{id}/keyboard/status      Get keyboard state
GET  /api/v1/emulator/{id}/keyboard/keys        List recognized key names
```

**Single Key Tap**:
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/keyboard/tap \
     -H "Content-Type: application/json" \
     -d '{"key": "a", "frames": 3}'
```

`count` taps the key several times in a row (1..100, default 1) and `gap_frames` waits after each release (default
0); both apply to `combo` too. Repeats of the same key always wait until it stayed released 5 frames: the ROM's KSTATE
takes a press as a new key only then. Moving a menu cursor four rows:

```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/keyboard/tap \
     -H "Content-Type: application/json" \
     -d '{"key": "down", "count": 4}'
```

**Key Combo** (e.g., SYMBOL+P for double-quote):
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/keyboard/combo \
     -H "Content-Type: application/json" \
     -d '{"keys": ["ss", "p"], "frames": 3}'
```

Keys held together may also be written as one text with `+` between the names: `{"key": "ss+p"}` on `tap`, `press`
and `release` (the keys of the chord go down and up together), and as an item of `keys`. A text that is a key name of
its own stays one key (`+`, the extended keyboard's plus), and a `+` where a name starts is that key (`ss++`). A space
or a comma does not separate keys. An unknown name is a 400 whose message says so, guesses a near name (two edits at
most) and lists the valid ones: "Unknown key 'entr': a key is one name (a, enter, caps); keys held together are joined
with '+' (w+o); did you mean 'enter'? ZX keys: a..z, 0..9, caps, symbol, enter, ...; PC keys: f1..f12, esc, ...,
escape, alt, altgr, ctrl. Use GET /api/v1/emulator/{id}/keyboard/keys for valid names". The same text comes from every
plane (CLI, Lua, Python, MCP). The PC keys (a machine's PS/2 keyboard, the ZX-Evo) also take `escape` (`esc`), `alt`
(`lalt`), `altgr` (`ralt`) and `ctrl` (`lctrl`).

**Whole key state** (`/keyboard/set`): the keys given are held, every other injected key is released, in one call -
a game's control state per step without a press and a release per key. `keys` is a list of names (an item may be a
chord) or one text with the names joined by `+`; `[]` (or `""`, `"none"`) releases every injected key. A key that is
already held stays down with no release in between; a pending tap / type sequence is dropped. Every name is checked
first: an unknown name is a 400 ("Unknown key ...; Nothing changed") and nothing changes; 409 while a TTD replay or
an RZX playback drives the input. The answer: `{success, keys: [names now held], count, message}`.

```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/keyboard/set \
     -H "Content-Type: application/json" \
     -d '{"keys": ["q", "p"]}'
```

**Type Text** (plain literal characters):
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/keyboard/type \
     -H "Content-Type: application/json" \
     -d '{"text": "hello world", "delay_frames": 3}'
```

**Type BASIC Command** (tokenized mode - first char = K-mode keyword):
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/keyboard/type \
     -H "Content-Type: application/json" \
     -d '{"text": "P\"hello\"", "tokenized": true, "delay_frames": 3}'
```
Result: Types `PRINT "hello"` (P → PRINT token, quotes handled automatically)

> [!NOTE]
> **`tokenized` parameter**: When `true`, the first character produces a K-mode keyword token (e.g., 'P' → PRINT), and quotes are handled as SS+P combos. When `false` (default), all characters are typed literally.

**Execute Macro**:
```bash
curl -X POST http://localhost:8090/api/v1/emulator/{id}/keyboard/macro \
     -H "Content-Type: application/json" \
     -d '{"name": "format"}'
```

**Type Request Body**:
```json
{
  "text": "P\"hello\"",
  "delay_frames": 3,
  "tokenized": true
}
```

| Field | Type | Required | Default | Description |
|-------|------|----------|---------|-------------|
| `text` | string | Yes | - | Text to type |
| `delay_frames` | number | No | 2 | Frames between characters |
| `tokenized` | boolean | No | false | Enable K-mode token for first char |

### 10. Mouse Input Injection

> **Status**: ✅ Implemented (2026-09). Source: `core/automation/webapi/src/api/mouse_api.cpp`;
> every range check lives in the core `DebugMouseManager`, so all interfaces answer the same.

Drives the machine's own mouse: the Kempston interface, the Sprinter board mouse (Microsoft serial
mouse on SIO B + the PLD's Kempston view) or the ZX-Evo / TS-Conf PS/2 mouse on the AVR (table:
[command-interface.md §11](./command-interface.md#11-mouse-input-injection); design:
[2026-10-03-mouse-api-routing](../../../inprogress/2026-10-03-mouse-api-routing/design.md)). The mouse is
**relative**: requests change its X/Y counters, and the running program moves its own cursor by how
much the counters changed.
Full command semantics, units and a worked example: [command-interface.md §11](./command-interface.md#11-mouse-input-injection).

```
POST /api/v1/emulator/{id}/mouse/move         Move by dx/dy emulated pixels      {"dx":10,"dy":-5}
POST /api/v1/emulator/{id}/mouse/glide        Long move in steps (one per frame) {"dx":-1000,"dy":1000}
POST /api/v1/emulator/{id}/mouse/press        Press and hold a button            {"button":"left"}
POST /api/v1/emulator/{id}/mouse/release      Release a button                   {"button":"left"}
POST /api/v1/emulator/{id}/mouse/click        Press, hold N frames, release      {"button":"left","frames":2}
POST /api/v1/emulator/{id}/mouse/buttons      Set the exact pressed set          {"pressed":["left","middle"]}
POST /api/v1/emulator/{id}/mouse/wheel        Scroll by notches                  {"steps":-1}
POST /api/v1/emulator/{id}/mouse/release_all  Release all, cancel pending click  (no body)
POST /api/v1/emulator/{id}/mouse/counters     Debug: write raw X/Y counters      {"x":31,"y":85}
GET  /api/v1/emulator/{id}/mouse/status       Current mouse state                ?device=sprinter (optional)
GET  /api/v1/emulator/{id}/mouse/buttons      Valid button names and aliases
```

| Field | Type | Range | Notes |
|-------|------|-------|-------|
| `dx` | integer | −127 … 127 (`glide`: −4096 … 4096) | + = right. Either `dx` or `dy` may be omitted (= 0), not both; both 0 is rejected. |
| `dy` | integer | −127 … 127 | + = **up** |
| `button` | string | `left`, `right`, `middle`, `l`, `r`, `m` | case-insensitive |
| `frames` | integer | 1 … 65535 | optional, default 2 |
| `pressed` | array of button names | — | `[]` = nothing pressed; duplicates ignored |
| `steps` | integer | −7 … 7, not 0 | + = away from the user |
| `x`, `y` | integer | 0 … 255 | both required |

Numbers must be JSON integers: `"10"` and `1.5` are rejected with 400.

**Every successful POST returns the resulting state**, so no follow-up status call is needed:

```jsonc
// POST /mouse/move {"dx":10,"dy":-5}, from reset (X=31, Y=85), shipped config Wheel=NONE
{
  "success": true,
  "dx": 10, "dy": -5,
  "message": "Mouse moved: dx=+10 dy=-5",
  "state": {
    "available": true, "present": true, "wheel_enabled": false,
    "x": 41, "y": 80,
    "buttons": {"left": false, "right": false, "middle": false},
    "button_mask": 255, "wheel": 0,
    "ports": {"FADF": 255, "FBDF": 41, "FFDF": 80},
    "pending_click": null,
    "ttd_journal": "supported"
  }
}
```

`GET /mouse/status` returns the same object as `state` plus `emulator_id` (and `routing`). The
top-level `x`, `y`, `present`, `wheel_enabled`, `button_mask`, `wheel` stay the Kempston interface's
own (unchanged JSON); `ports` are what the machine's ports return; the machine's mouse is in
`device`. Field meanings:

| Field | Meaning |
|-------|---------|
| `present` | A mouse is fitted: `[INPUT] Mouse=KEMPSTON` **and** feature `kempstonmouse` on. `false` = nothing answers on the ports. |
| `wheel_enabled` | `[INPUT] Wheel=KEMPSTON`: the wheel counter appears in the top 4 bits of `#FADF`. |
| `button_mask` | Internal button byte, active-low (a pressed button is bit 0). 254 = left down. |
| `ports` | What the three ports return right now, as integers. `FADF` = buttons (+ wheel), `FBDF` = X, `FFDF` = Y. |
| `pending_click` | `null`, or `{"button":"left","frames_left":1}` while a click is being held. |
| `routing` | `{"ports_decoded": bool, "note": "..."}` — would a mouse port read be decoded right now? Hidden while TR-DOS ports are accessible, when a registered peripheral claims the port family, or behind model-specific gating (Scorpion DOS trigger / Shadow Monitor beta mirrors). Same live source as `GET /ports`. |
| `ttd_journal` | `"supported"`: TTD recordings include mouse input. |
| `mouse_fitted` | Some mouse the machine's ports read is fitted. `false`: input is refused with 409. |
| `device` | The machine's mouse (the first fitted device, or the one `?device=` names), `null` when none is fitted: `id` (`kempston`, `sprinter`, `evo-ps2`, `amx`), `name`, `kind` (`kempston`, `serial-microsoft`, `ps2-avr`, `amx-pio`), `fitted`, `in_use` (a program read it within 50 frames), `wheel`, `buttons` (2 or 3), `x`, `y`, `button_mask`, `ports`; a serial mouse adds `serial` (`baud`, `receiver_baud`, `receiver_in_tune`, `receiver_enabled`, `packet_in_flight`, `packet` (hex bytes), `packet_bytes_sent`, `pending` {`dx`,`dy`}, `packets_sent`, `bytes_received`, `framing_errors`, `receiver_fifo`, `receiver_overrun`), the AVR mouse adds `ps2` (`connected`, `resolution`, `counts_per_mm`), the AMX mouse `pio` (`a` / `b`: `mode`, `vector`, `data`, `interrupt_enabled`, `interrupt_pending`, `under_service`; `pending` {`dx`,`dy`} mickeys not yet strobed, `buttons_port` = `IN #DF`, `strobes`). |
| `devices` | Every mouse device the machine's ports read, same objects (one per machine today). |
| `queue` | `{"ops": n, "glide_remaining": {"dx":..,"dy":..}}`: input waiting behind a glide. |

**Glide.** `POST /mouse/glide` takes up to ±4096 per axis: the first step (at most 127) now, then
one step per frame once the program has read the last one (at most 10 frames' wait). Input sent
while a glide is in progress is queued behind it (the response says `"queued": true`) and applied
in order, one item per frame; `release_all` drops the queue. Homing where the program clamps its
pointer (Flex Navigator): `glide {"dx":-1000,"dy":1000}` puts the pointer in the top-left corner,
then `glide {"dx":X,"dy":-Y}` reaches the picture's (X, Y).

A successful response may carry a `"warning"` string when a wheel step was sent with no wheel
fitted (`no wheel fitted ([INPUT] Wheel=NONE, or a mouse without one): the guest does not see the
wheel`). The change is still applied.

**Errors** use the usual `{"error": "...", "message": "..."}` body, with CORS headers:

| Condition | Code | `message` example |
|-----------|------|-------------------|
| Unknown emulator id | 404 | `Emulator with specified ID not found` |
| Mouse manager missing | 500 | `Mouse manager not available` |
| Missing body field | 400 | `Missing 'button' field in request body` |
| Wrong JSON type | 400 | `'dx' must be an integer` |
| Out of range | 400 | `dx=200 out of range -127..127; split into several moves with run_frames between them` |
| Zero move or zero wheel | 400 | `move requires a non-zero dx or dy` |
| Unknown button | 400 | `Unknown button 'foo'. Valid: left, right, middle (l, r, m)` |
| TTD replay in progress | 409 | `TTD replay in progress; live mouse input refused` |
| No mouse fitted on the machine | 409 | body `{"error":"Conflict","reason":"no_mouse","message":"no mouse fitted on this machine: ..."}` |
| Unknown `?device=` | 400 | `Unknown mouse device 'ps2'. This machine has: sprinter` |

409 is returned during TTD replay and when the machine has no mouse a program can read
(`[INPUT] Mouse=NONE` / feature `kempstonmouse` off on a Kempston or ZX-Evo / TS-Conf machine; the
Sprinter's board mouse is always there). Until 2026-10-03 the second case succeeded with a
warning. Writing counters while TTD records is allowed (the write is journalled).

**Example: click an icon 32 px right and 16 px up of the cursor, reproducibly**

```bash
ID=...   # emulator id
curl -X POST localhost:8090/api/v1/emulator/$ID/pause
curl -X POST localhost:8090/api/v1/emulator/$ID/mouse/move  -H 'Content-Type: application/json' -d '{"dx":32,"dy":16}'
curl -X POST localhost:8090/api/v1/emulator/$ID/run_frames  -H 'Content-Type: application/json' -d '{"count":2}'
curl -X POST localhost:8090/api/v1/emulator/$ID/mouse/click -H 'Content-Type: application/json' -d '{"button":"left","frames":2}'
curl -X POST localhost:8090/api/v1/emulator/$ID/run_frames  -H 'Content-Type: application/json' -d '{"count":3}'

curl -X POST localhost:8090/api/v1/emulator/$ID/mouse/wheel -H 'Content-Type: application/json' -d '{"steps":-9}'
# 400 {"error":"Bad Request","message":"steps=-9 out of range -7..7"}
```

MCP clients use the `mouse_input` tool (actions `move`, `glide`, `press`, `release`, `click` with an
optional `dx`/`dy` pre-move (a pre-move beyond ±127 glides), `buttons`, `wheel`, `release_all`,
`status` with an optional `device`), which forwards to these routes. `counters` is not a `mouse_input` action; reach it through `invoke_api`.

## Tape Control

Full tape transport, inspection and the offline audio bridge — one-to-one with the CLI `tape` commands ([command-interface.md §10](./command-interface.md#10-tape-control-commands)), the Lua `tape_*` functions and the Python `tape_*` methods. All endpoints are scoped under `/api/v1/emulator/{id}/tape`.

| Method | Endpoint | Body | Description |
|:-------|:---------|:-----|:------------|
| `POST` | `/tape/load` | `{"path": "..."}` | Load a tape (.tap/.tzx/.spc/.sta/.ltp/.zxt) or a folder into the tape slot; 400 names the reason |
| `POST` | `/tape/eject` | — | The tape leaves the tape slot; while a TTD recording runs it is an event of the recording: it lands at the next frame boundary |
| `POST` | `/tape/play` | — | Play: resumes in place when frozen inside a block, leaves a playing tape as it is, else starts at the first block with a signal from the consumption cursor on. Answers the deck after the call (below) |
| `POST` | `/tape/pause` | — | Freeze mid-block; next play resumes exactly there (idempotent when already paused; 400 when not playing) |
| `POST` | `/tape/stop` | — | Terminal stop: invalidates the loaded image |
| `POST` | `/tape/rewind` | — | Rewind to block 0, image kept |
| `POST` | `/tape/seek` | `{"block": N}` | Position the head at catalog block N; a tape still on its way (loaded while TTD records) answers `"queued": true` and takes the seek when it lands |
| `GET` | `/tape` | — | Full snapshot: status, file, format, state, position, cursor, fast/turbo flags, fast-load plan, `blocks[]` catalog |
| `GET` | `/tape/info` | — | Alias of `GET /tape` |
| `GET` | `/tape/blocks/{index}` | — | One catalog descriptor + `payload_bytes` and a 64-byte `preview_hex` |
| `POST` | `/tape/render` | see below | Render a tape image to WAV/FLAC audio |
| `POST` | `/tape/import` | see below | Import WAV/FLAC/MP3 as a .tzx/.tap image |

Playback `state` is one of `"idle"`, `"playing"`, `"paused"`, `"ended"` — identical strings across CLI, WebAPI, Lua and Python. `GET /tape` adds `reason` when the tape does not play (`end_of_tape`, `stopped`, or why it is paused: `user`, `loader_quiet`, `parked`, `stop_48k`), and a control entry of `blocks[]` carries `control` (`pause`, `stop`, `stop_48k`, `flow`).

**`POST /tape/play` response**: the deck after the call, read under the same CPU hold as the play (nothing waits on the emulation thread). Fields and rules: [command-interface.md, The play answer](./command-interface.md#the-play-answer). `400` with `result` `no_blocks` when there is no tape with loadable blocks; every other result is `200`, also `end_of_tape` (`playing` false).

```json
{
  "status": "success",
  "message": "Tape playback started, passed block 4 (no signal). Tape: playing, block 5 of 6 (data, 36354 bytes), pulse 0, 0.0 of 198.7 s; with no loader listening it pauses again within 100 frames, and a loader that listens starts it by itself",
  "result": "started",
  "playing": true,
  "state": "playing",
  "mode_48k": true,
  "block_count": 6,
  "position": {"block": 5, "pulse": 0, "seconds_into_block": 0.0, "block_total_seconds": 198.66},
  "block": {"index": 5, "kind": "data", "bytes": 36354},
  "skipped_blocks": [4],
  "text": "..."
}
```

A tape stopped by a TZX `$2A` block on a 48K reads `"state": "paused", "reason": "stop_48k"` in `GET /tape`, with `position.block` on the block after the `$2A`.

**`GET /tape` response shape** (trimmed):

```json
{
  "status": "loaded",
  "file": "/path/to/game.tap",
  "format": "tap",
  "state": "playing",
  "position": {"block": 4, "pulse": 1234, "seconds_into_block": 1.2, "block_total_seconds": 4.5},
  "cursor": 5,
  "block_count": 12,
  "total_seconds": 355.8,
  "fast_tape": true,
  "turbo_tape": true,
  "fast_load": {"verdict": "...", "eligible_blocks": 12, "accelerated_seconds": 340.0,
                "total_seconds": 355.8, "advisory": true, "summary": "..."},
  "blocks": [ {"index": 0, "kind": "header", "name": "...", "type": "Program",
                "seconds": 2.1, "playable": true, "fast_load": "yes", ...}, ... ]
}
```

**`POST /tape/render` request body:**

| Field | Type | Required | Default | Description |
|-------|------|----------|---------|-------------|
| `sourcePath` | string | No | inserted tape | Tape image to render; omitted renders the instance's tape (same catalog indices as `GET /tape`) |
| `blocks` | `"all"` or `[first]` or `[first, last]` | No | `"all"` | Catalog-index block selection |
| `format` | `"wav"` \| `"flac"` | No | from extension | Must agree with the `outputPath` extension |
| `sampleRate` | number | No | 44100 | 8000-192000 Hz |
| `amplitude` | number | No | 0.8 | 0.01-1.0 full-scale fraction |
| `invertLevel` | boolean | No | false | Invert signal polarity |
| `outputPath` | string | Yes | - | Must end in `.wav` or `.flac` (FLAC requires ffmpeg on the host) |

Pure file conversion — never touches emulator state. Success returns `blocks_rendered`, `duration_sec`, `samples_written`, `sample_rate`, `encoder`, `output_path`, `warnings[]`.

**`POST /tape/import` request body:**

| Field | Type | Required | Default | Description |
|-------|------|----------|---------|-------------|
| `sourcePath` | string | Yes | - | WAV/FLAC/MP3 recording |
| `outputPath` | string | Yes | - | Must end in `.tzx` or `.tap` |
| `target` | `"auto"` \| `"tzx"` \| `"tap"` | No | `"auto"` | Must match the `outputPath` extension |
| `hysteresis` | number | No | 0.2 | Schmitt band 0.05-0.45 of signal range (lower = tighter noise rejection) |
| `insert` | boolean | No | false | Load the produced image into the instance (same path as `/tape/load`) |

Decode + pulse extraction + recognition run headlessly. Success returns `decoder`, `sample_rate`, `samples_decoded`, `signal_edges`, `blocks_recognized`, `kind_counts`, `blocks[]`, `blocks_written`, `output_path`, `inserted`, `warnings[]`. A `.tap` save refusal keeps all recognition stats and surfaces `tap_refusal_reason` (re-target `.tzx` without re-importing).

**cURL examples:**

```bash
# Load and play
curl -X POST http://localhost:8090/api/v1/emulator/$ID/tape/load \
     -H "Content-Type: application/json" -d '{"path": "/path/to/game.tap"}'
curl -X POST http://localhost:8090/api/v1/emulator/$ID/tape/play

# Inspect
curl -s http://localhost:8090/api/v1/emulator/$ID/tape | jq .
curl -s http://localhost:8090/api/v1/emulator/$ID/tape/blocks/0 | jq .

# Seek + pause/resume
curl -X POST http://localhost:8090/api/v1/emulator/$ID/tape/seek \
     -H "Content-Type: application/json" -d '{"block": 4}'
curl -X POST http://localhost:8090/api/v1/emulator/$ID/tape/pause
curl -X POST http://localhost:8090/api/v1/emulator/$ID/tape/play

# Audio bridge
curl -X POST http://localhost:8090/api/v1/emulator/$ID/tape/render \
     -H "Content-Type: application/json" \
     -d '{"sourcePath": "game.tzx", "blocks": [2, 5], "sampleRate": 48000, "outputPath": "game.wav"}'
curl -X POST http://localhost:8090/api/v1/emulator/$ID/tape/import \
     -H "Content-Type: application/json" \
     -d '{"sourcePath": "recording.wav", "target": "tzx", "outputPath": "imported.tzx"}'
```

## Planned Endpoints (Not Yet Implemented)

### 11. Joystick Input Injection

> **Status**: ✅ Implemented (2026-10). Source: `core/automation/webapi/src/api/joystick_api.cpp`;
> the request parsing, status codes and JSON live in `src/common/joystickjson.h` (unit-tested without
> a server) and every range check in the core `DebugJoystickManager`, so all interfaces answer the same.

Drives the emulated Kempston joystick: one active-high byte the guest reads with `IN #1F`
(ATM3 outside shadow mode, Scorpion `#FF1F`, TS-Conf). Semantics, units and a worked example:
[command-interface.md §13](./command-interface.md#13-joystick-input-injection).

```
POST /api/v1/emulator/{id}/joystick/press     Hold buttons         {"buttons":"up+fire"}  or  {"buttons":["up","fire"]}
POST /api/v1/emulator/{id}/joystick/release   Release buttons      {"buttons":"up"}
POST /api/v1/emulator/{id}/joystick/set       Exactly this state   {"state":24}  or  {"buttons":["up","fire"]}  ([] = none)
POST /api/v1/emulator/{id}/joystick/tap       Hold N frames        {"buttons":"fire","frames":2}
GET  /api/v1/emulator/{id}/joystick           Current state
```

**Timing.** The machine's thread owns input while the loop lives: a running machine applies the change
at its next instruction, a **paused** one on its next executed instruction (`run_frames`, step, resume), so the
`state` in the POST reply is the state before the change (the Kempston mouse queues the same way). Pause,
inject, `run_frames N`, then `GET /joystick`.

`button` is accepted as an alias of `buttons`. A successful POST returns `success`, `message`,
an echo of the input (`buttons`, `frames`, `requested_state`), the resulting `state` object and,
when the guest cannot see the buttons, a `warning`. The state object (also the body of the GET, plus
`emulator_id`): `available`, `present`, `wired` (this machine answers the joystick: its board, or the slot card
`kempston`), `fit` (when not wired: the plug command that fits the `kempston` card here; `""` when wired or nothing fits),
`port_decoded` (`IN #1F` reads the stick right now: fitted and wired), `port_source` (`board`, `card` or `""`),
`kempston_mouse_feature` / `kempston_mouse_fitted` (the Kempston mouse shares the `#xxDF` address space: on, it answers
`#FADF` / `#FBDF` / `#FFDF`), `ports_text` (those four as one sentence),
`state` (the byte), `port_value` (what `IN #1F` returns now), `buttons` (a boolean per name),
`pressed` (the names), `button_names`, `keys` (host key bindings), `pending_tap`
(`{mask, frames_left}` or `null`).

**Errors** use the usual `{"error": "...", "message": "..."}` body, with CORS headers:

| Condition | Code | `message` example |
|-----------|------|-------------------|
| Unknown emulator id | 404 | `Emulator with specified ID not found` |
| Joystick manager or device missing | 500 | `Joystick device not available` |
| Missing body field | 400 | `Missing 'buttons' field in request body` |
| Wrong JSON type | 400 | `'state' must be an integer` |
| Out of range | 400 | `state=300 out of range 0..255`, `frames=0 out of range 1..65535` |
| Unknown button | 400 | `unknown joystick button 'jump' (up, down, left, right, fire, b5, b6, b7)` |
| TTD replay in progress | 409 | `TTD replay in progress (recorded input drives the machine); live joystick input refused` |

```bash
curl -X POST localhost:8090/api/v1/emulator/$ID/joystick/press -H 'Content-Type: application/json' -d '{"buttons":"up+fire"}'
curl localhost:8090/api/v1/emulator/$ID/joystick | jq '.state, .port_value'     # 24, 24
```

MCP clients use the `joystick_input` tool (actions `press`, `release`, `set`, `tap`, `status`), which
forwards to these routes.

### Media Operations (Implemented Separately)
```
POST /api/v1/emulator/{id}/tape/*         ✅ Implemented — see [Tape Control](#tape-control)
POST /api/v1/emulator/{id}/disk/{drive}/insert  ✅ Implemented ({"path", "autostart", "basic"}: basic 48 / 128 for an .mgt on the MGT +D; raw upload headers X-Autostart, X-Autostart-Basic; the +D answer adds plan, command, dos, basic)
POST /api/v1/emulator/{id}/disk/{drive}/eject   ✅ Implemented
PUT  /api/v1/emulator/{id}/disk/{drive}/sector/{cyl}/{side}/{sec}   Write into a sector's data field ({"offset": 245, "hex": "4D59..."} | "data": [..] | "base64"): sector by its ID, data CRC recalculated, image modified, TTD tool edit; 400 with the reason when refused (empty drive, write-protected, no such sector, past the data field), 503 when busy
```

### ZX-bus Slots

```
GET  /api/v1/emulator/{id}/slots                         the slot report: buses, slots, fitted cards, built-ins, plan log
GET  /api/v1/emulator/{id}/slots/catalog                 every card, its options, how it fits this machine (label: the name as plain text); ?slot=zxbus.1: each card planned into that slot (another bus refused, inSlot: the card there now)
GET  /api/v1/emulator/{id}/slots/matrix[?table=cards]    the compatibility tables (markdown)
POST /api/v1/emulator/{id}/slots/{slot}/plug             {card, options, adapter, replaceIfIncompatible, dryRun, mediaDisposition}
POST /api/v1/emulator/{id}/slots/{slot}/remove           {replaceIfIncompatible, dryRun, mediaDisposition}
PUT  /api/v1/emulator/{id}/slots/{slot}/options          {options, replaceIfIncompatible, dryRun, mediaDisposition}
```

Every route is SlotControl ([command-interface.md section 14](./command-interface.md#14-zx-bus-slots); OpenAPI tag
`Slots`). `{slot}`: `zxbus.2`, `zxbus.next`, `ay-socket`, or `auto` for a plug (where the planner puts the card).
`options`: `"dip=ym,saa gsRam=2m"` or `{"dip": ["ym", "saa"], "gsRam": "2m"}`. A change is planned first; a refusal is
`409` with the plan as the body (`status` `refused` or `recording`; `message` `needs replaceIfIncompatible: ...`;
`plan.removed[]` names every card it would remove with the options that put it back, `undo`). Applied, the machine
restarts with the new slot set: `200`, `status: "applied"`, `restart.emulatorId` is the new id (`started` when the old
one ran), `media` says where the media went. `POST /control/audio/gs` `switch_personality` is the same change for the
card in the GS slot (owner decision Q10).

### Game Controllers

```
GET  /api/v1/emulator/{id}/controllers                   the machine's connectors and the retro devices in them
GET  /api/v1/emulator/{id}/controllers/{connector}       one connector
POST /api/v1/emulator/{id}/controllers/{connector}/{verb} plug {device, options} | unplug | options | input
GET  /api/v1/controllers/{verb}                          devices | context | profiles | profile | bindings | haptics
                                                         | probe | database | reports | aliases | match
POST /api/v1/controllers/{verb}                          save | delete | apply | bind | unbind | scheme | rumble | output
                                                         | light | haptics_trial | role | pin | identify | player
                                                         | database_save | database_delete | database_import | learn
                                                         | unalias
POST /api/v1/controllers/database/import                 {text, save?}: the database_import verb
POST /api/v1/controllers/host/{device}/{verb}            role | pin | identify | learn, the device from the path
GET  /api/v1/signature?path=&details=&external=          the signatures of a host file (SignatureControl)
GET  /api/v1/signature/compare?path=&with=               a known title against a candidate
GET  /api/v1/emulator/{id}/signature?details=            the signatures of the loaded tapes and disks
```

`GET /api/v1/controllers/match?path=game.trd` (or `signatures=a,b`, `file_sha256=`, `file_set=` comma lists,
`machine=`; none: the loaded program) answers the game profiles the signatures choose, `matches` [{`id`, `how`}]
strongest first, `profile` and `next` (`game-profile` or `port-reads`), `haptics_reason`; `context` carries the loaded
program's `signatures`, `file_set`, `game_matches` and `haptics_reason`. The signature routes
([command-interface.md section 18](./command-interface.md#18-media-signatures); OpenAPI tag `Signatures`) answer
`{ok, path, signature: {...}}`, `{ok, media: [...]}` and `{ok, path, with, match: {level, matches, score, reason}}`;
`404` for a file that is missing, `503` for a build without the library.

The machine routes are ControllerControl, the host routes HostInputControl
([command-interface.md section 15](./command-interface.md#15-game-controllers); OpenAPI tag `Controllers`); a host verb
called with the wrong method answers `405`. `GET /api/v1/controllers/haptics[?device=]` lists per device `available`,
`reason` (why the emulator cannot drive its motors), `actuators` and `effects` (`id`, `label`, `ms`);
`POST /api/v1/controllers/rumble {"device": "...", "effect": "clicks"}` plays one (`identify` by default): `200` with
`message`, `404` `unknown-device`, `400` `bad-request` for an effect the device lacks, `503` `unavailable` with the
reason for a device without drivable motors or a process without the Qt client.

`POST /api/v1/controllers/haptics_trial {"text": "events:\n  shot: {probe: exec, address: \"0x8366\"}\nhaptics:\n  rules:\n    - {on: shot, play: shot}\n"}`
tries events and rules on the loaded game for this session: laid over its haptics in memory, armed at once, never
written (`game.events` shows them). `{"clear": true}` drops the trial, `{}` reads it: `200` with `active`, `sources`,
`trial`, `haptics_profile`, `haptics_reason`; `400` `bad-request` for a fragment a game profile would refuse; `503`
`unavailable` without the Qt client.

`POST /api/v1/controllers/output` drives a control surface's outputs (the Surface Dial): `{"device", "pattern":
"tick|double|buzz"}` plays a pattern; `{"device", "steps": 36, "clicks": false}` sets its feel until its context or
layers change; `{"device", "marks": ["ten_seconds", "second"]}` plays what its top layer's feel names for a seek's
marks (`played`, `mark`, `pattern`, else `reason`, e.g. the marks' rate limit). `GET /api/v1/controllers/devices`
gives each device's `role` (`role_set`), `layers`, `context`, `outputs` and `feel`, its `battery` (`{known, text}`;
when known also `level` (absent without one), `coarse`, `charging`, `wired`), `light` (`{available}`, else with the
`reason`) and `notice` (what the device cannot do here and how to fix it; absent when nothing is missing).
`POST /api/v1/controllers/light {"device": "...", "color": "#ff8000"}` sets a pad's light (`r,g,b` and `off` too; in a
query string `#` is `%23`): `200` with `device`, `color`; `400` for another colour text; `503` `unavailable` with the
reason where the OS does not let the emulator set it.

`POST /api/v1/controllers/role {"device", "role": "player|debugger-remote|disabled"}` and `POST
/api/v1/controllers/pin {"device", "pin": "follow-focus|all|pinned:<emulator id>"}` set what a host device is for and
which instance it drives (`devices` shows both: `role`, `pin`). `POST /api/v1/controllers/identify {"device"}` rumbles
it for 300 ms and blinks its light where it has them (`rumble`, `light`, `ms`; `503` when it has neither).
`GET /api/v1/controllers/probe` lists the backends (`running`, else `reason`) with the devices each found (`match`
`{step, score}`, `notice`) and `user_devices`. `GET /api/v1/controllers/database?vidpid=045e:0b00` (or `guid=<SDL
GUID>`, `device=<id>`; `name=`, `version=`) answers what the device database says (`query`, `match`).
`POST /api/v1/controllers/database/import {"text": "<gamecontrollerdb line or RetroArch .cfg>", "save": true}` imports
a mapping (`source`, `name`, `device`, `map`, `skipped`, `gamecontrollerdb`; saved as the user family `family` in
`path`, and a connected device of that VID / PID takes it at once). `POST /api/v1/controllers/learn {"device", "step":
"start|status|sample|skip|back|finish|cancel", ...}` runs the learn wizard of an unknown device: `start` (`controls`: a
comma list) takes the device, whose presses then answer the prompts (`control`, `prompt`, `index`, `count`,
`waiting_for_release`, `map`); `sample {control, value}` feeds a raw control from a script; `finish` (`name`, `save`)
saves the map. `GET /api/v1/controllers/aliases` lists the device aliases (`{aliases: [{from, to, connected, name}]}`:
a pad first seen through GameController alone, `gc:...`, and later matched to its HID device keeps its profiles under
the new id); `POST /api/v1/controllers/unalias {"id": "gc:..."}` forgets one (`200` with `from`, `to`; `404`
`unknown-alias`). On the WebSocket `/api/v1/ws` all of them are `call`s, as every route.

### Host Actions

```
GET  /api/v1/controllers/actions[?instance=<id|index>]   the catalogue: id, label, group, kind, held, scope,
                                                          needs_pause, available (+ error, reason)
POST /api/v1/controllers/actions/{id}                     {instance?, value?, params?}: run it, answer when done
```

The core `ActionRegistry` ([command-interface.md section 16](./command-interface.md#16-host-actions); OpenAPI tag
`Controllers`). `instance` defaults to the followed instance (below: the focused window's), else the selected one, else
the only one. The catalogue rows carry `description` and `toggle` too, the list `rev`. `value` by the action's kind: press -
omitted / `true` / `false` / `{pressed}`; delta - steps or `{delta, rate}`; level - 0..1; text - a string. The routes
are outside `/api/v1/emulator/`, so the registry applies the caller's gate itself, with the same answers: a changing
action without a session opens the implicit run-control session (`automation_session` in the reply and the
`X-Unreal-Session*` headers), `X-Unreal-Session` runs as that session, a companion token is checked against its
scopes. The reply: `{ok, action, instance, message, result}`; errors `404` Not Found, `400` Bad Request, `403`
companion_forbidden, `409` not_now / Run-control held / held_by_other / held_by_session / revoked_by_user, `501` Not
Implemented (a stub). Every route is also a WebSocket call on `/api/v1/ws` ([websocket-interface.md](./websocket-interface.md)).

```
GET  /api/v1/surfaces/context[?instance=<id|index>]       the surface context: {ok, instance, context, set, by,
                                                          default}; set it with POST …/actions/ctx.set {"value":"ttd"}
```

The control-surface actions ([command-interface.md section 16](./command-interface.md#16-host-actions)):
`POST /api/v1/controllers/actions/ttd.seek_by` `{"value": {"delta": -3, "rate": 18.5}, "params": {"unit": "frames",
"min": 1, "max": 100}}` answers the seek's body plus `from`, `frame`, `frames`, `fps`, `marks`;
`POST …/run.step_by` `{"value": -4}` steps back through the history (forward: step in); `POST …/ctx.set`
`{"value": "ttd.timecode"}`. `/api/v1/controllers/context` stays the host controllers' own verb (the router's
focused instance), not this context.

```
GET    /api/v1/surfaces/views                            the views (windows) in focus order + the followed instance
POST   /api/v1/surfaces/views                            {name, active?, activate?}: a view of the automation plane
PUT    /api/v1/surfaces/views/{view}                     {active?, activate?}
DELETE /api/v1/surfaces/views/{view}
GET    /api/v1/surfaces/target[?session=]                the followed instance's target object, or a session's
GET    /api/v1/surfaces/sessions                         every surface session and its target
POST   /api/v1/surfaces/sessions                         {name, kind?, serial?, target?}: a REST surface's session
GET    /api/v1/surfaces/sessions/{session}
DELETE /api/v1/surfaces/sessions/{session}
PUT    /api/v1/surfaces/sessions/{session}/pin           {target: follow | view:<id> | instance:<id|index> | {view} | {instance}}
GET    /api/v1/surfaces/readouts[?instance=&names=]      the readout vocabulary now: {values, unknown}
GET    /api/v1/surfaces/activity[?since=&instance=&limit=] the activity feed: {entries, last, dropped}
```

```
GET    /api/v1/streamdeck                                the Stream Deck daemon and its supervisor (= /status)
POST   /api/v1/streamdeck/start | stop | restart         start (or adopt), stop (quit, then terminate), both
GET    /api/v1/streamdeck/settings                       {mode, activity, api_port, viewers_port, binary, brightness, pack}
PUT    /api/v1/streamdeck/settings                       {mode?: off|deck|always, activity?: off|flash|line, api_port?, viewers_port?, binary?}
GET    /api/v1/streamdeck/pair                           the daemon's pairing: idle | requesting | pending (code) | paired | ...
POST   /api/v1/streamdeck/pair                           the daemon asks for a pairing (the user approves it at the GUI)
DELETE /api/v1/streamdeck/pair                           cancel a pending one
POST   /api/v1/streamdeck/revoke                         {id?}: revoke the daemon's companion (default its own)
GET    /api/v1/streamdeck/decks/{deck}/brightness        a deck's brightness (deck: serial or first); PUT {value: 0..100}
GET    /api/v1/streamdeck/packs                          the daemon's icon packs: {packs: [{name, title, style, ...}], default}
GET    /api/v1/streamdeck/decks/{deck}/pack              a deck's icon pack {serial, pack, setting, scenario_pack}; PUT {pack: name | scenario}
GET    /api/v1/streamdeck/udev                           the Linux udev rule text
```

The Stream Deck daemon ([command-interface.md section 16.2](./command-interface.md#162-the-stream-deck-daemon)):
unreal-qt supervises `unreal-streamdeck`; without unreal-qt (headless, the video wall) every route but `GET
/api/v1/streamdeck` and `/udev` answers `503 supervisor_unavailable`. `pair`, `pair` (GET), `brightness`, `packs` and `pack` forward to
the daemon's automation (`409 not_running` without one, `502 daemon_refused` with its answer in `daemon`); they run off
the I/O thread. The topic `streamdeck.status` on `/api/v1/ws` pushes the changes.

```
GET    /api/v1/gui                                       every GUI program on the machine: {ok, body: {hosts: [...]}}
GET    /api/v1/gui/catalogue                             the GUI interfaces: interfaces[{name, level, state, commands[{method, params}]}]
GET    /api/v1/gui/state?target=                         a node's state: {ok, body: {host, target, interfaces, state, instance?}}
POST   /api/v1/gui/{method}                              a GUI command (memory.goto, screen.zoom): body its parameters and target?
```

The GUI control plane's methods ([command-interface.md section 16.4](./command-interface.md#164-the-gui-control-planes-methods)):
the program's windows and views, every GUI program on the machine. Each route answers the plane's result with 200
(`{ok, body}` or `{ok: false, error: not_found | bad_request | ambiguous | not_now | failed | timeout, message}`, a
refusal too), `404 no_gui` without a plane (headless), 400 for a body that is not a JSON object. Open: no session, no
companion scope. Every route is also a `/api/v1/ws` call.

```
GET    /api/v1/monitor[?instance=]                       everything: {host, clients, video, devices, instances: [{instance, index, model, emulator.stats, ...}]}
GET    /api/v1/monitor/{name}[?instance=]                one name: host.stats, host.clients, video.present, controllers.devices,
                                                         emulator.stats, debug.breakpoints, media.slots, recording.state, debug.labels, ttd.status, debug.analyzers,
                                                         debug.markup,
                                                         debug.cpuprofile,
                                                         debug.invariants,
                                                         controllers.state, game.events, devices.access, breakpoint_groups
GET    /api/v1/emulator/{id}/breakpoints/groups          {groups: [{name, total, active, ids}]} (the user breakpoints)
```

Monitoring ([command-interface.md section 17](./command-interface.md#17-monitoring)): the host process, the clients,
each instance's measured pace and its summaries; read-only, published state only (the I/O thread answers, no
emulation thread waits). `instance=` takes an id or an index (default the followed instance); `404` no such name or
instance. Each name but `breakpoint_groups` is a topic of the same name on `/api/v1/ws` and a surface readout. The
host's counts: `rest` counts every HTTP request but `/mcp` (that is `mcp`), the WebSocket `call`s (those are `ws`) and
an MCP tool's own calls back (`X-Unreal-Source: mcp`).

Control surface targets ([command-interface.md section 16.1](./command-interface.md#161-surface-targets-readouts-activity),
Stream Deck integration [targeting.md](../../../inprogress/2026-10-19-streamdeck-integration/targeting.md)). **"No id"
(T-1)**: every route that takes an optional instance (`/controllers/actions`, `/surfaces/context`, `/surfaces/readouts`,
the `/audio` and device routes without an id) acts on the followed instance - the active instance of the window the
user focused last - when the host has views (unreal-qt, the video wall); headless it stays the selected instance, else
the only one. A target object: `{instance, index, model, ram_kb, view: {id, name} | null, mode, pin, source}`.
Errors: `404` no such view, session or instance; `400` a target that does not parse, a session without a name; `409`
`not_now` (a view pin on a headless host), `Conflict` (a client's window, a surface's own session).

### Snapshots (Implemented Separately)
```
POST /api/v1/emulator/{id}/snapshot/save  ✅ Implemented
POST /api/v1/emulator/{id}/snapshot/load  ✅ Implemented
POST /api/v1/emulator/{id}/snapshot/transfer  ✅ Implemented — in-memory state transfer, see [automation.md](../../../features/automation.md#machine-state-transfer)
```

A file that needs another machine switches the model before it loads: a TS-Conf program (`.spg`) on a Pentagon becomes a TS-Conf (`TSL`, 4096K) instance with the media carried over, then the program loads there. A snapshot of a machine the running one cannot hold switches to the machine it was made on: a 128K `.z80` on a 48K to the model its header names (128K, +2, +2A, +3, Pentagon, Scorpion), a 128K `.sna` to a 128K, a Pentagon 512 file on a Pentagon 128 to a Pentagon 512; an `.szx` saved on another model to that model. These switch only when asked (`"switch_model": true`) or when the configuration has `[SNAPSHOT] SwitchModel=1`; otherwise the load is refused with the machine named. The answer then has `"model_switched": true`, `"model": "TSL"`, `emulator_id` (the new instance; use it from now on) and `previous_emulator_id`. With `"switch_model": false` (body field, or a query parameter with an upload) the load is refused with 409, `required_model` and `required_ram_kb`. MCP `load_software`, CLI `snapshot load`, Lua `snapshot_load` and Python `unreal.snapshot_load` share this rule, and so does opening the file in unreal-qt (menu, drag and drop, command line).

`POST /snapshot/transfer` takes exactly one of `to` (an existing instance; `check: true` only reports) or `model` (+
`ram_size`, `symbolic_id`, `start`: a new instance), and `keep_frame_position`. Answers: `200` the report (a check, or a
transfer into an existing instance), `201` a new instance (`target_id`, `model`, `ram_kb`, `state`), `422` a refused
report (nothing changed), `400` / `404` / `409` (the target's machine state coordinator refused) / `503` as
`{"error", "message"}`. The handler is a thin adapter over `StateTransferControl`, the verb the CLI (`snapshot
transfer`), Lua / Python (`transfer_state`), MCP (`transfer_state`) and the Qt menu (Machine > Transfer State To) call,
so their reports are the same; the route is also a WebSocket `call`
([websocket-interface.md](./websocket-interface.md#machine-state-transfer)).

### RZX Playback

Play RZX input recordings: the start snapshot loads, then every `IN` returns the recorded value and the interrupts follow the recorded fetch counts until the end, a desync (strict mode) or `rzx/stop`. The machine then runs live. `rzx/record` records one from the machine's state now. Terms and conventions: [command-interface.md §12](./command-interface.md#12-rzx-playback-and-recording).

```
POST /api/v1/emulator/{id}/rzx/play    ✅ Implemented
POST /api/v1/emulator/{id}/rzx/record  ✅ Implemented   {"path": "/runs/bug.rzx"}
POST /api/v1/emulator/{id}/rzx/stop    ✅ Implemented
POST /api/v1/emulator/{id}/rzx/seek    ✅ Implemented   {"frame": 5000}
GET  /api/v1/emulator/{id}/rzx/status  ✅ Implemented
```

**`rzx/record`** records from the machine's state now: `path` (on the emulator's host, its folder must exist) gets an SZX start snapshot and every `IN` value and interrupt interval (see [command-interface.md §12](./command-interface.md#12-rzx-playback-and-recording)). 409 with the reason when refused (already recording, a playback, TTD recording or replaying, a machine RZX does not cover, no such folder). **`rzx/stop`** then writes it: `{"stopped": true, "written": true, "path": "...", "frames": 1520, "bytes": 18431, "message": "RZX recording: 1520 frames written to ... (stopped)"}`; a reset, a snapshot load, a model change or the emulator's end write it too. `rzx/status` carries `"recording": {active, path, frames, interrupts, repeated, in_values, reason}` once the machine recorded, and its `summary` is the recording's line while one runs.

**`rzx/seek`** moves to the boundary after `frame` frames: back through the nearest keyframe, forward by playing on (see [command-interface.md §12](./command-interface.md#12-rzx-playback-and-recording)); the answer carries `rzx` and `summary`, a refusal is 409 with the reason. The status reports `keyframes`, `keyframe_bytes` and `keyframe_interval`.

**`rzx/play`** takes a JSON body, a multipart upload (`file`) or the raw file with `X-Filename` (then the options go as query parameters, e.g. `?desync_mode=tolerant`):

```json
{
  "path": "/games/greenberet.rzx",
  "desync_mode": "strict",
  "ei_short_frame_blocks_int": false,
  "ld_air_parity_quirk": false,
  "ignore_later_snapshots": false,
  "switch_model": true
}
```

A recording made on another model switches the model first (a new emulator, media kept). The answer names the machine that plays:

```json
{
  "status": "success",
  "emulator_id": "5fe49448-...",
  "model_switched": true,
  "model": "128k",
  "previous_emulator_id": "39bc75c8-...",
  "rzx": {"state": "playing", "frame": 0, "total_frames": 39041, "creator": "Spectaculator 62.552", "...": "..."}
}
```

With `"switch_model": false` a mismatch answers 409 with `"error": "model_mismatch"`, `required_model` and `required_ram_kb`. Other refusals (400): `bad_file`, `no_snapshot`, `unsupported_machine`, `snapshot_load_failed`.

**`rzx/status`**:

```json
{
  "loaded": true, "active": true, "state": "playing",
  "path": "/games/greenberet.rzx", "creator": "Spectaculator 62.552", "version": "0.12",
  "snapshot": "Z80 v2, hardware 3",
  "frame": 896, "total_frames": 39041, "progress": 0.023, "block": 1, "blocks": 1,
  "interrupts": 896, "desyncs": 0, "drift": -48, "max_drift": -2045, "snapshots_applied": 0,
  "options": {"desync_mode": "strict", "ei_short_frame_blocks_int": false, "ld_air_parity_quirk": false, "ignore_later_snapshots": false},
  "summary": "playing frame 896 / 39041 (2.3%), block 1 / 1, 0 desyncs"
}
```

After a desync: `"state": "desynced"`, `reason`, and `first_desync` `{kind: too_many_ins | too_few_ins | fetch_overrun, frame, block, expected, actual, pc, port}`. `snapshot/load` with an `.rzx` path plays it on the machine as it is (no model switch).

### Time-Travel Debugging

All TTD endpoints are scoped under `/api/v1/emulator/{id}/ttd/...` (`{id}` is the emulator UUID or index). Handlers: `core/automation/webapi/src/api/ttd_api.cpp`; OpenAPI schemas: `core/automation/webapi/src/openapi/openapi_ttd.inc` (`TTDStatusResponse`, `TTDSeekRequest`, …). The CLI equivalents and the background are in [command-interface.md §8](./command-interface.md#8-time-travel-debugging-ttd).

**Read the session rules first:** [command-interface.md → TTD Session Rules](./command-interface.md#ttd-session-rules) (states, 409 while recording, what wipes a session, reset keeps history, markers vs. bookmarks, the acceleration lock). The short version:

- States are `idle`, `recording`, `detached` (positioned in history, emulator paused).
- `seek`, `step-back`, `step-forward`, `step-instruction`, `find-last`, `reverse-step`, `reverse-step-over` and `reverse-continue` while recording pause the recording (D8): state `detached`, `recording_paused: true`; `POST /ttd/resume` at the paused point continues it, running into it continues it too, `POST /ttd/stop` ends it.
- `memory-at` at a frame start, `memory-diff` and `memory-series` read the store: a running machine runs on after the call and a recording keeps recording. A point inside a frame (`tinframe`), a read that replays or restores, and (while recording) a parent branch's frames or a segment evicted to its file pause the machine and the recording as above ([command interface, session rules](command-interface.md#ttd-session-rules)).
- While the machine stands inside the sound card's run (a General Sound breakpoint or step stopped it in the card's catch-up, at the frame end or in a host port access), `seek`, `step-back`, `step-forward`, `step-instruction`, `reverse-step`, `reverse-step-over`, `reverse-continue`, `resume`, `branches/{b}/switch`, `POST /ttd/branches` and `load` first leave it: the machine runs on to the next main CPU instruction start (the cards' stops dropped on the way, live and unrecorded) and pauses there, then the move goes on (a restore inside the card's run would leave the rest of that run on the restored machine). Only when it cannot leave (the machine's own thread or a CPU hold, a refused resume, not out within 2 s) the move answers **409 Conflict** with the reason. `POST /ttd/start` there answers `started: true, start_pending: true` with `state: "idle"`: the recording begins at the next frame boundary (`POST /ttd/stop` cancels it).
- No TTD route waits on the two HTTP workers. The verbs that take the session's control lock run on the emulator's
  serial queue (a thread per emulator while it has calls, gone after 2 s idle): one client's calls keep their order,
  and a verb waiting behind another client's search holds back no other request, socket or emulator. The long verbs
  (the job-capable ones and `activity`) run on the long-call pool. `position`, `status` and `journal/build/cancel`
  never wait for the lock and answer at once. Before this, a short verb waiting behind a search (`find-event`,
  `reverse-continue`) held its HTTP worker, and with both workers held the whole API, pings included, stopped
  answering (`tools/verification/webapi_ttd_under_load.py`, `tools/verification/mcp/test_parallel_calls.py`).
- `start` switches the `timetravel` feature on by itself.
- While recording (also while it is paused for browsing), `invalidate` returns **409 Conflict** whose `message` says why and to stop the recording first. Tape / disk load and eject (and disk autostart's insert), disk create and `/media` insert / eject / discard are accepted: the change is an event of the recording and lands at the next frame boundary (on a paused machine: the next frame it runs; the slot shows `pending` meanwhile); the recording goes on. A seek to before the frame a medium came in shows that slot empty; from that frame on (and back live) the medium is there. `end_recording` still ends the recording and changes the medium at once. A reset, a snapshot load and a change of the machine itself (ROM load, model switch, GS `switch_personality`, a slot change) are not refused: they END the session (one rule, see [command-interface.md → TTD Session Rules](./command-interface.md#ttd-session-rules); a new session starts only with the `ttdrestart` feature or a black box). On a stopped session the tape / disk loads, ROM reload, a host speed change and `invalidate` drop the history; a reset and a snapshot load stop the recording and keep it. `GET /ttd/status` → `last_drop_reason` names what dropped the last history. Switching `timetravel`/`debugmode` off stops the recording cleanly instead (history kept; `last_stop_reason`: `feature-off:<feature>`); a frame the history's store does not take stops it the same way (`last_stop_reason`: `capture-failed`), and so
does a full disk under the recording's folder (`disk-full`: under 128 MB free, the files finished whole; a new
recording is refused until there is space).
- While recording (and through `detached`) the host speed is locked to 1x and fast disk reads as off. Turbo mode, turbo tape and fast tape stay on (the recording keeps them).

Positions are always a pair `frame` (absolute frame number) + `tinframe` (offset inside the frame in T-states at the machine's top CPU clock: plain T-states on machines without a hardware turbo; ×2 on Scorpion/ATM Turbo 2+, ×4 on ZX-Evo - see [command-interface.md → Time](./command-interface.md#ttd-session-rules)).

**A seek to a frame without `tinframe`** lands at that frame's **end** (D13): the machine state and the picture are the frame's final ones, the same as `{frame N+1, tinframe 0}`; `arrived_at` names it `{N, <length of frame N>}`. When the history ends inside frame N (a recording paused at the present) it lands at that end. `POST /ttd/step-forward` / `step-back` from there count from `{N+1, 0}`. With `tinframe` (also 0) it lands exactly there and shows what the beam drew up to that point - at a frame's start, the previous frame's final picture. Ask for `tinframe 0` to land at the frame's start.

| Method | Path | Body / Query | Response fields | Status |
| :--- | :--- | :--- | :--- | :--- |
| `GET`  | `/ttd/status` | — | See "status response" below. | ✅ Implemented |
| `POST` | `/ttd/start` | Optional `{"journal": bool, "history_limit_frames": N, "history_limit_bytes": N, "black_box": bool, "minutes": N}`. `journal` also records the write journal (default false; see [command-interface.md → The write journal](./command-interface.md#ttd-session-rules)); ignored when already recording. The history limits are as `/ttd/history-limit`. `black_box` records as the black box (the engine): the last `minutes` (default 5, 1..1440), turbo and host speed stay free (the recording steps aside for them); absent or false is an explicit recording, which holds real speed. | `started`, `already_active`, `state`, `write_journal_enabled`, `history_limit_frames`, `history_limit_bytes`, `black_box`, `start_pending` | ✅ Implemented |
| `GET` / `POST` | `/ttd/journal` | `POST {"enabled": bool}`: switch the write journal at any moment, also while recording (a segment starts or ends at the instruction the machine is on; a running machine is paused for the switch and resumed). 400 without a boolean `enabled`. | `write_journal_enabled` (a journal is recorded now), `write_journal_setting` (the choice for recordings, also without a session), `write_journal_complete`, `write_journal_segments`, `write_journal_build`, `write_journal_records` | ✅ Implemented |
| `POST` | `/ttd/journal/build` | Optional `{"from_frame": N, "to_frame": N}` (default: the whole session). Replays those frames and adds their memory writes to the journal; covered frames are left as they are, the last frame and frames with a marker without its data are not built. About 2-4 ms per frame; answers when done (`GET /ttd/journal` shows the progress meanwhile). 409 while recording. | `ok`, `error` (when refused), `cancelled`, `frames_built`, `frames_covered`, `frames_refused`, `records`, and the journal fields above | ✅ Implemented |
| `POST` | `/ttd/journal/build/cancel` | — | `cancelled` (false when no build was running). The build stops after its current frame and keeps what it built | ✅ Implemented |
| `POST` | `/ttd/history-limit` | Optional `{"frames": N, "bytes": N}`: each optional, a missing one is kept, 0 = no limit (default); an empty body only reports. With a recording folder the limit only moves segments out of memory (their files keep them, a seek reads one back into the read-back cache; nothing is released, the journals stay); without one, while recording, the oldest checkpoints are released beyond either limit and the journals are cut at the new start, so a file saved afterwards replays its remaining frames exactly; two checkpoints always stay. 400 for a value that is not a non-negative integer. | `history_limit_frames`, `history_limit_bytes`, `history_bytes`, `evicted_checkpoints`, `disk_tier_active`, `evicted_to_disk_segments`, `evicted_to_disk_checkpoints`, `read_back_segments`, `read_back_bytes`, `read_back_capacity`, `read_back_loads`, `read_back_hits`, `read_back_failures`, `checkpoint_count`, `session_start_frame`, `current_end_frame`, `state` | ✅ Implemented |
| `POST` | `/ttd/stop` | — | `stopped` (false if it was not recording), `state` | ✅ Implemented |
| `POST` | `/ttd/invalidate` | Optional `{"reason": "..."}` (default `"WebAPI invalidate"`) | `invalidated`, `reason`, `state`. 409 while recording (stop first). | ✅ Implemented |
| `POST` | `/ttd/seek` | `{"frame": N, "tinframe"?: T}` *or* `{"bookmark": "label"}` | `reached`, `arrived_at {frame, tinframe}`, `halt_reason`, `blocking_marker {frame, tinframe, kind, reason}` (only when `halt_reason` is `external_event`), `state`, `bookmark` (bookmark seeks), `check {status, message, issues}` (how exactly the position came back: [Position check](./command-interface.md#ttd-position-check), also in `step-back` / `step-forward` / `step-instruction` / `reverse-step` / `reverse-continue` and in `status` while detached). 400 without `frame`/`bookmark` or with an empty label; 404 for an unknown bookmark. | ✅ Implemented |
| `POST` | `/ttd/step-back` | — | `stepped`, `frame`, `tinframe` (one frame back, same position inside the frame) | ✅ Implemented |
| `POST` | `/ttd/step-forward` | — | `stepped`, `frame`, `tinframe` (one frame forward, inside recorded history) | ✅ Implemented |
| `POST` | `/ttd/step-instruction` | Optional `{"dir": "back"\|"forward"\|"fwd"}` (default `back`) | `stepped`, `dir` (`back`/`forward`), `frame`, `tinframe` | ✅ Implemented |
| `POST` | `/ttd/reverse-step` | Exactly one of `{"count": N}` (instructions), `{"tstates": T}` or `{"scanlines": L}` (L lines of the machine's `t_line`; the t-state forms land on the nearest instruction start at or before the target). 400 for more than one or none. | `reached`, `mode` (`count`/`tstates`/`scanlines`), `tstates` (scanlines), `frame`, `tinframe` | ✅ Implemented |
| `POST` | `/ttd/reverse-step-over` | `{}` | `stepped`, `over_call` (the instruction before was a routine's return: the machine went back past the routine), `skipped` (over_call: the routine's instructions passed over), `call_out_of_reach` (the routine's start is older than the history or behind a barrier: one step back, on the return), `blocking_marker {frame, tinframe, kind, reason}` (that barrier), `pc`, `frame`, `tinframe`, `text` | ✅ Implemented |
| `POST` | `/ttd/reverse-continue` | `{"pcs": [A, B, ...], "phys_page"?, "all"?, "first_per_pc"?, "limit"?, "before_frame"?, "before_tin"?, "before"?, "from_frame"?, "condition"?}` — `pcs`: non-empty array of addresses 0..65535: numbers, or strings (decimal, `"0x.."`, `"#.."`, `"$.."`). `phys_page`: 0..255 or `"rom"` - only instructions run from that page. `all: true`: every hit, newest first, up to `limit` (default 100, 1..10000), and the machine does not move. `first_per_pc: true`: the same list, one hit per PC (its newest); the walk ends once every PC has its hit. `before_frame` [+ `before_tin`] or `before` (machine T): at or before that point (default: strictly before the current position). `from_frame`: not older than that frame. `condition`: only hits where this breakpoint condition holds at the instruction's start, with the machine as the replay has it there (the language of breakpoint conditions; `x@prev` is refused, `HITS` reads 0); a condition that does not compile is a 400 with the reason | `matched`, `pc`, `frame`, `tinframe`, `t`, `phys_page` (a number or `"rom"`); with `all`: `hits [{frame, tinframe, t, pc, phys_page}]`, `count`, `truncated`, `next_before` (pass it back as `before` for the next page); with `first_per_pc` also `pcs_without_hit` (the PCs that did not run in the searched window); `blocked_by_marker {kind, reason, frame, tinframe}` (only when a marker stopped it), `covered_from`, `covered_from_tinframe`, `covered_to`, `covered_to_tinframe` (the searched span; see [Search window](./command-interface.md#ttd-session-rules)). 400 for `before_tin` without `before_frame` | ✅ Implemented |
| `POST` | `/ttd/seek`, `/ttd/step-instruction`, `/ttd/reverse-step`, `/ttd/reverse-step-over`, `/ttd/reverse-continue` with `cpu` | `{"cpu": "gs", "instruction": N}` (seek), `{"cpu", "dir"?, "count"?}` (step-instruction, count default 1), `{"cpu", "kind": "over" \| "out"}` (step-instruction: the card's step over / out through the history), `{"cpu", "kind": "to", "pc", "max_frames"?}` (step-instruction: the card's run to the cursor through the history; not reached in the history or in `max_frames` frames, default 1000: `no_hit`, nothing moved), `{"cpu", "count"}` (reverse-step), `{"cpu"}` (reverse-step-over: the card's step over back), `{"cpu", "max_frames"?}` (reverse-continue, default 1000). `cpu`: `gs` / `neogs`, `ms` / `multisound` (`main`: the main CPU's verb) | `cpu`, `status`, `reached`, `from`, `target`, `message`, `card {cpu, known, instruction, pc, card_position, caught_up, main {frame, tinframe, pc, t_offset, inside}}`, `frame`, `tinframe` (the main CPU's boundary), `state`, `check`; reverse-continue adds `searched_frames`, `truncated`, `breakpoint {id, kind, address}`; step-instruction with `kind` adds `kind`, `searched_frames`, `history_end` (over / out), `truncated`, `breakpoint` (one ended the step), with `kind: "to"` also `cursor` and `hit`; a step back from a card past the history's end (stepped on live) lands at the history's newest card instruction with `history_end: true`; reverse-step-over adds `stepped`, `over_call`, `skipped`, `call_out_of_reach`, `pc`, `text`. `at_start` / `at_end` / `no_hit`: 200 with `reached: false`; `no_card` / `no_count` / `no_history` / `no_breakpoints`: 409; a bad option: 400. `GET /ttd/position` and `/ttd/status` carry `cards[]`. [TTD on a sound card's CPU](./command-interface.md#ttd-on-a-sound-cards-cpu) | ✅ Implemented |
| `POST` | `/ttd/probe-frames` | `{"probes": [{"probe": "exec"\|"read"\|"write"\|"port-in"\|"port-out", "address", "end"?, "page"?, "port_mask"?, "if"?}, ...], "from_frame"?, "to_frame"?, "limit"?}` (at most 16 probes, a game profile's shape, numbers or strings; or one probe's fields at the top level) | The frames each probe fired in, replayed as in real time ([`ttd probe-frames`](./command-interface.md)): `from_frame`, `to_frame` (the searched window), `replayed_frames`, `pruned_frames` (ruled out by the coverage index), `barrier_frames[]` (not searched) and `blocked_by_marker` (the first barrier), `probes[{probe, address, end?, page?, port_mask?, if?, error?, frame_count, hit_count, frames[], hits[], truncated}]` (`hits[i]`: the hits in `frames[i]`), `truncated` and `next_from_frame` (every list full: the next call's `from_frame`). The machine does not move. 400 for a malformed probe or more than 16; 409 when the window holds no complete recorded frame. | ✅ Implemented |
| `POST` | `/ttd/memory-at` | `{space, frame, tinframe?, offset?, length?}` (`tinframe`: a point inside the frame - its writes up to there are applied from the write journal, built for that frame by replay when missing; `ram` / `vram` / `cache` only, 400 for other memories): space `ram`, `ramN` or a memory the session records by name or alias (`sprinter.vram` / `vram`, `cache`, `neogs.ram`, `gs.ram`, `moonsound.wave`, `evo.flash` ...). `ram` / `ramN` offsets are physical: on a Pentagon in 48K mode Z80 `0xC000` is page 0, so `ram` offset `0xC000` is page 3, not what the CPU saw. Space `cpu`: `offset` is a Z80 address and the bytes are what the CPU saw at `frame` / `tinframe` (through its paging then; `offset + length` at most 65536). Space `cpu` without `frame`, or at the machine's own frame past the recorded history (a stopped recording the machine ran on from, or no recording at all): the machine as it stands now, no history needed | `space` (the engine's region), `offset`, `length`, `frame`, `at_frame` (the checkpoint read: the newest at or before `frame`), `exact`, `moment` (`frame_start`: the state at the frame's start, before its first instruction; `inside_frame`: at `tinframe`; `now`), `at_tinframe` (where the CPU stood: at a frame start, a few T past the boundary), `moment_text` (the moment in words), `hex`; space `cpu` adds `banks [{window, addr, kind (rom / ram / cache), page, name}]` (the mapping of each 16 KB window there) and is exact in history (it replays to the point silently and restores the machine); read now it adds `live: true` and `at_tinframe` (where the machine stands; `exact` is false when a `tinframe` asked for another T-state). 409 for a point of space `cpu` outside the history that is not the machine's own frame (the message names the history's end and the machine's frame). The machine does not move. 400 for a memory not recorded or a frame before the first checkpoint | ✅ Implemented |
| `POST` | `/ttd/memory-diff` | `{space, from_frame, to_frame, limit?}` | `space`, `at_from`, `at_to`, `changed_bytes`, `ranges` [{`offset`, `length`}] (default limit 100), `truncated`; `ramN` compares that page only | ✅ Implemented |
| `POST` | `/ttd/memory-series` | `{ranges, from_frame?, to_frame?, step?, frames?, changes_only?, format?, limit?, max_bytes?}`: `ranges` a string `"[space:]offset:length, ..."` or an array of such strings or of `{space?, address \| offset, page?, length}` (space `cpu` when absent; at most 16 ranges, 65536 bytes per frame); `frames` an ascending array instead of `from_frame` / `to_frame` / `step`; `format` `base64` (default) / `hex` / `values` | Memory at the start of every frame asked, in one walk of the checkpoints ([`ttd memory-series`](./command-interface.md)): `ranges` (resolved: `space`, `offset`, `length`), `format`, `first_frame`, `last_frame`, `from_frame` / `to_frame` / `step` or `frames_asked`, `changes_only`, `moment` (`frame_start`), `moment_text`, `rows [{frame, exact, at_frame?, at_tinframe, changed?, data [one per range]}]`, `row_count`, `frames_read`, `pieces_decoded`, `restored_frames`, `truncated`, `next_from_frame?`, `limits {limit, max_bytes, bytes_per_row}`. The machine does not move. 400 for a malformed option or a frame outside the history, 404 for a piece not recorded by then | ✅ Implemented |
| `POST` | `/ttd/screen-at` | `{frame, which?, format?, area?, encoding?}`: `which` `shown` (default) / `normal` / `shadow`, `format` `png` (default) / `bitmap` / `attributes` / `raw`, `area` `full` / `screen` (shown png), `encoding` `base64` / `hex` (bytes) | A past frame's screen ([`ttd screen-at`](./command-interface.md)): `frame`, `which`, `format`, `shadow_capable`, `border`, `shown {at_start, at_end {screen, page, p7ffd}, changed_during_frame, flips [{tinframe, screen}], flip_samples}`, `moment_text`, `data`; a PNG adds `mime`, `width`, `height`, `size` (and `area`), the bytes add `screen`, `page`, `offset`, `length`, `encoding`. The machine does not move; a running one is held for the replay only and goes on (a recording pauses for it and stays parked). 400 for a frame that has not ended inside the history or `shadow` on a 48K, 409 for a replay barrier inside the frame | ✅ Implemented |
| `POST` | `/ttd/find-last` | See "find-last request" below | `found`; on a hit `frame`, `tinframe`, `pc`, `value`, `phys_page` (`null` for ROM / no RAM page / another space), `access`, `space`, and `addr` (space `ram`) or `offset` (space `vram` / `cache`); with `changes_only` also `t` and `old_value` (the byte the write replaced; `null` when unknown); with `all`: `hits [...]` (each as above plus `t`), `count`, `truncated`, `next_before`; when a marker blocked the search `blocked: true`, `marker_frame`, `marker_tinframe`, `marker_kind`, `marker_reason`; always (unless refused) `covered_from`, `covered_from_tinframe`, `covered_to`, `covered_to_tinframe` - the searched span | ✅ Implemented |
| `POST` | `/ttd/port-events` | `{"event": "key", "arg": "space", ...options}` | "When did the program ...": `event`, `direction` (`in`/`out`), `count`, `truncated`, `scanned`, `context`, `hits` (`index`, `frame`, `tinframe`, `port`, `value`, `pc`, `ay_register` for AY queries; `device`, `tags` and `what` - the port map's device, its tags and the access in words (`"AY: select register 7 (mixer)"`, `"FDC: command Read sector (#80)"`); `rows` and `keys` for a ULA read; with `context` (default on, off while recording) `registers` and `stack_top` at the instruction, or `context_error`). Works while a recording runs (on the engine: it holds the CPU for the read). 409 without port journals, or when a long run keeps the CPU busy (pause and ask again). See "port-events request" below | ✅ Implemented |
| `POST` | `/ttd/resume` | Optional `{"frame": N, "tinframe"?: T}`; default is the current position | `resumed`, `frame`, `tinframe`, `state`. Truncates everything after the point and records again; resumes the emulator on success. Fails (`resumed: false`) from `idle` — seek first. | ✅ Implemented |
| `GET`  | `/ttd/position` | — | `current {frame, tinframe}`, `session_end {frame, tinframe}`, `state`, `history`, `first_frame`, `paused`, `fps` (the machine's unscaled frame rate). The bounds come from the TTD's published cursor: the read never parks the machine (companions poll it at 50 Hz) | ✅ Implemented |
| `GET`  | `/ttd/markers` | — | `count`, `markers[] {frame, tinframe, kind, reason}` — kinds `tape_control`, `disk_write`, `debugger_edit` (a tool edit made while recording), `other`; `hardware_reset` is reserved and never written (a reset stops the recording instead) | ✅ Implemented |
| `GET`  | `/ttd/bookmarks` | `?tag=T` (only those), `?text=true` (one line per bookmark in `text`) | `count`, `bookmarks[] {frame, tinframe, label, branch, color, note, tags[], context, watch[]}` (`branch`: the branch holding the moment; `color`: the tag palette's index 0..31 or null) (time-sorted); `context` = `{pc, sp, af, bc, de, hl, ix, iy, iff1, im, p7ffd, code_page, code_kind, instruction, text}` or null; `watch[] {address, length, bytes[]}` | ✅ Implemented |
| `POST` | `/ttd/bookmarks` | `{"label": "...", "frame"?: N, "tinframe"?: T, "note"?: "...", "tags"?: ["a"], "watch"?: ["#A130", "#A140:4"], "color"?: 0..31, "context"?: true}` — no `frame` = current position. The context (registers, the instruction at PC, the watched bytes) is taken once: the current position live, another moment by one silent seek with the machine put back. Label: non-empty, at most 63 characters, unique per session; note at most 4096 characters; at most 8 tags of 1..31 of `[A-Za-z0-9_.-]`; at most 8 watched ranges of 1..16 bytes. | **201** with `added`, `label`, `frame`, `tinframe`, `bookmark`, `text`. 400 for a missing/empty/overlong label or a bound broken; 409 for a duplicate label or a position outside the timeline. | ✅ Implemented |
| `PUT` | `/ttd/bookmarks/{label}` | `{"note"?: "...", "append"?: true, "tags"?: [..], "add_tags"?: [..], "remove_tags"?: [..], "rename"?: "...", "color"?: 0..31 \| -1 \| "none"}` | `updated`, `bookmark`, `text`. 400 for nothing to change or a bound broken, 404 for an unknown label, 409 for a taken new label. The time and the context stay. | ✅ Implemented |
| `GET`, `POST` | `/ttd/export-bookmarks` | `format` = `markdown` (a WALKTHROUGH section, default) \| `profile` (comment lines for a game profile's header) \| `json`; `tag`, `title`, `path` (also written there, on the emulator's machine); query or JSON body | `format`, `count`, `tag`, `text`, `path`, `bytes`. 400 for an unknown format, 409 when the file cannot be written. The machine does not move. | ✅ Implemented |
| `DELETE` | `/ttd/bookmarks/{label}` | — | `removed`, `label`; 404 for an unknown label | ✅ Implemented |
| `GET` | `/ttd/branches` | `?scope=all\|lineage`, `created_by` (prefix), `tag`, `name_prefix`, `pinned=true\|false`, `run`, `min_length` / `max_length` (frames), `created_after` / `created_before` (Unix seconds), `limit` (default 1000), `offset` | `branches[] {id, guid, name, parent, fork {frame, tinframe} \| null, end {frame, tinframe}, length, created_by, created_host_micros, reason, run, tags[], note, pinned, children, active, on_lineage}`, `total` (matching rows), `count` (all branches; 1 without branches: the trunk), `active`, `viewed`, `previous` (the branch `to=previous` goes to; null: none), `lineage[] {branch, from {frame, tinframe}}`, `forks_here[] {id, name, frames}` (the branches leaving the timeline at the current moment's frame: a debugger's "fork here"), `text` (one line per row, `*` the active one). A resume in the past keeps the old future as a branch `resume N`; without branches the list is empty. A published copy: the machine never parks. 400 for a bad `scope`, `pinned`, `limit` or `offset`. | ✅ Implemented |
| `POST` | `/ttd/branches` | `{"frame"?: N, "tinframe"?: T, "branch"?: "..." (fork on that branch, at `frame` / `tinframe` on it, default its end), "name"?, "reason"?, "note"?, "tags"?: [..], "pinned"?, "run"?, "created_by"? (default `webapi`), "media"?: "ask\|empty\|keep", "run_frames"?: N (0..10000), "input"?: ["frame:key[+key][:hold\|:down\|:up]", ..], "read"?: ["addr[:len]", ..], "poke"?: ["addr=byte", ..], "regs"?: ["name=value", ..], "go_back"?: true}` | An explicit branch at the moment (default the current one); it stays while empty (reason `create` / `create: <reason>`). `poke` / `regs` change the new branch first, recorded as tool edits the branch replays (`poked`, `registers_set`). With `run_frames` it runs and records that many frames there pressing the keys of `input` (frame from the branch start, hold default 2, 1..1000 frames; `joy.<button>` for the joystick, `frame:release_all`), reads `read` (Z80 memory, len 1..256) and with `go_back` returns to the branch and moment it started from. `created`, `branch {...}`, `parent`, `at {frame, tinframe}`, `ran_frames`, `aborted` (control taken back), `end`, `reads[] {address, length, bytes[], hex}`, `returned_to`, `media`, `state`, `text`; `created: false, needs_decision: true` with the media to decide when `media` is `ask`. Runs off the WebAPI workers. 400 for a bad option or input line, 404 for an unknown `branch`, 409 without a history, at a moment outside it or inside the sound card's run. Asked while recording, the recording ends at its last committed frame and `go_back` returns there. | ✅ Implemented |
| `POST` | `/ttd/branches/prune` | the list's filters (`run`, `created_by`, `tag`, `name_prefix`, `pinned`, `min_length`, `max_length`, `created_after`, `created_before`; at least one), `"dry_run"?: false` (default true) | `dry_run`, `would_delete[]` / `deleted[]` `{id, guid, name, length}`, `kept[] {id, guid, name, reason}` (the active lineage, pinned branches and the branches holding them), `frames`, `file_bytes`, `memory_bytes_freed`, `text`. 400 without a filter. | ✅ Implemented |
| `GET` | `/ttd/branches/{branch}` | `{branch}`: an id (0 = the trunk), a GUID or a name, URL-encoded | `branch {...}` (as in the list), `children[] {id, guid, name, fork, length}`, `ancestors[]` (from the trunk), `files[]` (its segment files), `file_bytes`, `folder`, `active`, `text`; 404 for an unknown branch | ✅ Implemented |
| `PATCH` | `/ttd/branches/{branch}` | `{"name"?: "...", "note"?: "...", "tags"?: [..], "add_tags"?: [..], "remove_tags"?: [..], "pinned"?: true, "color"?: 0..31 \| null}` (only the fields given change; `color` is the tag palette's index as a bookmark's, `null` / `-1` / `"none"` clears it) | `updated`, `branch` (with `color`: the index or `null`), `text`. 400 for nothing to change or a bound broken, 404 for an unknown branch, 409 for a name another branch has. The edit is kept on disk at once, appended next to the data (the live recording's `branches.tdx`, the loaded file's `<file>.meta`; [storage.md §4.2](../../../inprogress/2026-11-08-ttd-branches/storage.md)). | ✅ Implemented |
| `DELETE` | `/ttd/branches/{branch}` | `?force=true` (pinned branches go too) | `deleted`, `removed[]` (ids: the branch and its descendants), `removed_names[]`, `text`. 404 for an unknown branch; 409 for the trunk, a branch of the active lineage, or a pinned one without `force` (the message names them). | ✅ Implemented |
| `POST` | `/ttd/branches/{branch}/switch` | `{"frame"?: N, "tinframe"?: T}` (default: the branch's end) | `switched`, `branch {...}`, `arrived_at {frame, tinframe}`, `state`, `check`, `text`. The branch becomes the active one, the history shown its lineage, a later resume continues it. 400 for non-integer `frame` / `tinframe` or `tinframe` without `frame`, 404 for an unknown branch, 409 when refused (recording, a moment off the branch). | ✅ Implemented |
| `POST` | `/ttd/branches/switch` | `{"to": "previous" \| "next_sibling" \| "prev_sibling"}` | as the switch above, plus `fork_frame` and `siblings` for a sibling. `previous`: the branch left last (each switch and each fork leaves one; again: further back). A sibling: the next / previous branch at the nearest fork of the lineage (the last fork at or before the current moment, else the first after it), by creation, wrapping. 400 for another `to`, 404 with no previous branch or one branch at the fork, 409 as above. | ✅ Implemented |
| `POST` | `/ttd/export-clip` | `{"from": F, "to": T, "path": "<dir>", "chunk": N}` (`chunk` optional, default 500) | Frames F..T as a lossless clip in `path` (created if missing): final picture, plane B when `zxdlss` is on, frame meta. Answer: `ok`, `frames`, `bytes`, `planeb`, `width`, `height`, `seconds`, `path`; `error` when it fails (400). 400 for missing or non-numeric fields; 409 while recording. See [command-interface.md → Exporting a clip](./command-interface.md). | ✅ Implemented |
| `POST` | `/ttd/dump` | `{"path": "...", "lineage"?: true}` (every branch by default; `lineage: true` only the active branch's lineage as one linear history) | `ok`; on success `path`, `bytes`; on failure `error` and `message` (the real reason, with the system's words), `reason` (`io`, `session`, `no_space`, `too_large`), `path` and `partial_removed` (the file is written as `<path>.partial` and renamed when whole; a failure removes it, and a file already under the name stays). 400 without `path`; 409 when the file system refuses the file (no folder, no permission, an I/O error) or there is no session; **507** only for a full disk or quota; 500 for a limit of the format. See "Sessions on disk" in [command-interface.md](./command-interface.md) (TTD). | ✅ Implemented |
| `POST` | `/ttd/load` | `{"path": "..."}` - a `.ttd` file, or a recording's folder (or one of its `segment-NNNN.ttd` files): its segments are joined and loaded | `ok`, `path`, `checkpoint_count`, `session_start_frame`, `current_end_frame`, `state` (`idle`). 400 without `path` or when the file is refused (`ok: false`, `error` — e.g. a model mismatch naming both model ids); 404 if the file cannot be opened. | ✅ Implemented |
| `GET` | `/api/v1/ttd/file-info` (no `{id}`) | `?path=<file.ttd>` | A `.ttd` file read without loading it: `ok`, `path`, `file_bytes`, `schema_version`, `flags`, `captured_at_unix_ms`, `recorded_by`, `session_state`, `session_start_frame`, `session_end_frame`, `checkpoint_count`, `page_slot_count`, `sections{...}`, `machine{model_id, model, ram_page_bound, rom_signature, peripheral_mask, peripherals, not_recorded, general_sound, turbo_sound}` (`not_recorded`: devices fitted but deliberately not recorded, e.g. `gs-lw`), `peripherals_from_header`. 400 without `path` or for a file that is no readable `.ttd` (`ok: false`, `error`); 404 if it cannot be opened. Keys: [command-interface.md → Reading a file before loading it](./command-interface.md). | ✅ Implemented |
| `GET`  | `/ttd/coverage/probe` | `?frame=N&kind=executed\|written\|read&addr_from=A1&addr_to=A2&phys_page=P` | `frame`, `kind`, `addr_from`, `addr_to` (as `"0x%04X"` strings), `phys_page` (if given), `touched`, `index_available`. Frames outside the covered window return `index_available: false, touched: false`. 400 for missing `frame`, invalid `kind`, `addr_from > addr_to`, `phys_page > 255` or non-numeric values. | ✅ Implemented |
| `GET`  | `/ttd/coverage/scan` | `?from_frame=F1&to_frame=F2&kind=…&addr_from=A1&addr_to=A2&phys_page=P&limit=L&order=oldest\|newest&ranges=true` (default limit 200, at most 10000; `phys_page` 0..255 or `rom`, the bucket all ROM shares) | `kind`, `addr_from`, `addr_to`, `phys_page`, `order`, `exact`, `frames[]` (or with `ranges=true` `ranges[[from, to], ...]`: runs of consecutive matching frames, `limit` counts runs), `first_match`, `last_match` (the true oldest / newest match in the window, also when the list is cut), `matching_frames`, `scanned_frames`, `truncated`, `index_available`, and `covered_from`/`covered_to` when the index is available. `order=newest` lists the newest matches first. A cut list carries the cursor: `next_from_frame` (oldest order) or `next_to_frame` (newest order) - pass it back as `from_frame` / `to_frame`. `exact: false` (no `phys_page` on space `ram`): the offset matched on every page and 16 KB window, so a frame may hold another page's access. Same 400 validation as probe (plus `limit` 1..10000). | ✅ Implemented |
| `GET`  | `/ttd/coverage/rare` | `?from_frame=F1&to_frame=F2&kind=…&addr_from=A1&addr_to=A2&phys_page=P&space=S&max_frames=N&limit=L` (default `max_frames` 1, at most 1000; `limit` 200 blocks, at most 10000) | Rare code or data in one call: the keys of the range touched in at most `max_frames` frames of the window, neighbouring keys of one page with the same frames joined into a block (executed: up to 4 bytes apart, written / read: adjacent), rarest first. `blocks[]`: `phys_page` (0..255 or `rom`; or `space` + `offset_from`), `page_offset_from` / `page_offset_to`, `addr_from` / `addr_to` (the CPU address where the page was mapped at the start of the block's first frame, when exactly one window showed it), `keys`, `frame_count`, `frames[]`. Totals: `distinct_keys`, `rare_keys`, `rare_blocks` (also when the list is cut), `scanned_frames`, `unindexed_frames` (frames the index holds no set for: their keys are not counted), `truncated`, `index_available`, `covered_from` / `covered_to`. Same 400 validation as scan. | ✅ Implemented |
| `GET`  | `/ttd/coverage/summary` | `?from_frame=F1&to_frame=F2&kind=K&bucket_size=B&limit=L` (default limit 100; `bucket_size=0` = automatic) | `from_frame`, `to_frame`, `bucket_size`, `bucket_count`, `buckets[] {frame_start, frame_end, executed_distinct, written_distinct, read_distinct, has_keyframe}`, `index_available`, and `covered_from`/`covered_to` when available | ✅ Implemented |
| `GET`  | `/ttd/timeline` | `?from_frame=F1&to_frame=F2&min_phase_ms=M&ports=false&buckets=true&limit=L&bucket_size=B&file=PATH&branch=B` (`file`: a `.ttd` file or a recording's folder read without loading it, the answer a load would give, this session untouched and never parked; `branch` with `file` only: the file's line, default its saved active one; phases cut per frame, shortest `min_phase_ms`, default 200; `buckets=true` adds an overview of `limit` buckets, default 20, at most 500) | `from_frame`, `to_frame`, `bucket_size`, `bucket_count`, `truncated`, `fps`, `devices[] {name, tags}`, `phases[] {frame_start, frame_end, tags[], executed, written, read, ram_pieces, screen_frames, halted_frames, in, out, sectors, vectors, key_events, keys[], input_other, net_events, ula_reads, border_outs, beeper_toggles, border_changes, paging_changes, length_changes, writes, devices[] {device, in, out} / {slot, sectors} (media read from the host: hard disks, SD, CD) / {region, frames} (a device memory region - a card RAM, a video RAM, a font - and the frames it changed in) / {state, frames} (a device's state blob `device.<instance>` and the frames it changed in), busiest_frame}`, `states_every_frame[]` (the blobs that changed in every frame of the window, a clock or counter: left out of the phases), `buckets[]` (with `buckets=true`), `events[] {frame, tinframe, kind, text}`, `missing[] {fact, reason}` (`writes`, `ports`, `coverage`; after a session loaded from a file `halt`, and `screen` on a model other than the ULA ones: the captured screen layouts are not kept there), `screen_frames` = frames that wrote a byte the picture reads in its video mode at that frame, `cost {frames, port_records, ms}`; with `file` also `file`, `branch`, `model` (the recorded one; on an instance of another model `missing[]` names `ports`); 503 without history, with `file` 404 for a file or branch not found and 400 for an unreadable file or `branch` without `file` | ✅ Implemented |
| `GET`  | `/ttd/cause-chain` | `?addr=A[&phys_page=P]` or `?reg=R` (A F B C D E H L IXH IXL IYH IYL I R, AF BC DE HL IX IY SP, primed A' ... L'), `&frame=F&tinframe=T` (default: the current position), `&depth=D` (1..16, default 4), `&max_links=N` (1..256, default 32), `&max_frames=M` (1..1000, default 50), `&flags=true` (follow F), `&text=true` (the indented lines too) | `target {kind, name, addr, phys_page \| reg, frame, tinframe}`, `links[] {id, parent, depth, kind, name, value, frame, tinframe, pc, code_page, text, inputs[], detail, stop}` (depth first: a link's inputs follow it; kinds `store`, `load`, `copy`, `computed`, `constant`, `port`, `block`, `modify`, `return`, `interrupt`, `refresh`, `initial`, `rom`, `device`, `stop`), `stops`, `frames_traced`, `ms`, `text`. Replays what it needs and puts the machine back; pauses a live recording. 400 for a bad target or option, 503 without history | ✅ Implemented |
| `GET`  | `/ttd/backtrace` | `?frame=F&tinframe=T` (default: the current position), `&max_depth=N` (1..64, default 16), `&max_slots=N` (1..4096, default 256), `&text=true` (one line per frame too) | `at {frame, tinframe}`, `pc`, `code_page`, `sp`, `routine` (the routine the PC is in), `frames[] {depth, kind (call, rst, interrupt), slot, return_address, caller_pc, caller_page, text, frame, tinframe, callee, routine, data_words}` (innermost first), `stop` (`max_depth`, `max_slots`, `top_of_memory`, `rom`, `before_session`, `barrier`), `stop_slot`, `slots_scanned`, `data_words`, `frames_traced`, `ms`, `text`. Each stack word named by its last write and that write's instruction; replays what it needs and puts the machine back; pauses a live recording. 400 for a bad option, 503 without history | ✅ Implemented |
| `GET`  | `/ttd/find-event` | `?kind=mem\|screen\|exec\|port\|border\|key`; mem: `&addr=A[&phys_page=P]&cond=changed\|increased\|decreased\|equals\|becomes\|differs\|bit_set\|bit_clear[&value=V\|&bit=B][&size=2][&exact=true]`; screen: `&cond=change\|cleared&min_changed=PCT` (default 50); exec: `&addr=A[&addr_to=B][&phys_page=P][&max_frames=N]`; port: `&dir=in\|out&port=P[&port_mask=M][&value=V][&value_mask=M]`; border: `[&value=C]`; key: `[&key=K][&pressed=false]`; all: `&order=first\|last&from_frame=F&to_frame=T&limit=N` (1..100, default 1), `&text=true` | `event {kind, cond, order, addr, addr_to, phys_page}`, `hits[] {frame, tinframe, pc, code_page, text, before, after, device, why}`, `window {from_frame, to_frame}`, `more`, `next_from_frame` \| `next_to_frame`, `barriers[]`, `missing[]`, `frames_scanned`, `frames_replayed`, `ms`, `text`. Frames filtered from the stored history, only hit frames replayed; the machine stays; pauses a live recording. 400 for a bad kind, condition, option or window, 503 without history | ✅ Implemented |
| `GET`  | `/ttd/explain-frame` | `[?frame=F][&sections=time,routines,interrupt,paging,ports,memory,screen,input,markers][&limit=N]` (1..100, default 8), `&text=true` | `frame`, `frame_t`, `end_t`, `partial`, `barrier`, `instructions`, `time {isr, halt, code}`, `routines[] {pc, code_page, isr, start, calls, t, own_t, insns, caller, label}`, `more_routines`, `interrupts_enabled`, `interrupts[] {tinframe, mode, vector, entry, t, returned, returned_to, before_frame}` (`before_frame`: acknowledged in the frame before, still running at its start; IFF1 off at the start replays the frame before too, `frames_replayed` 2), `paging[] {tinframe, pc, bank, page, was}`, `more_paging`, `ports[] {dir, device, port, many_ports, count, tinframe, pc, values[], more_values, rows, keys[]}`, `more_ports`, `memory[] {region, phys_page, offset, addr, length, changed, written, before, after, device, writers[] {pc, code_page, text, count}, more_writers}`, `more_memory`, `screen {bytes, changed, pixels, attributes, switched, border[] {colour, count}}`, `input {held[], events[] {tinframe, key, pressed}}`, `markers[]`, `frames_replayed`, `ms`, `text`. One replay of the frame; the machine stays; pauses a live recording. 400 for a bad section, limit or a frame outside the history, 503 without history | ✅ Implemented |
| `GET`  | `/ttd/inputs` | `[?from_frame=F][&to_frame=G][&branch=B][&kinds=key,joystick,...][&limit=N]` (1..100000, default 1000), `&text=true` | `branch`, `from_frame`, `to_frame` (with none given: the lineage's end), `count` (events in the range), `more_events`, `events[] {frame, tinframe, kind, device, pressed[], released[], state, dx, dy, x, y, steps, value, net_index}` (only the fields of its kind), `spans[] {device, control, from {frame, tinframe}, to {frame, tinframe} | held: true}` (overlapping the range, by press, paired over the whole lineage), `more_spans`, `devices[]`, `ms`, `text`. Reads while a recording runs. 400 for a bad frame, range, kind or limit, 404 for an unknown branch, 503 without history | ✅ Implemented |
| `GET`  | `/ttd/activity` | `[?from_frame=F][&to_frame=G][&columns=N]` (1..2000, default 200) `[&rows=R]` (cpu, default 32) `[&page_rows=P]` (ram, default 8; both powers of two) `[&space=auto\|cpu\|ram][&kinds=executed,written,read]`, `&text=true` | Memory activity as an address x time grid from the coverage index: `from_frame`, `to_frame`, `bucket_size`, `columns`, `space` (the one answered), `covered`, `covered_from`, `covered_to`, `unmapped_frames` (cpu: frames without the mapping, skipped), `rows[] {page (ram: a number or "rom"), from, to, label}`, `grid {executed, written, read}` (per row a list of distinct addresses per column, an empty list when all zero; only the kinds asked and indexed), `max {per kind}`, `ms`, `text`. 400 for a bad frame, range, size, space or kind, 503 without history | ✅ Implemented |
| `GET`  | `/ttd/watches` | — | The session's watch list (TTD Studio G5, at most 16 memory variables in their order, kept with the recording: appended at each edit, saved by `ttd dump`, read back by a load): `watches[] {name, space, address, page (null: none), size, signed, format, view, range}` (`range`: the `memory-series` range), `count`, `max`, `revision` (the `ttd.watches` topic's), `text` | ✅ Implemented |
| `PUT`  | `/ttd/watches` | body `{"watches": [{name, space, address \| offset, page, size, signed, format, view}, ...]}` | The whole list in its order (an empty list clears it); the list as `GET` answers it. 400 for a broken entry, two of one name or more than 16 | ✅ Implemented |
| `POST` | `/ttd/watches` | body `{name, address, space?: cpu \| ram7 \| ..., page?, size?: 1 \| 2, signed?, format?: dec \| hex \| bin, view?: values \| graph, position?}` | Adds a watch (at `position`, default the last): 201 with the list; 400 for a bad field, 409 for a name taken or a full list | ✅ Implemented |
| `PATCH` | `/ttd/watches/{name}` | body: the fields to change `{new_name, address, space, page, size, signed, format, view}` | Changes a watch: the list; 404 for an unknown name, 409 for a new name another watch has | ✅ Implemented |
| `DELETE` | `/ttd/watches/{name}` | — | Removes a watch: the list; 404 for an unknown name | ✅ Implemented |
| `POST` | `/ttd/watches/{name}/move` | body `{"position": P}` (0 the first; past the end: the last) | Moves a watch: the list; 404 for an unknown name | ✅ Implemented |
| `GET`  | `/ttd/diff` | `?from_frame=F[&from_tinframe=T][&to_frame=G[&to_tinframe=T]]` (default to: the current position), `[&sections=cpu,paging,memory,screen,devices,between]`, `[&limit=N]` (1..200, default 16), `[&writers=false]`, `&text=true` | `from`, `to` `{frame, tinframe}` (the moments taken: the first instruction boundary at or after each T), `backwards`, `registers[] {name, before, after}`, `latches[] {name, before, after}`, `slots[] {address, before, after, before_other_half, after_other_half}`, `memory {changed, pages, ranges[] {region, page, offset, address, length, changed, before[], after[], last_write {frame, tinframe, pc, address, text}, no_cpu_write}, more}`, `screen {bytes, pixels_changed, attributes_changed, switched, border_before, border_after}`, `devices {changed[] {name, bytes, changed, described, counters_only, fields_changed, counters_changed, fields[] {name, offset, size, changed, counter, before, after}, more_fields}, more, same, counters_only}` (fields: the other fields first, then the counters, at most `limit`; `before` / `after` for fields of 8 bytes or less, little endian; a device whose counters alone moved is listed after the others), `between {frames, t, keys_held[], keys[] {frame, tinframe, key, pressed}, more_keys, markers[], barrier}`, `writer_searches`, `ms`, `text`. Two silent seeks; the machine stays; pauses a live recording. 400 for a bad section, limit or a moment outside the history, 503 without history | ✅ Implemented |

Query parameters for the coverage routes accept decimal or `0x` hex. `to_frame` defaults to the session end, the address range to the whole 64K, and `kind` to `executed` (probe/scan) or all kinds (summary).

There are no `/ttd/clear`, `/ttd/timeline`, `/ttd/step` or `/ttd/resume_from_here` routes: use `/ttd/invalidate`, `/ttd/step-back` / `/ttd/step-forward` / `/ttd/step-instruction` and `/ttd/resume`.

**`GET /ttd/status` response shape:**

```json
{
  "state": "idle",
  "ttd_available": true,
  "session_start_frame": 98,
  "current_end_frame": 397,
  "checkpoint_count": 301,
  "page_store_bytes": 40960,
  "page_store_used_bytes": 665600,
  "baseline_frames_captured": 2159,
  "session_heap_bytes": 1043968,
  "loaded_from_file": false,
  "source_path": "",
  "captured_at_unix_ms": 0,
  "model_id": 0,
  "model_ram_pages": 8,
  "machine": {"model_id": 1, "model": "PENTAGON", "ram_page_bound": 8, "rom_signature": "0x...",
              "peripheral_mask": 142, "peripherals": ["tape", "betadisk", "turbosound", "kempston-mouse"],
              "not_recorded": [], "general_sound": "none", "turbo_sound": "turbosound"},
  "recorded_by": null,
  "write_journal_enabled": true,
  "write_journal_complete": false,
  "write_journal_segments": [{"from_frame": 120, "from_tinframe": 7, "to_frame": 240, "to_tinframe": 18211}],
  "write_journal_build": {"active": false, "done": 0, "total": 0},
  "write_journal_records": 729025,
  "write_journal_bytes": 8748300,
  "coverage_index_frames": 300,
  "coverage_index_bytes": 13926,
  "bookmark_count": 0,
  "input_event_count": 10,
  "external_event_count": 0,
  "input_history_complete": true,
  "port_journal_active": true,
  "port_journal_off_reason": null,
  "port_read_count": 8225,
  "port_write_count": 15520,
  "port_journal_bytes": 9234,
  "port_replay_value_mismatches": 0,
  "port_replay_divergences": 0,
  "recording_folder": null,
  "last_drop_reason": null,
  "last_stop_reason": null,
  "unavailable_reason": null
}
```

`state` is `idle`, `recording` or `detached`. Only when the session has branches the status also carries `branch {id, guid, name}` (the active branch), `viewed_branch` (the branch the current moment belongs to) and `branch_count`. `recording_folder` is the folder the session's segment files are written to as it records (`~/.unreal-ng/ttd/<date-time>-<name>/`, the engine in unreal-qt and the automation app; deleted with its session; kept after a crash and when a black box restarts after an acceleration or a machine change, removed by the startup cleanup 7 days after its process ended), null when none. `POST /ttd/load` takes such a folder (or one of its segment files) as `path`. `last_drop_reason` is `null` until something drops a history, then names it (e.g. `"snapshot-load"`). `unavailable_reason` is `null` unless time travel is not available for this machine at all (a ZX-Poly member); then `/ttd/start` answers **409 Conflict** with it as `message`. `start_pending` is true while a start asked inside the sound card's run waits for the next frame boundary. When the build has no TTD engine the response still comes back with `ttd_available: false`, `state: "idle"` and zero counters. Field meanings: [command-interface.md → Status fields](./command-interface.md#status-fields).

**`POST /ttd/seek` response shape:**

```json
{
  "reached": false,
  "arrived_at": {"frame": 4700, "tinframe": 0},
  "halt_reason": "external_event",
  "blocking_marker": {"frame": 4700, "tinframe": 1234, "kind": "tape_control", "reason": "tape play"},
  "state": "detached"
}
```

`halt_reason` is one of `target`, `external_event`, `out_of_range`. The emulator is left paused after a seek; `POST /ttd/resume` resumes it. A target before the earliest position kept (`earliest` in `GET /ttd/status`) fails with `out_of_range`; on the engine the reply also carries `earliest` and a `message` naming it, and the machine has not moved. A target past the history's end fails with `out_of_range` before anything moves (the machine is not paused either): `arrived_at` is the position the machine still stands on, `session_end` and a `message` name where the history ends.

**port-events request:** searches the port journals (every IN and OUT with its time and PC) - no replay, works on a loaded file. Events, arguments and options: [command-interface.md → Port events](./command-interface.md).

Real answers from the recorded fixture `testdata/ttd/port-journals/engine/dizzyx.ttd` (Dizzy X; the full set is its `expected.json`):

```json
{"event": "ay-write", "arg": "7", "limit": 2}
```

```json
{
  "event": "ay-write", "direction": "out", "count": 2, "truncated": true, "scanned": 73,
  "hits": [{"index": 12, "frame": 50, "tinframe": 9202, "port": 48893, "value": 24, "pc": 55406, "ay_register": 7},
           {"index": 42, "frame": 51, "tinframe": 6203, "port": 48893, "value": 24, "pc": 55406, "ay_register": 7}]
}
```

Other options: `newest` (true: the last hits), `to`, `port`, `port_mask`, `value`, `value_mask`, `match` (`any`, `equals`, `any-clear`, `any-set`), `trigger` (`every`, `rising`, `change`), `stream_mask`, `ay_register`, and `file` - a `.ttd` path on the emulator's machine to search instead of the current session, without loading it (400 when it cannot be read or has no journals). Numbers may be JSON numbers or strings (`"0x7FFE"`, `"#7FFE"`, `"$7FFE"`); `from`/`to` are a frame or `"frame:tinframe"`.

**find-last request:**

```json
{
  "addr": "0x5B00",
  "access": "write",
  "value": 7,
  "pc_from": "#8000", "pc_to": "$8FFF",
  "phys_page": 5,
  "before_frame": 4823, "before_tin": 0
}
```

Every write that changed the byte, newest first, without moving the machine:

```json
{ "addr": "0x5B00", "access": "write", "changes_only": true, "all": true, "limit": 500 }
```

| Field | Meaning |
| :--- | :--- |
| `addr` | Single address. Or use `addr_from` / `addr_to` for a range (either end may be omitted: 0 / 0xFFFF). |
| `access` | `write` (default), `read`, `execute`, `io`. An unknown value falls back to `write`. |
| `value` | Exact byte value, 0..255. |
| `pc_from`, `pc_to` | Only accesses made by an instruction whose PC is in this range. |
| `phys_page` | 0..255, or `"rom"` (the bucket all ROM shares; reads and instruction starts). Pins the search to one physical RAM page, so a banked address does not answer with another page's write. |
| `space` | `space` picks the memory: `ram` (default; Z80 addresses), `vram` (the Sprinter's 256 KB video RAM) or `cache` (its 64 KB fast RAM). For `vram` / `cache` the address fields are offsets in that memory (`0x12345`), a single offset or a range inside one 16 KB page, and the answer names the byte by `space` and `offset` (the writes through a graphics window, the accelerator's stores and the reads through a graphics window land there; `phys_page` is `null`). |
| `before_frame`, `before_tin` | Search at or before this point instead of the current position. `before_tin` without `before_frame` is a 400. |
| `before` | The same bound as a machine time (`t` of a hit; `next_before` of a cut list). |
| `from_frame` | Do not look older than the start of this frame. |
| `all` | `true`: every match newest first, up to `limit` (default 100, 1..10000), plus `count`, `truncated` and `next_before`. The machine does not move. |
| `changes_only` | `true` (writes only): skip a write that stored the byte already there. Each hit carries `old_value`: the previous write in the write journal, or the byte at the segment start from its checkpoint, or what the replay read before the store. Nothing extra is recorded. |

At least one of `addr`, `addr_from`, `addr_to`, `pc_from`, `pc_to`, `value` is required (400 otherwise). `addr`, `addr_from`, `addr_to`, `value`, `pc_from` and `pc_to` may be JSON numbers or strings: decimal, `"0x.."`, `"#.."` or `"$.."`; an out-of-range value is a 400.

**Errors specific to TTD** (all bodies are `{"error": ..., "message": ...}` or `{"error": ...}`):

| HTTP | When |
| :--- | :--- |
| 400 | Bad request body or query (missing required field, bad number, bad label, both `count` and `tstates`, empty `pcs`, refused `.ttd` load). |
| 404 | Unknown emulator id, unknown bookmark label, unknown branch, or `.ttd` file not found on load. |
| 409 | Seek/step/find-last/reverse-* while recording (`{"error": "Conflict", "message": ..., "state": "recording"}`); duplicate bookmark label or bookmark outside the timeline. |
| 500 | Emulator context unavailable, or `dump` could not open the output file. |
| 501 | The build has no TTD engine. |
| 503 | The emulator is shutting down. |

Everything else is reported in a 200 body: `reached: false`, `stepped: false`, `resumed: false`, `found: false`, `matched: false`.

### Jobs

The long verbs as jobs (PLAN #122 S2, [jobs.md](./jobs.md); `jobs_api.cpp` over `jobs::Execute`; OpenAPI tag `Jobs`).
`"async": true` in the body (or `?async=true` on a GET verb) of TTD `dump`, `load`, `probe-frames`, `memory-series`,
`find-event`, `replay-check`, `export-clip`, `journal/build`, `branches` (create), `find-last`, `reverse-continue`
and analysis `build`, `trace`, `experiment`, `cover` answers **202** at once; the job holds the answer the call
gives without `async`. `find-last` and `reverse-continue` over a long window (about 1 ms per frame the coverage
index cannot rule out) report `progress` `{done, total, unit: "frames", hits}` and stop on a cancel before the next
frame: the job ends `cancelled`, its `result` holds the hits so far with `cancelled: true`, `covered_from` and
`next_before` (pass it as `before` to go on), the machine where it stood; their bad requests are refused (400)
before a job is made.

```
POST   /api/v1/emulator/{id}/ttd/dump       {"path": "/tmp/a.ttd", "async": true}
       202 {job, state, kind, emulator_id, summary, async: true, status_url, wait_url, text}
POST   /api/v1/emulator/{id}/jobs           {"domain": "ttd" | "analysis", "verb": "dump", <the verb's options>}: 202, the same
GET    /api/v1/jobs[?instance=all|<id>&state=active|finished|all&limit=50]
       {instance, state, count, total, active, jobs: [job], limits {workers, max_queued, keep_finished, keep_ms,
        keep_result_bytes, max_wait_ms}, text}
GET    /api/v1/emulator/{id}/jobs[?state=&limit=]   the instance's
GET    /api/v1/jobs/{job}[?result=false]    {job, kind, emulator_id, summary, state, progress {done, total, unit,
                                             percent}, cancellable, cancel_requested, created_ms, started_ms,
                                             ended_ms, elapsed_ms, queue_position?, status?, error?, result?, text}
GET    /api/v1/jobs/{job}?wait_ms=30000     the long-poll: answered when the job ends or after wait_ms (1..60000,
                                             more: 400), with ended and wait_ms; no server thread waits
DELETE /api/v1/jobs/{job}                   cancel; also POST /api/v1/jobs/{job}/cancel
       {..., cancel: "cancelled" | "requested", text}; 409: it ended, or cannot stop
```

| HTTP | When |
| :--- | :--- |
| 202 | A job was queued (`async=true`, `POST .../jobs`). |
| 400 | Unknown option, `async` on a verb that is not long, `async` and `wait` on a build, `wait_ms` over 60000. |
| 404 | No such job (never was, or forgotten: 64 finished jobs kept, 30 min), no such emulator. |
| 409 | The job ended already or cannot stop (cancel); the queue is full (64). |
| 503 | The emulator is shutting down, the registry stops. |

## WebSocket

Implemented today: `/api/v1/websocket` (debugger events) and `/api/v1/companions/events` (a companion's live view).
Planned: one socket `/api/v1/ws` for every client. It can call every REST route (`call`, the same handler) and pushes
state and events by topic. It adds to REST and replaces nothing; the two older sockets stay as adapters. See
[websocket-interface.md](./websocket-interface.md) and the
[automation planes guidelines](../../../guidelines/automation-planes-guidelines.md).

## HTTP Headers & CORS

### CORS Configuration
```
Access-Control-Allow-Origin: *
Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS
Access-Control-Allow-Headers: Content-Type, Authorization
Access-Control-Max-Age: 86400
```

**Note**: Wildcard origin (`*`) for development. Restrict in production:
```
Access-Control-Allow-Origin: https://yourdomain.com
```

### Content Negotiation
```
Accept: application/json
Content-Type: application/json
```

### Authentication (Future)
```
Authorization: Bearer <token>
X-API-Key: <api-key>
```

## Error Handling

### HTTP Status Codes

| Code | Meaning | Example |
| :--- | :--- | :--- |
| 200 | OK | Successful GET request |
| 201 | Created | Emulator created |
| 204 | No Content | Successful DELETE |
| 400 | Bad Request | Invalid JSON or parameters |
| 404 | Not Found | Emulator ID doesn't exist |
| 409 | Conflict | Emulator already exists |
| 500 | Internal Server Error | Emulator crash or bug |
| 503 | Service Unavailable | Server overloaded |

### Error Response Format
```json
{
  "status": "error",
  "error": {
    "code": "EMULATOR_NOT_FOUND",
    "message": "Emulator with ID '12345' does not exist",
    "details": {
      "requested_id": "12345",
      "available_ids": ["550e8400-..."]
    }
  }
}
```

### Common Error Codes
- `EMULATOR_NOT_FOUND` - Invalid emulator ID
- `INVALID_STATE` - Operation not valid in current state
- `INVALID_PARAMETER` - Bad request parameter
- `INTERNAL_ERROR` - Server-side error

## Client Examples

### JavaScript (Fetch API)
```javascript
// List emulators
const response = await fetch('http://localhost:8090/api/v1/emulators');
const data = await response.json();
console.log(data.emulators);

// Pause emulator
await fetch('http://localhost:8090/api/v1/emulators/550e8400-.../pause', {
  method: 'POST',
  headers: { 'Content-Type': 'application/json' },
  body: '{}'
});

// Get registers
const regs = await fetch('http://localhost:8090/api/v1/emulators/550e8400-.../registers');
console.log(await regs.json());
```

### Python (requests library)
```python
import requests

base_url = 'http://localhost:8090/api/v1'

# List emulators
r = requests.get(f'{base_url}/emulators')
emulators = r.json()['emulators']

# Pause emulator
emu_id = emulators[0]['id']
requests.post(f'{base_url}/emulators/{emu_id}/pause')

# Get status
status = requests.get(f'{base_url}/emulators/{emu_id}').json()
print(f"State: {status['state']}")
```

### cURL
```bash
# List emulators
curl http://localhost:8090/api/v1/emulators

# Pause emulator
curl -X POST http://localhost:8090/api/v1/emulators/550e8400-.../pause

# Create emulator
curl -X POST http://localhost:8090/api/v1/emulators \
  -H "Content-Type: application/json" \
  -d '{"symbolic_id":"test","config":{"model":"spectrum128"}}'
```

## Rate Limiting (Future)

```
X-RateLimit-Limit: 100
X-RateLimit-Remaining: 99
X-RateLimit-Reset: 1609459200
```

**Default Limits**:
- 100 requests per minute per IP
- 1000 requests per hour per API key

## Performance Characteristics

- **Latency**: ~5-20ms per request (local)
- **Throughput**: ~1000-5000 requests/second (depends on endpoint)
- **Concurrent Connections**: ~10,000 (Drogon limit)
- **Memory**: ~1-2MB per connection

## Implementation Details

### Framework: Drogon
- High-performance C++ HTTP framework
- Asynchronous I/O (epoll/kqueue)
- Built-in JSON support
- WebSocket support
- Middleware pipeline

### Source Files
- `core/automation/webapi/src/automation-webapi.cpp` - Server initialization
- `core/automation/webapi/src/emulator_api.cpp` - Emulator endpoints
- `core/automation/webapi/src/emulator_websocket.cpp` - WebSocket handler

### Configuration
```json
{
  "listeners": [
    {
      "address": "0.0.0.0",
      "port": 8080,
      "https": false
    }
  ],
  "threads": 4,
  "enable_compression": true,
  "max_connections": 10000
}
```

## Security Considerations

### Current Limitations
- No authentication
- No HTTPS (plain HTTP only)
- No rate limiting
- CORS allows all origins

### Production Recommendations
1. **Enable HTTPS**: Use TLS certificates
2. **Add Authentication**: JWT tokens or API keys
3. **Restrict CORS**: Whitelist specific origins
4. **Rate Limiting**: Prevent abuse
5. **Input Validation**: Sanitize all inputs
6. **Firewall**: Restrict access by IP

### HTTPS Setup (Future)
```json
{
  "listeners": [
    {
      "address": "0.0.0.0",
      "port": 8443,
      "https": true,
      "cert": "/path/to/cert.pem",
      "key": "/path/to/key.pem"
    }
  ]
}
```

## Troubleshooting

### Server won't start
- Check port not in use: `netstat -an | grep 8080`
- Verify configuration file syntax
- Check logs for error messages

### 404 Not Found
- Verify endpoint URL (case-sensitive)
- Check API version in path (`/api/v1/...`)
- Ensure emulator ID is correct

### CORS errors in browser
- Check CORS headers in response
- Verify origin is allowed
- Use browser DevTools Network tab

### Slow responses
- Check emulator is not hung
- Monitor server CPU/memory
- Consider caching for frequently accessed data

## See Also

### Interface Documentation
- **[Command Interface Overview](./command-interface.md)** - Core command reference and architecture
- **[CLI Interface](./cli-interface.md)** - TCP-based text protocol for interactive debugging
- **[Python Bindings](./python-interface.md)** - Direct C++ bindings for automation and AI/ML
- **[Lua Bindings](./lua-interface.md)** - Lightweight scripting and embedded logic

### Advanced Interfaces (Future)
- **[GDB Protocol](./gdb-protocol.md)** - Professional debugging with standard GDB/LLDB clients
- **[Universal Debug Bridge](./udb-protocol.md)** - High-performance analysis and profiling

### Navigation
- **[Interface Documentation Index](./README.md)** - Overview of all control interfaces

### External Resources
- **[Drogon Framework Documentation](https://drogon.org/)** - HTTP framework used for WebAPI implementation
