# Emulator Control Interface (ECI)

## Overview

The Emulator Control Interface (ECI) provides a unified high-level abstraction for interacting with the emulator core. It is designed to be interface-agnostic, supporting multiple transport layers including:

- **CLI** (TCP-based Command Line Interface)
- **WebAPI** (HTTP/REST endpoints)
- **WebSocket** (`/api/v1/ws`: every REST route as a `call`, plus pushed topics; adds to REST, replaces nothing)
- **MCP** (smart tools for agents)
- **Scripting** (Lua, Python bindings)
- **Debugger Protocols** (Future: GDB Remote Serial Protocol, ADB-style universal debugging)

The programs' windows and views (the debugger's panes, the video wall) are not driven here: they have the separate
[GUI control plane](../gui-control/README.md), which the core does not depend on.

Each interface layer translates its protocol-specific requests into standardized internal commands that operate on the emulator core.

> **Rule.** A verb added here is added to **every** plane in the same change, and documented down the chain: this
> document → the module's document → each plane's document. See
> [automation planes guidelines](../../../guidelines/automation-planes-guidelines.md).

### Design Philosophy

The ECI architecture is built on these key principles:

1. **Protocol Agnostic**: High-level commands are independent of transport protocol
2. **Session Management**: Each client maintains its own session context and selected emulator instance
3. **Multi-Instance Support**: Commands can target different emulator instances running simultaneously
4. **Extensibility**: New interfaces can be added without modifying core command logic
5. **Consistency**: Same command semantics across all interfaces (CLI, WebAPI, Python, Lua)

### Command Interfaces

The command interfaces are responsible for handling the specific protocol (e.g., TCP socket, HTTP request). Each interface provides access to the same underlying emulator control functionality but optimized for different use cases.

| Interface | Purpose | Protocol | Implementation Status | Characteristics |
| :--- | :--- | :--- | :--- | :--- |
| **CLI** | Human interaction & Simple Automation | TCP Socket (Text-based) | ✅ Implemented | Stateful connection. Interactive (REPL-like) or scripted via netcat/telnet. Human-readable text protocol. Session maintains selected emulator context. Default port: TBD |
| **WebAPI** | UI Frontends & Remote Management | HTTP/1.1 REST (JSON) | ✅ Partially Implemented | Stateless request/response. Standard web compatibility. CORS-enabled. Ideal for web dashboards, SPAs, and microservice integration. Uses Drogon framework. |
| **WebSocket** | Push & low-latency calls | WebSocket `/api/v1/ws` (JSON) | 🔧 In Progress (calls, topics `run.state`, `ttd.position`, `surfaces.context`, `instances`, `debug.*` and `surface` implemented, backpressure too) | One socket, one auth. Every REST route callable (`call`, same handler, same gates), state and events pushed by topic, no polling; a slow consumer gets the latest values, then `slow_consumer`. Async I/O on the WebAPI's event loops. Older sockets `/api/v1/websocket`, `/api/v1/companions/events` keep serving. |
| **Python** | Deep Integration & AI/ML | Direct C++ Bindings (pybind11) | ✅ Implemented | In-process execution. Zero-copy data access. Full Python ecosystem available. Ideal for ML/AI agents, data analysis, test automation, and complex scripting. Embedded interpreter or module import. |
| **Lua** | Embedded Logic & Macros | Direct C++ Bindings (sol2) | ✅ Implemented | In-process execution. Minimal overhead. Sandboxed execution. Best for game scripts, hotkey macros, event handlers, and rapid prototyping. |
| **GDB Protocol** | Source-level Debugging | GDB Remote Serial Protocol (Binary) | 🔮 Planned | Standard GDB/MI protocol. Attach with GDB, LLDB, or IDE debuggers (VS Code, CLion). Full breakpoint/watchpoint support. Z80 register mapping. |
| **Universal Debug Bridge** | Advanced Debugging & Analysis | ADB-inspired protocol (Binary) | 🔮 Planned | Extended debugging capabilities beyond GDB. Memory streaming, performance profiling, real-time tracing. Ideal for deep system analysis and reverse engineering. |

**Legend**: ✅ Implemented | 🔧 In Progress | 🔮 Planned

**Documentation References**:
- CLI Interface: See [cli-interface.md](./cli-interface.md)
- WebAPI Interface: See [webapi-interface.md](./webapi-interface.md)
- WebSocket Interface: See [websocket-interface.md](./websocket-interface.md)
- Python Bindings: See [python-interface.md](./python-interface.md)
- Lua Bindings: See [lua-interface.md](./lua-interface.md)
- GDB Protocol: See [gdb-protocol.md](./gdb-protocol.md)
- Universal Debug Bridge: See [udb-protocol.md](./udb-protocol.md)


## Architecture

The control architecture follows a layered Command Dispatcher pattern with clear separation of concerns:

```
┌─────────────────────────────────────────────────────────────┐
│                    Client Applications                      │
│  (CLI Client, Web Browser, Python Script, Lua Script, IDE)  │
└─────────┬───────────────────┬───────────────────┬───────────┘
          │                   │                   │
          ▼                   ▼                   ▼
┌──────────────────┐  ┌──────────────┐  ┌─────────────────────┐
│  Transport Layer │  │  Transport   │  │   Transport Layer   │
│   (TCP Socket)   │  │  (HTTP/REST) │  │  (Direct Bindings)  │
│                  │  │              │  │                     │
│  AutomationCLI   │  │AutomationWeb │  │ Automation Python/  │
│                  │  │     API      │  │       Lua           │
└────────┬─────────┘  └──────┬───────┘  └──────────┬──────────┘
         │                   │                     │
         └───────────────────┴─────────────────────┘
                             │
                             ▼
                 ┌────────────────────────┐
                 │   Session Context      │
                 │   (ClientSession)      │
                 │                        │
                 │ • Selected Emulator ID │
                 │ • Client Socket/Handle │
                 │ • Session State        │
                 └───────────┬────────────┘
                             │
                             ▼
                 ┌────────────────────────┐
                 │   Command Processor    │
                 │   (CLIProcessor)       │
                 │                        │
                 │ • Command Parsing      │
                 │ • Argument Validation  │
                 │ • Handler Dispatch     │
                 │ • Error Handling       │
                 └───────────┬────────────┘
                             │
                             ▼
            ┌─────────────────────────────────┐
            │      Emulator Manager           │
            │                                 │
            │  • Multi-instance management    │
            │  • Instance lifecycle           │
            │  • ID resolution                │
            └────────────────┬────────────────┘
                             │
                             ▼
            ┌─────────────────────────────────┐
            │       Emulator Instance         │
            │                                 │
            │  • Z80 CPU Core                 │
            │  • Memory Manager               │
            │  • Debug Manager                │
            │  • Breakpoint Manager           │
            │  • I/O Subsystems               │
            │  • Feature Manager              │
            └─────────────────────────────────┘
```

### Layer Responsibilities

#### 1. Transport Layer
- **Purpose**: Protocol-specific communication handling
- **Responsibilities**:
  - Accept client connections (CLI: TCP sockets, WebAPI: HTTP requests)
  - Manage connection lifecycle
  - Serialize/deserialize protocol messages
  - Handle network errors and timeouts
- **Implementation**:
  - `AutomationCLI`: TCP server on configurable port
  - `AutomationWebAPI`: Drogon-based HTTP/REST server
  - `AutomationPython`: pybind11 embedded interpreter
  - `AutomationLua`: sol2 embedded interpreter

#### 2. Session Context
- **Purpose**: Maintain per-client state across commands
- **Responsibilities**:
  - Track selected emulator instance for subsequent commands
  - Store client-specific settings
  - Provide response routing back to client
- **Key Data**:
  - `_clientSocket`: Network handle for response delivery
- **Note**: WebAPI is stateless; emulator ID must be in each request path

#### 2.5 Global Selection State ⭐

**Critical Design Change (2026-01-09)**: Selection state is **globally shared** across all interfaces (CLI, WebAPI, UI), not per-session.

**Architecture**:
- **Single Source of Truth**: `EmulatorManager` maintains the globally selected emulator ID
- **Automatic Notification**: Selection changes trigger `NC_EMULATOR_SELECTION_CHANGED` notifications
- **Synchronized Binding**: All components (CLI display, UI screen/audio/keyboard) bind to the same emulator

**Implementation**:
```cpp
class EmulatorManager {
    std::string _selectedEmulatorId;  // Global selection state
    std::mutex _selectionMutex;       // Thread-safe access
    
    std::string GetSelectedEmulatorId();        // CLI, UI, WebAPI use this
    bool SetSelectedEmulatorId(const std::string& id);  // Updates + notifies
};
```

**Selection Update Rules**:
1. **Manual Selection**: `select <id>` command updates global state
2. **Auto-Selection**: Starting the first/only running emulator auto-selects it
3. **Removal**: Removing the selected emulator clears selection
4. **Notification**: All selection changes send `NC_EMULATOR_SELECTION_CHANGED`

**UI Binding**:
- `MainWindow` subscribes to `NC_EMULATOR_SELECTION_CHANGED`
- On notification, atomically rebinds all components to the same emulator:
  - Screen (framebuffer)
  - Audio (callback)
  - Keyboard (UUID tagging)
  - Menus (state)
- Thread-safe: UI updates marshaled to Qt main thread via `QMetaObject::invokeMethod`

**Example Flow**:
```
1. WebAPI: POST /emulator/start → creates instance #2, starts it
2. EmulatorManager: Detects #2 is only running emulator
3. EmulatorManager::StartEmulatorAsync → SetSelectedEmulatorId("#2")
4. SetSelectedEmulatorId → sends NC_EMULATOR_SELECTION_CHANGED(prev="", new="#2")
5. MainWindow receives notification on MessageCenter thread
6. MainWindow marshals to Qt main thread, atomically binds screen/audio/keyboard to #2
7. CLI: list → shows #2 with "*" marker (reads from EmulatorManager::GetSelectedEmulatorId())
8. Result: CLI, UI, and WebAPI all see #2 as selected
```

**Benefits**:
- ✅ Consistent selection across all interfaces
- ✅ UI always binds to the correct running emulator
- ✅ Keyboard events route to the same emulator shown on screen
- ✅ Thread-safe with proper mutex protection

**Migration Note**: Previously, `ClientSession` maintained per-session selection. This caused inconsistencies when WebAPI created emulators vs. CLI commands. Now all interfaces share the same global selection state.

#### 3. Command Processor
- **Purpose**: Parse and route commands to appropriate handlers
- **Responsibilities**:
  - Parse command strings into command + arguments
  - Handle quoted arguments and escape sequences
  - Validate argument count and types
  - Map command names (including aliases) to handler functions
  - Format and return responses
  - Handle exceptions and error conditions
- **Implementation**: `CLIProcessor` class with command handler map
- **Command Format**: `<command> [arg1] [arg2] ... [argN]`

#### 4. Emulator Manager
- **Purpose**: Manage multiple concurrent emulator instances
- **Responsibilities**:
  - Create and destroy emulator instances
  - Assign unique IDs (UUID + optional symbolic ID)
  - Resolve emulator references by ID
  - Track instance lifecycle and activity
- **Multi-Instance Support**: Allows multiple ZX Spectrum instances with independent state

#### 5. Emulator Core
- **Purpose**: Execute actual emulation and debugging operations
- **Subsystems**:
  - **CPU Core** (`Z80`): Instruction execution, stepping, register access
  - **Memory Manager** (`Memory`): RAM/ROM banking, memory read/write
  - **Debug Manager** (`DebugManager`): High-level debugging coordination
  - **Breakpoint Manager** (`BreakpointManager`): Execution/memory/port breakpoints
  - **I/O Subsystems**: Tape, disk (FDD/HDD), keyboard, sound
  - **Feature Manager** (`FeatureManager`): Runtime feature toggles (layers, audio, etc.)

### Command Flow Example

```
1. User → CLI Client: "bp 0x8000"
2. CLI Client → TCP Socket → AutomationCLI
3. AutomationCLI → CLIProcessor.ProcessCommand(session, "bp 0x8000")
4. CLIProcessor:
   a. Parse: command="bp", args=["0x8000"]
   b. Lookup handler: _commandHandlers["bp"] → HandleBreakpoint
   c. Get selected emulator from session
   d. Validate address argument
5. HandleBreakpoint → Emulator.GetDebugManager()
6. DebugManager → BreakpointManager.AddExecutionBreakpoint(0x8000)
7. Response ← "Breakpoint set at 0x8000"
8. AutomationCLI → Send response to client socket
9. CLI Client displays: "Breakpoint set at 0x8000"
```

### Answer budgets (`max_chars`)

An agent pays for every character it reads, so the remote planes fit an answer on request
([design](../../../inprogress/2026-11-04-answer-budgets/README.md)):

| Plane | How | What it fits |
|:--|:--|:--|
| MCP | `max_chars` on every tool (500 .. 10,000,000) | `content[]` as a whole: text (first lines, an omission line, up to three last lines) and the `json` echo (`truncated` note); `structuredContent` on its own |
| REST | `?max_chars=N` on every route | a JSON reply (`truncated` note, `X-Unreal-Truncated`) or a `text/plain` one; binary untouched |
| WebSocket | `?max_chars=N` in a `call`'s path | the result's `body`, as REST |
| CLI, Lua, Python | none | they run in the process and hand full values to a script; a character budget means nothing there |

A bad value is refused before the command runs (MCP tool error, HTTP 400 `bad_max_chars`).

### Error Handling Strategy

- **Invalid Command**: Unknown command returns help message suggestion
- **Missing Emulator**: Commands requiring emulator context return error if none selected
- **Invalid Arguments**: Argument parsing errors return usage information
- **Emulator Errors**: Core exceptions are caught and returned as error messages
- **Connection Errors**: Transport layer handles disconnections gracefully

## Implemented Commands

The following commands are currently implemented and available in the core automation modules. Command availability may vary slightly between interfaces (CLI, WebAPI, Python, Lua) - see interface-specific documentation for details.

### 1. Session & Lifecycle Management

Commands to manage the connection and emulator instances. These commands are essential for establishing context before issuing emulator-specific commands.

| Command | Aliases | Arguments | Description |
| :--- | :--- | :--- | :--- |
| `help` | `?` | `[command]` | Display available commands and their usage. If `command` is specified, show detailed help for that command. |
| `start` | | `[model]` | Create and start a new emulator instance. Optional `model` parameter specifies model (default: 48K). Returns the new instance ID. Triggers `NC_EMULATOR_INSTANCE_CREATED` notification. | 🔮 Planned |
| `start <model>` | | `<model-name> [--ram-power-on random\|zero]` | Start a new emulator instance with specific Spectrum model short name (`--ram-power-on`: as for `create`) (e.g. `48K`, `128k`, `PLUS3`, `PENTAGON`, `SCORPION`, `PROFI`; see `models`). **Strict**: a model this build cannot create fails with a reason — there is no silent fallback to a default machine. | 🔮 Planned |
| `start <config-file>` | | `<config-path>` | Start a new emulator instance using configuration from file. Returns the new instance ID. | 🔮 Planned |
| `create [model]` | | `[model-name] [--ram-power-on random\|zero]` | Create a new emulator instance without starting it. `--ram-power-on zero` creates it with every RAM page reading 0 (reproducible runs); `random` fills the screen pages with noise like real DRAM; omitted = `[MISC] RAMPowerOn` of the model's `unreal.ini`. The output reports the mode as `Power-on RAM:`. If `model` is specified, creates an emulator of that model type (short name as in `models`). If no model is specified, creates a default 48K emulator. **Strict**: an unknown or non-creatable model fails with a reason (no fallback). The success output echoes the RESOLVED model and RAM, not the requested string. Instance remains in initialized state until explicitly started with `resume`. Returns the UUID of the created instance. Automatically selects if first instance. Triggers `NC_EMULATOR_INSTANCE_CREATED` notification. |
| `preset <model>` | | `<model-name> [ram=zero\|random] [card=<slot>=<card>]... [feature=<name>=on\|off]... [muted=on\|off] [paused=on\|off] [fast_tape=on\|off] [take_control=on\|off] [select=on\|off] [replace=on\|off]` | A preset machine in one call ([Preset machine](#preset-machine)): created with its cards, the features set, the master muted, started and paused at power-on, run control taken; the answer lists the effective settings. A refusal names the valid values and leaves no instance behind. WebAPI `POST /api/v1/emulator/preset`, MCP `emulator_manage` `preset`, Lua `machine_preset{}`, Python `machine_preset()`. | ✅ Implemented |
| `model <name>` | | `<model-name> [--ram <kb>] [--stranded save\|discard\|keep] [--ram-power-on random\|zero]` | Switch the selected emulator to another model (a new instance, new id; the machine state is lost). The new machine keeps the current machine's power-on RAM mode unless `--ram-power-on` names one. Disks, tapes and cards go into the slot with the same id on the new machine, unsaved writes included; media with unsaved writes the new model has no slot for need `--stranded` ([media.md → Model switch](../../../features/media.md#model-switch)). Same as `POST /api/v1/emulator/{id}/model`. |
| `machines` | | `[all]` | The machines grouped family -> machine -> RAM size (`MachineCatalog`, design `docs/inprogress/2026-11-16-machine-families/design.md`): the creatable ones, `all` for every one. The same tree as WebAPI `GET /api/v1/emulator/machines`, MCP `emulator_manage` `list_machines`, Python and Lua `machines()`; the Qt Machine menu and the handheld Model picker are built from it. |
| `models` | | | List all known machine models with full names and a `(not creatable on this build)` marker for machines whose port decoder or config folder is missing in this build. The WebAPI equivalent (`GET /api/v1/emulator/models`, `creatable` flags) is the runtime-authoritative source. |
| `stop [id]` | | `[emulator-id|index|all]` | Stop and destroy emulator instance(s). If only one emulator is running, can be called without parameters. Can specify UUID, index from `list` command (1-based), or `all` to stop all instances. Triggers `NC_EMULATOR_INSTANCE_DESTROYED` and `NC_EMULATOR_STATE_CHANGE` notifications. | 🔮 Planned |
| `stop all` | | | Stop and destroy all emulator instances. | 🔮 Planned |
| `status` | | | Show the runtime status (Running/Paused/Stopped/Debug) of all emulator instances, including ID, symbolic name, uptime, and current state. |
| `list` | | | List all managed emulator instances with their UUIDs, status (Running/Paused/Stopped), and debug state. Stopped instances are removed from this list. |
| `select <id>` | | `<emulator-id>` | Select the active emulator instance for subsequent commands. The `<id>` can be either the UUID or symbolic ID. All following commands (reset, pause, registers, etc.) will operate on this selected instance. |
| `open <file>` | | `<file-path>` | Open and load a file into the selected emulator. Supports multiple formats: tape images (.tap, .tzx), snapshots (.z80, .sna, .szx), RZX input recordings (.rzx: played on this machine, see §12), disk images (every floppy format: .trd, .scl, .fdi, .udi, .dsk, .td0, .mgt, .img, .mb2, .d80, .pro, ...; see `docs/file-formats/disk-images/README.md`). File type is auto-detected by extension. |
| `exit` | `quit` | | Terminate the control session. For CLI, closes the TCP connection. Does not stop the emulator instances themselves. |
| `dummy` | | | No-operation command used for connection initialization and testing. Returns a simple acknowledgment. Useful for verifying the connection is alive. |

**Implementation Details**:

**`start` Commands**:
- Creates a new emulator instance via `EmulatorManager::CreateEmulator()`
- Assigns unique UUID and optional symbolic name
- Initializes with specified configuration or defaults
- Automatically starts the emulator in paused state
- Returns instance ID for immediate use
- Triggers `NC_EMULATOR_INSTANCE_CREATED` Message Center notification

**`stop <id>`**:
- Locates emulator instance by ID (UUID or symbolic name)
- Calls `EmulatorManager::StopEmulator()` then `EmulatorManager::RemoveEmulator()`
- Cleans up all resources (memory, threads, peripherals)
- If stopping the currently selected instance, selection becomes invalid
- Triggers `NC_EMULATOR_INSTANCE_DESTROYED` Message Center notification

**`stop all`**:
- Iterates through all emulator instances
- Stops each instance individually
- Triggers individual `NC_EMULATOR_INSTANCE_DESTROYED` notifications
- Useful for cleanup before application exit

**Message Center Integration**:
- All instance lifecycle changes trigger notifications:
  - `NC_EMULATOR_INSTANCE_CREATED`: New instance created and started (payload: instance ID)
  - `NC_EMULATOR_INSTANCE_DESTROYED`: Instance destroyed (payload: instance ID)
  - `NC_EMULATOR_STATE_CHANGE`: Instance state changes (payload: instance ID, new state)
- GUI components, automation scripts, and other interfaces receive notifications
- Enables reactive UI updates and automated workflows
- WebAPI clients can subscribe to notifications via WebSocket for real-time updates

**Configuration Options**:
- **Default**: Standard 48K Spectrum with BASIC ROM
- **Model-based**: `start 128k`, `start pentagon`, `start +3`
- **Config file**: `start /path/to/config.json` (JSON configuration)
- **Inline config**: Future support for `--option=value` parameters

#### Preset machine

One verb makes the machine a reverse-engineering or verification run starts from and answers when it is ready. One
implementation for every plane: `MachinePreset::Execute` ([machinepreset.h](../../../../core/src/emulator/preset/machinepreset.h));
the planes pass their arguments through and show the answer.

| Argument | Default | Meaning |
|----------|---------|---------|
| `model` | required | The model's short name, as for `create` (a machine variant too). A ZX-Poly configuration is refused: a preset machine is one instance. |
| `ram` | `zero` | `zero`: every RAM page reads 0 (a reproducible run); `random`: noise in the screen pages. Alias `ram_power_on`. |
| `cards` | none | Cards to fit: `"<slot>=<card>"` strings (`"edge.1=kempston"`; slot `auto`: the planner's choice) or `{slot, card, options, adapter, replace}`. Planned as a slot plug is (`SlotManager::PlanChanges`) against the model's own slot set; the machine is created with the planned set, so there is no restart and nothing to poll. `replace` allows the removals the plan lists. |
| `features` | none | `{name: bool}` by feature id or alias (`{"kempstonmouse": false}`), applied through `FeatureManager`. |
| `muted` | `true` | The mixer's master is muted. |
| `paused` | `true` | The machine is started and left paused at power-on, before its first instruction (frame 0, t 3: the reset's three T-states); `false`: running. |
| `fast_tape` | `false` | The tape accelerators: `false` switches the features `fasttape` (the ROM LD-BYTES trap) and `turbotape` (turbo while the tape plays) off, so a tape loads in real machine time; `true` switches both on (the product default). A name in `features` wins. `fastdisk` is not touched. |
| `take_control` | `true` | The caller holds the new machine's run control: the plane's own session (WebAPI: `control.session`, sent as `X-Unreal-Session`; MCP: the agent's session, as after `control_execution take_control`; CLI: the connection's, as `session take`; Lua / Python: the script's, as `take_control()`). |
| `replace` | `false` | `false`: the machine is created next to the existing ones, as `create` does. `true`: every other instance is destroyed once the new one is built; refused while another client's explicit session holds one of them. |
| `select` | `false` | `false`: the selection is left alone; several machines run side by side and which one is active is the caller's choice. `true`: the new machine becomes the selected one (the one a GUI shows, the default of calls with no target). |
| `client`, `lease_seconds` | plane's, 60 | The session's name and idle lease (WebAPI / MCP), as for a take of control. |

Order: everything that needs no machine is checked first (argument names and types, `ram`, feature names, card ids
and options, the model's name): a refusal (400) names the valid values and nothing is created. The slot plan needs
the model's configuration, so it is made while the machine is created; a refused plan (409, with the plan and the
machine's buses), a feature that cannot be switched or a session that cannot be taken removes the never-started
machine. No refusal leaves an instance behind or touches an existing one. The new machine becomes the selected one only with `select`.

The answer (fields, and `text` for a reader): `id`, `model`, `ram_kb`, `ram`, `cards` (every card in its slot:
`slot`, `card`, `options`, `asked`), `features` (`asked`: the ones named, as they are now; `not_default`: every
feature that differs from its default on this machine), `muted`, `paused`, `fast_tape`, `control` (`held`,
`session`, `surface`, `client`, `lease_seconds`), `position` (`frame`, `t`, `pc`; a paused machine only), `replaced` (the ids destroyed), `selected`,
`instances`. All read back from the machine.

```text
Preset machine 6f2c... ready: 48K (48 KB), RAM zero, paused at frame 0 t 3.
Cards: edge.1 = kempston.
Features not at their default: fasttape off, kempstonmouse off (asked), turbotape off.
Sound: master muted. Fast tape: off (fasttape and turbotape off: a tape loads in real machine time).
Run control: held by you (mcp, session 0d3e...).
```

| Plane | Form |
|-------|------|
| CLI | `preset 48K card=edge.1=kempston feature=kempstonmouse=off` (`name=value` words; `card=` and `feature=` repeat) |
| WebAPI / WebSocket call | `POST /api/v1/emulator/preset {"model": "48K", "cards": ["edge.1=kempston"], "features": {"kempstonmouse": false}}` -> 201 |
| MCP | `emulator_manage {action: "preset", model: "48K", cards: ["edge.1=kempston"], features: {kempstonmouse: false}}` |
| Lua | `machine_preset{model = "48K", cards = {"edge.1=kempston"}, features = {kempstonmouse = false}}` -> table, or `nil, reason` |
| Python | `machine_preset("48K", cards=["edge.1=kempston"], features={"kempstonmouse": False})` -> dict; `ValueError` / `RuntimeError` |

**Machine Identity and Model Creatability** (P0 fixes from `docs/inprogress/2026-09-14-automation-triage-gaps/`):
- **Parity rule — one source, equal consumers**: machine identity is computed in exactly one place (`EmulatorManager::GetMachineIdentity` in core). WebAPI and CLI serialize that struct directly; MCP forwards the WebAPI payloads verbatim. WebAPI and MCP are equally important automation surfaces — they must always report the same information, and a field added for one is a field added for all.
- **Every lifecycle response carries machine identity**: `model` (short name), `model_full_name`, `ram_kb`, `video_mode` (null until the screen subsystem exists; e.g. `ATM16`/`Profi 512x240` on builds with extended video support), `speed_multiplier` (guest Z80 clock over 3.5 MHz, machine turbo: 4 on TS-Conf at 14 MHz; not the emulation speed, which is the `speed` setting) and `config_folder`. Applies to CLI create/start output, WebAPI `GET /emulator`, `GET /emulator/{id}`, create/switch responses, and the MCP `machine` aspect.
- **Strict model semantics**: requesting a model the build cannot instantiate (missing port decoder or config folder — e.g. ATM/ZX-Evo/TS-Conf machines on `master`) fails with the reason (unknown model / RAM size not supported / not supported by this build / init failed). No interface silently falls back to a default 48K machine anymore.
- **WebAPI error shape** (HTTP 400): `{ "error": "Bad Request", "message": "<reason>", "requested_model": "<X>", "available_models_endpoint": "/api/v1/emulator/models" }`.
- **Model switch validates first**: `POST /emulator/{id}/model` validates the request BEFORE stopping/removing the current instance — a failed switch leaves the caller's machine untouched (previously it was destroyed first).
- **Build fingerprint**: `GET /api/v1/emulator/status` reports a `server` block (`version`, `git_branch`, `git_commit`, `build_type`, captured at CMake configure time) plus `models_creatable` (short names a create can succeed with). CLI `status` shows the same build info line; MCP `emulator_manage` action `server` returns the same payload.
- **Authoritative model list**: `GET /api/v1/emulator/models` (`creatable` flags per entry); CLI `models` mirrors it with markers; MCP `list_models` forwards the same payload. Docs can go stale — the endpoints cannot.

**Multi-Instance Scenarios**:
- **Testing**: Run multiple instances with different ROMs for compatibility testing
- **Comparison**: Compare behavior between different Spectrum models
- **Debugging**: Debug interaction between programs (e.g., loader + main program)
- **Automation**: Parallel processing of multiple tasks

**Example Usage**:
```bash
# Start default 48K instance
> start
Started emulator instance: emu-12345678-abcd-1234-5678-123456789abc

# Start specific model
> start pentagon
Started emulator instance: emu-pentagon-87654321-dcba-4321-8765-987654321fed
Model: Pentagon (128KB)

# Strict failure: model not creatable on this build
> start atm710
Error: Failed to create emulator with model 'atm710'
Reason: model 'ATM710' is not supported by this build (PortDecoder::GetPortDecoderForModel - unknown model 6)
Available models: PENTAGON, 48K, ...

# List all instances
> list
Emulators (2):
  [1] emu-12345678  48K       Paused
  [2] emu-pentagon  Pentagon  Paused

# Select and work with specific instance
> select emu-pentagon-87654321-dcba-4321-8765-987654321fed
Selected emulator: emu-pentagon-87654321-dcba-4321-8765-987654321fed

# Stop specific instance
> stop emu-12345678-abcd-1234-5678-123456789abc
Stopped emulator instance: emu-12345678-abcd-1234-5678-123456789abc

# Stop all instances
> stop all
Stopped 1 emulator instance(s)
```

**Notes**:
- Most commands require an emulator to be selected first via `select <id>`
- CLI sessions auto-select the most recently created emulator if only one exists
- WebAPI requests must include the emulator ID in the URL path (stateless design)
- Instance management operations are thread-safe and can be performed while other instances are running

### 2. Execution Control

Commands to control the CPU execution flow for the selected emulator instance. These commands are fundamental for debugging and precise control over emulation.

| Command | Aliases | Arguments | Description |
| :--- | :--- | :--- | :--- |
| `pause [id]` | | `[emulator-id\|index]` | Immediately pause emulation execution. The CPU stops at the next instruction boundary. Current register state and memory are preserved. Returns confirmation when paused. Useful before inspecting state or setting breakpoints. If no ID specified, auto-selects when exactly one emulator exists. |
| `resume [id]` | | `[emulator-id\|index]` | Resume emulation execution from the paused state. The CPU continues from the current PC register value. If not paused, returns an error. If no ID specified, auto-selects when exactly one emulator exists. |
| `reset [hard] [id]` | | `[hard\|soft] [emulator-id\|index]` | Reset the emulator. **Soft** (default): the physical reset button - CPU registers to their reset state (PC=0x0000), peripherals reinitialised, ROM reloaded; RAM contents may be preserved depending on configuration (the ZX Next restarts NextZXOS at once). **Hard** (`reset hard`, also `--hard`): a power cycle - the soft reset plus the board's power-on state (`PortDecoder::PowerCycle()`; the ZX Next runs its boot ROM, the logo and the firmware again; held host keys are released). If no ID specified, auto-selects when exactly one emulator exists. Planes: CLI `reset [hard]`, Python `emu.reset(hard=False)`, Lua `emu:reset()` / `emu:reset{hard = true}`, MCP `emulator_manage` `{action: reset, hard}`, REST `POST /api/v1/emulator/{id}/reset` `{"hard": true}` (or `?hard=true`), WebSocket `call` of the same route; the answer says `soft` / `hard`; Qt Run > Reset / Hard Reset (Power Cycle). |
| `ops [n\|all]`, `ops since <seq> [n\|all]` | | `[count]` | The operation log of the selected emulator: reset, disk autostart, snapshot load, media insert / eject / discard, blank disk - the newest 20 by default; refusals are logged too. See **Operation log** below. |
| `step` | `stepin` | | Execute exactly one CPU instruction and return. The emulator pauses automatically after execution. Returns the new PC value and disassembled instruction that was executed. Used for line-by-line debugging. |
| `steps <N>` | | `<count>` | Execute exactly `<N>` CPU instructions, then pause. Equivalent to calling `step` N times but more efficient. Returns execution summary including final PC. Useful for stepping through loops. |
| `stepover` | | | Execute one instruction, treating subroutine calls (`CALL`, `RST`) as atomic operations. If the instruction is a call, execution continues until the corresponding `RET`, then pauses. If not a call instruction, behaves like `step`. Essential for stepping over function calls without diving into them. |
| `stepout` | | | Execute until the current subroutine returns to its caller. Breakpoints are skipped for the walk (same no-trap rule as step over) and frames rendered during the walk are not captured by the recording subsystem (raw CPU stepping path). Returns the new PC and SP. |
| `skip_until <pc>` | | `<address> [max_tstates]` | Fast-forward execution until PC reaches `<address>` (hex or decimal), or the t-state budget is exhausted. Breakpoints are skipped for the walk. Default budget: 100 frames of emulated time (~2 s), hard cap 700,000,000 t-states. Returns hit/timeout status and the final PC. |
| `run_tstates <N> [breakpoints]` | | `<count>` | Run the CPU for exactly `<N>` t-states (1 t-state = 1 ULA clock tick / 2 pixels), 1..14,000,000,000 in one call (more is refused, never cut), on the run timeline (**Counted runs** below). Useful for precise timing analysis and ULA-level debugging. |
| `run_to_scanline <N>` | | `<scanline>` | Run until the ULA beam reaches scanline `<N>`. For models with 312 scanlines (PAL), valid range is 0–311. |
| `run_scanlines <N>` | | `<count>` | Run forward by `<N>` scanlines from the current beam position. |
| `run_to_pixel` | | | Run until the next visible screen pixel boundary. Steps one pixel at a time through the display area. |
| `run_to_interrupt` | | | Run until the Z80 accepts a maskable interrupt (INT). Useful for stepping to the next frame boundary when interrupts are enabled. |
| `run_frame` | | | Run exactly one complete video frame worth of t-states. The beam stops at approximately the same position in the next frame, providing consistent "one frame forward" behavior. |
| `run_frames <N> [breakpoints]` | | `<count>` | Run `<N>` video frames' worth of t-states, 1..200,000 in one call (more is refused, never cut). Split-independent: `run_frames 30` + `run_frames 70` ends at the same t-state with the same machine state as `run_frames 100` (**Counted runs** below). `breakpoints`: the first breakpoint ends the run (default: skipped). |
| `run_ncycles <N>` | | `<count>` | Run exactly `<N>` CPU cycles (instructions). Each cycle executes one complete Z80 instruction. 1..10,000,000 (more is refused). |
| `pace [verb]` | | `[show \| presets \| set <preset> [ms] \| interval <ms> \| next \| prev \| start \| stop \| toggle \| step] [--json]` | The paced run (see **2.1 Paced run** below): the machine steps a frame, N scanlines or an instruction per interval on its own and stops at a breakpoint. |

**Implementation Details**:

**`step` / `stepin`**:
- Disables real-time execution temporarily
- Executes exactly 1 instruction via `Z80::Execute(1)`
- Captures and returns disassembly of executed instruction
- Updates UI with new register state
- Checks for breakpoint hits after execution

**`steps <N>`**:
- Validates `<N>` is a positive integer (hex or decimal)
- Executes N instructions in a tight loop
- More efficient than N separate `step` commands
- Still respects breakpoints (may stop before N instructions)

**`stepover`**:
- Analyzes the opcode at current PC
- If `CALL`, `RST`, or interrupt call:
  - Sets temporary breakpoint at PC + instruction_length
  - Resumes execution
  - Waits for breakpoint hit or timeout
  - Removes temporary breakpoint
- If not a call: behaves like `step`
- **Limitation**: May not work correctly if the call doesn't return

**`stepout`**:
- Implemented via `Emulator::StepOut()`
- Runs a raw stepping loop until the call stack unwinds to the caller
- Breakpoint traps are disabled for the walk (no-trap rule)
- Returns the new PC/SP and the emulator run state

**`skip_until <pc>`**:
- Implemented via `RunUntilCondition(pc == target, maxTStates)` on the raw CPU stepping path
- Default budget: `config.frame * 100` (~2 s of emulated time); fallback 6,988,800 when config is unavailable; hard cap 700,000,000 t-states
- Reports `hit=true/false` depending on whether the target address was reached within the budget
- Useful for skipping splash screens and delay loops without setting a breakpoint

**`reset`**:
- Calls `Emulator::Reset()` (soft); `reset hard` calls `Emulator::Reset(true)`: the same reset, then
  `PortDecoder::PowerCycle()` (the board's power-on state; on the ZX Next the boot ROM and the firmware run again)
- Reloads ROM from disk if configured
- Resets all peripherals: tape, disk, keyboard, sound
- Clears interrupt state
- Does NOT clear breakpoints or watchpoints

**Atomic Stepping Commands** (`run_tstates`, `run_to_scanline`, `run_scanlines`, `run_to_pixel`, `run_to_interrupt`):
- All require the emulator to be paused first
- All cancel any pending step-over breakpoints before executing
- All reset the frame-step target position to prevent drift
- Breakpoint checking can be skipped for non-interactive use (scripting APIs)

**Frame Stepping** (`run_frame`, `run_frames`):
- Executes exactly `config.frame` t-states per frame (model-dependent)
- Maintains beam position consistency across multiple frame steps
- `run_frame` uses a persistent target position to prevent cumulative drift; `run_frames` and `run_tstates` use the
  run timeline (**Counted runs** below)
- Resets target when other stepping commands are used

**Counted runs** (`run_frames`, `run_tstates`, `steps` / `run_ncycles`; re-api-efficiency F1, F2, 2026-11-19):
- **No silent limit.** A remote call (CLI, REST, WebSocket, MCP, the actions) runs every frame, t-state or
  instruction it asks for, or is refused before anything runs (REST 400, `count` and `max` in the body; the CLI and
  MCP text name the limit): `run_frames` 1..200,000 (as `run_until`'s `max_frames`), `run_tstates`
  1..14,000,000,000, `steps` 1..10,000,000. Lua and Python run in-process and take any count. Until 2026-11-19 the
  WebAPI cut `run_frames` to 10,000, `steps` to 100,000 and `run_tstates` to 10,000,000 without a word and the MCP
  text named the requested number.
- **The answer says what ran**, on every plane (`RunControl`'s `RunOutcomeNode`, `core/src/emulator/execution/runcontrol.h`):
  `count` (as asked), `frames_run`, `tstates_run`, `frame` (the frame counter) and `t` where it ended, and `stop`
  `{cpu, reason, breakpoint_id?, address?, access?, cpu_pc?}` with `reason` `done` (all of it ran; `steps` keep their
  `step`), `breakpoint` or `stopped`; `steps` add `executed` / `instructions_run`. `message` is one line built from
  that answer ("Ran 31000 frames (frame 31012, t 1234)", "Ran 12 of 31000 frames: stopped at breakpoint #2 (execute
  $8000) (frame 24, t 5678)"); the MCP text is that line, never the request. Lua `run_frames` / `run_tstates` return
  it as a table, Python as a dict.
- **Breakpoints**: skipped by default; `breakpoints` (REST / MCP / WebSocket body `"breakpoints": true`, CLI
  `run_frames <N> breakpoints`, Lua / Python `skip_breakpoints` false) lets the first one end the run, `stop` says
  which. The user taking control back ends a run at once (`revoked_by_user`, as every run).
- **The run timeline** (`Emulator::RunTimeline`): a run ends after the instruction that reaches its target, a few
  t-states past it. `run_frames` and the planes' `run_tstates` keep that overshoot: a run that starts exactly where
  the previous one ended (nothing moved the machine in between) aims at the previous target plus its own length, not
  at the current position plus its length. So one call of 100 frames, calls of 30 + 70, 100 calls of one frame and
  t-state slices adding up to 100 frames all end at the same frame, t-state and machine state
  (`core/tests/emulator/runsplit_test.cpp`: Pentagon, 48K, General Sound, tight General Sound). A slice already
  passed by the previous run's last instruction runs nothing (`tstates_run` 0). Any other run, a resume or a time
  travel move ends the timeline: the next run counts from where the machine stands. Time travel's own internal
  `RunTStates` calls stay off the timeline (one instruction at least, counted from the current position). A state
  transfer (`MachineStateTransfer`, clone) hands the source's timeline to the target, so both continue alike.
  The CPU profile books the run's last instruction and a frame end it crossed when the run ends: a report read right
  after a run counts every frame end and T-state it ran, wherever its target lies
  ([cpu-profile.md](../../analysis/cpu-profile.md), "The window's end").

**Host audio** (every stepping command, `run_frames` included): the run goes at full host speed, so the host
audio output gets nothing for its duration, on every machine and from every sound source - as while paused.
The machine computes the same samples as at normal speed (TTD determinism; captures and recordings still get
them). TTD seek / replay and turbo mode hold the output the same way; the user's master mute is never touched.
Each hold ends with the run, seek or turbo span that took it (also when it fails), and `resume` drops any hold
whose reason is not in effect then, so a resumed machine is always heard. The mixer (`mixer`,
`GET /audio/mixer`) reports it under `host_output`: `held`, `holders` (active holds by reason: `direct_run`,
`ttd_replay`, `turbo`, `unpaced`), `holds_taken` (by reason), `stale_holds_cleared` (leaked holds a resume dropped),
`frames_delivered`, `frames_audible`, `frames_held`, and `device`: the host device and its ring (`drc_target_ms`,
`drc_trim`, `drc_target_raises`, `name`, `sample_rate_hz`, `buffer_ms`, `output_latency_ms`, `ring_ms`, `trough_ms` - the least the
device callbacks left over the last second, `trough_windows`, `underruns` - gaps, `ring_overruns`, `latency_ms`,
`reinits`).

**Operation log** (`ops`):

Every operation on the machine as a whole goes through one place, the machine state coordinator
([architecture](../../../inprogress/2026-10-09-machine-state-coordinator/architecture.md)); it decides whether the
operation may run now, what it does to a TTD session, and logs the outcome. The log is always on and keeps the last
1024 operations per emulator. Covered now: `reset` (soft / hard), disk autostart, snapshot load, media insert / eject
/ discard (tape, disk, hard disk, SD, CD, the NeoGS SD card), a new blank disk, the network settings, an IDE unit's
drive and an RZX playback's snapshot block or seek back; more operations join it in later steps.

| Form | What it shows |
| :--- | :--- |
| `ops` | The newest 20 operations, oldest first. |
| `ops <n>` / `ops all` | The newest `n` (`0` or `all`: every operation kept). |
| `ops since <seq> [n\|all]` | Only operations after `seq` (the `last #` of a previous answer): poll for what is new. |

Each operation: `seq` (1, 2, ... never reused), the frame and T-state when it finished, the host wall time, `kind`
(`reset`, `autostart`, `snapshot-load`, `media-insert`, `media-eject`, `media-discard`, `disk-create`,
`network-change`, `ide-drive-kind`, `rzx-restore`, `model-switch` - a refused model switch, `timeline-cut` - Rec From
Here with the media decisions, `rom-load`, `gs-card-switch`, `speed-change`, `state-transfer`, `slot-change` and
`cd-front-panel` - refused ones only, `tool-edit` - a memory, register, port or sector edit by a tool, `ttd-start`,
`ttd-stop`, `ttd-discard`, `timeline-seek` - a seek, a step or a reverse run, `ttd-load`), `source`
(the surface that asked: `qt`, `webapi`, `mcp`, `cli`, `lua`, `python`, `gdb`, `dezog`; `unknown` for the emulator's
own threads), the machine `mode` the rules saw (`live`,
`recording`, `black-box`, `replaying`, `detached`), `status` (`done`; `refused` - nothing happened, `detail` is the
reason every surface shows; `failed` - the owner could not do it, `detail` is the error), `effect` on the TTD
session (`none`, `end-keep-history`, `media-changed`, `stop-then-media-changed`, `machine-changed`,
`timing-changed`), `summary` (soft / hard, the snapshot path, the slot and the medium), `detail` (`no change` when
there was nothing to do) and `repeats`: the same tool edit again (a script's pokes) counts in the newest entry, which
takes the new `seq` (so `seq` may skip numbers; a poller sees the entry again). The report also
carries the current `mode`, `last_seq` and `capacity`. Every refusal is logged, also the ones a surface gets when it
asks before preparing a change itself (an upload, a file dialog): the same sentence, under that surface's name.

Example (a reset, a tape loaded while a recording runs - an event of the recording - and the same tape loaded live):

```
> ops
Operations (mode live, last #3, 3 shown, ring of 1024):
  #1  frame 812 t 0  reset soft  done  [recording, cli]  ttd: end-keep-history
  #2  frame 950 t 41210  media-insert tape /games/elite.tzx  done  [recording, webapi]
  #3  frame 1130 t 7  media-insert tape /games/elite.tzx  done  [live, qt]  ttd: media-changed
```

The same report is WebAPI `GET /api/v1/emulator/{id}/operations[?since=&limit=]`, Lua `operations(since, limit)`,
Python `emu.operations(since=0, limit=0)` and the MCP `emulator_manage` action `operations` (`since`, `limit`).

**Performance Notes**:
- `step` commands disable real-time rendering for precision
- Frequent stepping may impact overall emulation performance
- Use `resume` to return to full-speed emulation

#### 2.1 Paced run and runs to a place (Stream Deck D1, D2)

**The paced run** (`execution::RunPacer`, `core/src/emulator/execution/runpacer.h`; module doc
[SPEED-CONTROL.md](../../../inprogress/2026-02-07-speed-control/SPEED-CONTROL.md#2026-10-21-the-pace-in-the-core)):
the debugger's speed control ladder in the core, one pacer per instance, the same on every surface and in the Qt
widget (now its client). Presets, coarse to fine: `full` (no pacing: the machine runs at its speed), `25fps`, `5fps`,
`1fps` (a frame per 40 / 200 / 1000 ms), `frame`, `100lines`, `10lines`, `1line`, `1op` (one unit per the adjustable
interval, 1..5000 ms, default 1000). A run steps on the pacer's own thread (only while it runs) with breakpoints
honoured: a breakpoint ends it with the machine paused there (`stop_reason` `breakpoint`, `breakpoint` {id, address});
so do a resume of the machine (`resumed`), another surface holding run control (`held`), the user taking control back
(`revoked`) and the instance going (`gone`). Choosing a preset acts as the slider: a paced preset while the machine
runs at full speed pauses it and starts the pace; `full` while the pace runs stops it and resumes the machine.

| Verb | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| pace (read) | | `{preset, label, index, unit, count, interval_ms, effective_ms, adjustable, running, ticks, stop_reason, breakpoint?, presets}` | ✅ Implemented |
| pace set | `preset?`, `interval_ms?` | Choose a preset (id, label or index) and / or the adjustable interval | ✅ Implemented |
| pace next / prev / by | `delta` (by) | A finer / coarser preset, clamped (`edge: true` at an end) | ✅ Implemented |
| pace start / stop / toggle | | Run at the pace / stop it (the machine stays paused) / the dial's push: a running pace stops, a machine at full speed pauses, else the pace starts | ✅ Implemented |
| pace step | | One unit of the preset now (a running pace stops first); `stop` as a step's | ✅ Implemented |

| Plane | Read | Change |
| :--- | :--- | :--- |
| CLI | `pace`, `pace presets` | `pace set 5fps`, `pace interval 200`, `pace next`, `pace start`, `pace step` |
| WebAPI | `GET /api/v1/emulator/{id}/run_pace` | `POST /api/v1/emulator/{id}/run_pace` `{op: set\|next\|prev\|by\|start\|stop\|toggle\|step, preset?, interval_ms?, delta?}` (scope run) |
| WebSocket | the GET as a `call`; push: `pace` in the `run.state` topic and readout (`preset`, `label`, `unit`, `count`, `interval_ms`, `effective_ms`, `running`, `stop_reason`) | the POST as a `call` |
| MCP | `control_execution` action `pace` (`pace_op` `get`) | `control_execution` action `pace`, `pace_op` `set` / `next` / `prev` / `start` / `stop` / `toggle` / `step`, `preset`, `interval_ms` |
| Python | `emu.pace()` | `emu.pace_set("5fps", 200)`, `pace_interval(ms)`, `pace_next()`, `pace_prev()`, `pace_start()`, `pace_stop()`, `pace_toggle()`, `pace_step()` (a refusal raises `RuntimeError`) |
| Lua | `pace()` | `pace_set("5fps", 200)`, `pace_interval(ms)`, `pace_next()`, ... `pace_step()` (a table with `ok`, `error` on a refusal) |
| Actions | readout `run.state` → `pace`, toggle `toggle.run.pace_toggle` | `run.pace_set`, `run.pace_next`, `run.pace_prev`, `run.pace_by` (a dial), `run.pace_shuttle_faster` / `_slower` (a shuttle ring), `run.pace_toggle`, `run.pace_stop`, `run.pace_step` |
| Qt | the debugger's speed control shows the pacer (`NC_RUN_PACE`) | its slider, interval, play / pause and step submit the actions |

**Runs to a place.** Each is a `RunControl` verb (`core/src/emulator/execution/runcontrol.h`: the claim rule, the
revoked answer, `pc`, `sp`, `state`), on every plane:

| Verb | Arguments | CLI | WebAPI | MCP `control_execution` | Python / Lua | Action |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| run to scanline | `scanline` | `run_to_scanline <N>` | `POST /run_to_scanline` | `run_to_scanline` (`scanline`) | `run_to_scanline(n)` | `run.to_scanline` (`line`) |
| run N scanlines | `count` 1..1000 | `run_scanlines <N>` | `POST /run_scanlines` | `run_scanlines` (`count`) | `run_scanlines(n)` | `run.n_scanlines` (`count`) |
| run to the first paper pixel | | `run_to_pixel` | `POST /run_to_pixel` | `run_to_pixel` | `run_to_pixel()` | `run.to_pixel` |
| run until PC | `pc`, `max_tstates?` (0: 100 frames, at most 700000000), `breakpoints?` (false: skipped) | `skip_until <pc> [max]` | `POST /skip_until` `{pc, max_tstates?, breakpoints?}` | `run_until_pc` (`pc`, `max_tstates`, `breakpoints`) | `skip_until(pc, max)` | `run.until_pc` (`pc`, `max_tstates?`, `breakpoints?`) |
| run to the cursor | `addr?` (else the Qt disassembly's cursor), `max_tstates?` (0: 500 frames); a breakpoint on the way stops it | `action run run.to_cursor addr=#8000` | `POST /skip_until` `{pc, breakpoints: true}` | `run_until_pc` with `breakpoints` true | `action("run.to_cursor", addr=...)` | `run.to_cursor`; Qt Debug menu "Run to Cursor" |
| run until a frame-end rule holds | `if?` (a frame-end condition), `text?` (ROM-font OCR), `screen?` (`changed` / `stable`, `stable_frames?` 25), `event?` (a game event), `match?` (`any` / `all`), `max_frames?` (3000, at most 200000), `breakpoints?` (false), `keys?` (a key schedule played from the first frame), `record?` (start a TTD recording first) | `run_until [N] text="PRESS" if="M(#5C3A)==1"` | `POST /run_until` | `run_until` (`condition` for `if`) | `run_until(text=..., condition=...)` / `run_until{text=...}` | |
| N instructions | `count` 1..10000000 (more is refused) | `run_ncycles <N>`, `steps <N>` | `POST /steps` | `step_n` (`count`) | `steps(n)` | `run.steps` (`count`) |
| N frames (**Counted runs** above) | `count` 1..200000, `breakpoints?` | `run_frames <N> [breakpoints]` | `POST /run_frames` `{count, breakpoints?}` | `run_frames` (`frames`, `breakpoints`) | `run_frames(n, skip_breakpoints)` | `run.frames` (`count`) |
| N t-states, on the run timeline | `count` 1..14000000000, `breakpoints?` | `run_tstates <N> [breakpoints]` | `POST /run_tstates` `{tstates, breakpoints?}` | `run_tstates` (`tstates`, `breakpoints`) | `run_tstates(n, skip_breakpoints)` | `run.tstates` (`count`) |
| step a source line | `max_tstates?` | `listing step_line` | `POST /listing/step_line` | `symbols` `step_line` | `listing_step_line()` | `run.step_line` |
| run to a source line | `line`, `max_tstates?` | `listing run_to_line <N>` | `POST /listing/run_to_line` | `symbols` `run_to_line` | `listing_run_to_line(n)` | `run.to_line` (`line`) |

The WebAPI's `skip_until`, `run_to_pixel` and the listing routes run on the long-call pool through `RunControl`
since 2026-10-21 (the listing ones ran on an I/O thread before); `skip_until` answers `hit`, `target`, `max_tstates`
and `stop`.

So do, since 2026-11-27, the synchronous forms of the long TTD verbs (those that take `async=true`: `find-last`,
`reverse-continue`, `probe-frames`, `dump`, `load`, ...) and of `analysis` `experiment`, `cover`, `trace` and `build`
with `wait`: a long call of one client holds no other client's request. The pool has 4 threads, a fifth long call
waits for one.

**Run until, and frame watches** (`core/src/debugger/watch/framewatch.h`,
[design](../../../inprogress/2026-11-03-run-until-watches/README.md)). One spec, checked at every frame end: `if` (the
conditional-breakpoint language without access operands: `M(x)`, `W(x)`, registers, `FRAME`, `x@prev`, labels), `text`
(a substring of the ROM-font OCR of the screen, case-sensitive), `screen` (`changed`: the displayed screen memory and
the border differ from the start - 6,912 bytes of a ZX screen, not the whole page; `stable`: they held `stable_frames`
frame ends), `event` (a profile's game event fired), `match` (`any`
by default, `all`: every rule at the same frame end).

- `run_until` is a direct run that stops, paused, at the end of the first frame where the spec holds, or after
  `max_frames`. It answers `met`, `outcome` (`met` / `budget` / `breakpoint` / `aborted`), `frames`, `frame`, `pc`,
  `ttd_frame` (with a recording), `ms`, `hit` (`reasons`, `text_line`, `stable_for`, `event_fires`) and a one-line
  `text`. Breakpoints are skipped unless `breakpoints` is true. It replaces the `run_frames` chunks + a read loop.
- One call proves a fix: `keys` (the `key schedule` items, `F:KEY[+KEY][*H]`) plays a schedule from the run's first
  frame, replacing one queued before; the rest the run did not reach when the rule held is dropped (`keys`: `played`
  or `cut` in the answer), so no key is pressed in a later run. `record: true` starts a TTD recording first and
  leaves it on for `find_last` / `cause_chain` on the run (`recording: true`; already recording, it goes on). A bad
  item refuses the call before anything runs. After `load_software`, `run_until record=true keys=10:p*20,40:o*30
  if='M(#816B)=0'` is the whole load, record, input, run, check cycle.
- A **watch** is the spec armed on the running machine (at most 16): `label?`, `then` (`pause`, the default, or
  `notify`), `once` (default true). A hit is published as `watch_hit` on the WebSocket `debug.events` and moves the
  debugger `seq` (`debug/wait` wakes); `then: pause` pauses at that frame end with the stop reason `watch` (the
  snapshot's `pause` names `watch_id`, `watch_label`, `frame`, `reasons`). A direct run is not paused by a watch; a
  TTD seek checks none. Nothing armed costs one relaxed load per frame.

| Verb | CLI | WebAPI | MCP `control_execution` | Python | Lua |
| :--- | :--- | :--- | :--- | :--- | :--- |
| run until | `run_until [N] key=value ...` | `POST /run_until` | `run_until` | `emu.run_until(**rules)` | `run_until{...}` |
| arm a watch | `watch add key=value ...` | `POST /watches` (201) | `watch_add` | `emu.watch_add(**rules)` | `watch_add{...}` |
| list the watches | `watch list` | `GET /watches` | `watch_list` | `emu.watches()` | `watches()` |
| remove one / all | `watch del <id\|all>` | `DELETE /watches/{id\|all}` | `watch_remove` (`watch_id`) | `emu.watch_remove(id)` | `watch_remove(id)` |

Python takes `condition=` for `if` (a keyword); MCP takes `condition` too and sends it as `if`. CLI values with spaces
are quoted (`text="GAME OVER"`); a bare number is `max_frames`.

#### Test plans (`plan`)

A plan is a JSON list of steps run in one go against one paused machine, answered by one report
([design](../../../inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md), `core/src/debugger/plan/`). It
replaces the round trips of poke, run, read, compare: a routine called 60 times with its T-states checked is one
call.

```json
{"version": 1, "steps": [
  {"op": "write", "addr": "$9000", "hex": "00"},
  {"op": "repeat", "count": 60, "steps": [{"op": "call", "pc": "$8000", "return_pc": "$7000", "tstates": 1000}]},
  {"op": "expect", "name": "counter", "left": {"addr": "$9000"}, "right": 60},
  {"op": "expect", "left": {"metric": "last_tstates"}, "right": 31, "compare": "le"}]}
```

| Operation | Fields | Meaning |
| :--- | :--- | :--- |
| `set` | `registers {name: value}` | registers in the given order (names as the debugger's: pairs, bytes, shadows `AF'`, `I`, `R`, `IM`, `IFF1`, `IFF2`) |
| `write`, `expect_memory` | `addr`, or `page` + `offset` (`kind` `ram` / `rom`), or `symbol`; `hex` | a tool edit (no guest T-states; recorded by TTD) / an exact compare, the failure shows 32 bytes from the first mismatch |
| `fill`, `read` | as `write`, `length` (+ `value` for `fill`) | |
| `port` | `port`, `value` | an OUT through the machine's decoder with its side effects (paging, AY, border), no guest T-states |
| `nextreg` | `index`, `value` | the Next only |
| `input` | `events [{frame, key, hold?}]` | queued as a key schedule the next runs play |
| `run` | `tstates`, `until_pc?`, `until_page?` (RAM page), `breakpoints?` | a direct run; `until_pc` stops before that instruction (a tap that ends a direct run, not a breakpoint); not reached in the budget fails |
| `run_frames` | `frames`, `breakpoints?` | whole frames |
| `run_until` | the frame-watch rules (`if`, `text`, `screen`, `stable_frames`, `event`, `match`), `max_frames?` | as `run_until`; not met fails |
| `call` | `pc` or `symbol`, `return_pc`, `tstates`, `breakpoints?` | pushes `return_pc`, sets PC, runs until PC = `return_pc` with SP back where it was (a deeper pass goes on); out of budget fails |
| `repeat` | `count`, `steps` | nested, at most 8 levels; at most 100,000 expanded steps |
| `let` | `name`, `value` (operand) | a saved baseline |
| `expect` | `left`, `right` (operands), `compare` (`eq` default, `ne`, `lt`, `le`, `gt`, `ge`) | |
| `expect_regs` | `registers` | exact |
| `expect_screen` | `digest` / `changed: true` / `unchanged: true` / `text` / `similar: {reference, min_ssim, window?, area?}` | the frame-watch digest (changed against the plan's start or the last screen check), ROM-font OCR; `similar`: the live frame (as `capture` writes it) against a PNG by mean greyscale SSIM (8 x 8 windows by default, [compare tools](#picture-and-sound-comparison-unreal-ssim-unreal-wavcmp)), the score as an observation, or as `actual` on failure; the reference is an input no output may overwrite |
| `read_regs`, `read_state` | | observations: the registers; pc, sp, the page at pc, the registers, 8 stack words |
| `capture` | `path`, `mode` (`live` default, `completed`), `area` (`full` default, `screen`: the working picture) | a PNG |
| `checkpoint` | `path` (no extension: the best format the machine has) | a snapshot |

Operands: a number (JSON or text in any notation: `$8000`, `#8000`, `0x8000`, `8000h`), `{"register": "A"}`,
`{"addr" | "page"+"offset" | "symbol", "type"}` (memory as `u8` (default), `u16le`, `u32le`, `i8`, `i16le`, `i32le`,
`u16be`; a `symbol` without `type` is the symbol's value), `{"saved": "name"}`, `{"metric": ...}`; objects take
`mask` and `add` (an overflow fails, never wraps). Metrics, all counted from the plan's start: `last_tstates` (the
last `run` / `call` / `run_frames` / `run_until`; a call's body and its RET), `tstates`, `frames`, `interrupts`
(accepted), `missed_interrupts` (as `state interrupts` counts them), `irq:<field>` ([frame INT
diagnostics](#frame-int-diagnostics-irq): `raised`, `missed_di`, `guard_busy`, ...), `span:<section>.<count|max|median|p95|over_budget>`
(the section timer). Every step takes a `name`, which labels its observation and its failure.

- **A fixed start**: the root `"start": {"snapshot": "file.szx"}` loads that snapshot (on this machine, no model
  switch) before the first step, and the counters start after it: two runs from one start give the same report and
  the same files.
- **Its own invariants**: the root `"invariants"` (the rule document, or a rule file) loads
  [live invariants](#live-invariants-invariants) after the start and before the first step, replacing the loaded
  rules (they stay loaded after the plan). A `fail` rule broken in a step fails that step ("invariant 'name'
  (bug): address $X at PC $Y, frame N of the plan"), a `stop` rule ends the run ("stopped by invariant ..."); the
  report's `invariants` has the violations (`violations {total, recorded, dropped, failures}`, the first 20
  `records`). Rules loaded before the plan (`invariants load`) act the same way.
- **Validated first**: fields (an unknown one is an error), ranges, the nesting, symbols, pages, the model, the
  start snapshot, the invariants' rules, the artifact folders and paths written twice. An invalid plan changes nothing (400 with the first
  error).
- **No output overwrites an input**: an artifact or the `out` report on the plan file, the start snapshot, the
  machine's snapshot file or a medium's source (by path, symlink or hard link) is refused at validation.
- **Runs count from where the machine stands**: the plan starts its own run timeline, and a `checkpoint` ends it
  (a snapshot does not hold the carry of the last run past its target), so a plan that runs 50 frames, checkpoints and
  runs 50 more ends exactly where 50 frames from that checkpoint end. One `run_frames 100` with no checkpoint may end
  one instruction away from both (the carry). `read_state`'s `frame` counts from the plan's start.
- **The machine must be paused** (or never started): a plan on a running machine is refused (409), as is one while
  another surface holds run control.
- **The first failing step ends the plan.** The report: `ok`, `completed_steps`, `tstates`, `frames`,
  `observations` (`let`, `read*`), `artifacts`, and on failure `failed_step` (the expanded index) and `failure`
  (`op`, `name`, `repeat_path`, `message`, `comparison`, `actual`, `expected`, `detail`, `state`). The text form is
  one summary line and one line per observation.
- Not yet: `symbol_slots`, build identity (`build` / `expect_build`), `spans_reset` /
  `profile_mark`, the `plan.progress` topic and `async` jobs.

| Verb | CLI | WebAPI | MCP `plan` | Python | Lua |
| :--- | :--- | :--- | :--- | :--- | :--- |
| run a plan | `plan run <file\|json> [out=<file>]` | `POST /plan/run` `{plan \| path, out?}` | `action: run`, `plan` or `path`, `out?` | `emu.plan_run(dict\|json\|path, out="")` | `plan_run(table\|json\|path [, out])` |
| validate a plan | `plan validate <file\|json>` | `POST /plan/validate` `{plan \| path}` | `action: validate` | `emu.plan_validate(...)` | `plan_validate(...)` |

WebSocket: the routes as `call`s. Headless: `unreal-qt --headless --plan plan.json [--plan-out report.json]` runs the
plan on the instance's machine (paused first), prints the report's text and quits: exit 0 passed, 9 a step failed,
2 the plan did not run (invalid, its start did not load). `--plan` and `--script` do not go together.

#### Live invariants (`invariants`)

Rules a program must keep while it runs, checked by breakpoint taps as it runs, with a record per violation, an
optional stop and a failed test plan ([reference](../../analysis/invariants.md),
[design](../../../inprogress/2026-12-10-inspeccy-borrowings/06-live-invariants.md), `core/src/debugger/invariants/`).
Kinds: `readonly` (ranges never written), `exec_only_in` (code only executed in the ranges), `sp_within` (SP between
`lo` and `hi`), `write_before_read` (no byte read before it was written). Ranges: `$8000-$9FFF`, `ram2:$0000-$1FFF`,
`rom1`. `on_violation`: `record` (default), `stop`, `fail`. Inspeccy's `.inv` text (`readonly8k` / `readonly16k`) is
accepted as a rule file. Nothing is armed while no rule is loaded.

| Verb | CLI | WebAPI | MCP `invariants` | Python | Lua |
| :--- | :--- | :--- | :--- | :--- | :--- |
| load rules (replaces the rules and the violations) | `invariants load <file\|json>` | `POST /invariants/load` `{file \| rules}` | `action: load`, `rules` or `file` | `emu.invariants("load", file=... \| rules=dict\|text)` | `invariants("load", path \| table)` |
| the rules and counts | `invariants list` | `GET /invariants/list` | `action: list` | `emu.invariants("list")` | `invariants("list")` |
| remove them | `invariants clear` | `POST /invariants/clear` | `action: clear` | `emu.invariants("clear")` | `invariants("clear")` |
| the places (rule, address, instruction; every violation counted, most first) and the records | `invariants violations [since] [limit=N] [top=N]` | `GET /invariants/violations?since=&limit=&top=` | `action: violations`, `since?`, `limit?`, `top?` | `emu.invariants("violations", since=0, limit=100, top=10)` | `invariants("violations", {since=, limit=, top=})` |

A record: `index, rule, kind, bug` (`code_overwritten`, `exec_outside`, `stack_out_of_bounds`, `read_unwritten`),
`address`, `page` / `page_name`, `value`, `pc`, `sp`, `frame`, `t`. WebSocket: the routes as `call`s, topic
`debug.invariants` (`{available, armed, rules, total, recorded, dropped, failures, recent}`, the newest 8 records).
Headless: the plan's root `invariants` (a `fail` rule broken gives exit 9).

#### Peephole hints (`peephole`)

Instructions that, on every execution seen, did work the code did not need, ranked by the T-states they would save
over the run ([reference](../../analysis/peephole.md),
[design](../../../inprogress/2026-12-10-inspeccy-borrowings/05-peephole-hints.md),
`core/src/debugger/analyzers/peephole/`). Rules: `redundant_load`, `load_from_register`, `inc_dec`, `ld_half`,
`ld_pair`, `rr_no_carry`, `carry_already_clear`, `call_ret`. A CPU-step subscriber while on; nothing while off.

| Verb | CLI | WebAPI | MCP `peephole` | Python | Lua |
| :--- | :--- | :--- | :--- | :--- | :--- |
| switch on | `peephole start [max_sites=N replay= reset= profile= min_ratio=]` | `POST /peephole/start` `{...}` | `action: start` | `emu.peephole("start", ...)` | `peephole("start", {...})` |
| switch off (the sites stay) | `peephole stop` | `POST /peephole/stop` | `action: stop` | `emu.peephole("stop")` | `peephole("stop")` |
| forget the sites | `peephole reset` | `POST /peephole/reset` | `action: reset` | `emu.peephole("reset")` | `peephole("reset")` |
| the totals | `peephole status` | `GET /peephole/status` | `action: status` | `emu.peephole("status")` | `peephole("status")` |
| the findings | `peephole report [top=N profile=speed\|size\|both min_ratio=X smc=true]` | `GET /peephole/report?...` | `action: report`, `top?`, `profile?`, `min_ratio?`, `smc?` | `emu.peephole("report", top=10)` | `peephole("report", {top = 10})` |

A finding: `rule, address, page, page_name, label?, instruction, suggestion, why, executions, held, saved_t_each,
saved_t, saved_bytes, link?` (pairs: `adj` or `path/N`), `smc?`. `min_ratio` (1.0) is the share of executions a rule
must hold on; sites whose bytes changed between executions (self-modifying code) are left out unless `smc=true`.
`replay=true` counts TTD replay passes too (a recording analysed offline). WebSocket: the routes as `call`s.

#### Frame INT diagnostics (`irq`)

The frame interrupt counters of `state interrupts` (always on) plus an optional event capture: each pulse that ended
untaken with the CPU state, the places pulses were lost, acceptances while a guard flag was busy, late acceptances
([reference](../../analysis/interrupts.md),
[design](../../../inprogress/2026-12-10-inspeccy-borrowings/04-interrupt-diagnostics.md),
`core/src/debugger/interrupts/`). The capture is told by the CPU only when a pulse ends untaken or is acknowledged:
nothing per instruction, nothing at all until started.

| Verb | CLI | WebAPI | MCP `irq` | Python | Lua |
| :--- | :--- | :--- | :--- | :--- | :--- |
| start the capture | `irq start [<file>\|config=<json>] [events=missed,guard_busy,late max_events=N late_t=T]` | `POST /irq/start` `{config? \| file?, events?, max_events?, late_t?}` | `action: start`, `events?`, `max_events?`, `late_t?`, `guards?`, `file?` | `emu.irq("start", config={...})` | `irq("start", {version = 1, guards = {...}})` |
| stop it (the events stay) | `irq stop` | `POST /irq/stop` | `action: stop` | `emu.irq("stop")` | `irq("stop")` |
| zero the counters, forget the events | `irq reset` | `POST /irq/reset` | `action: reset` | `emu.irq("reset")` | `irq("reset")` |
| the counters and the capture's state | `irq status` | `GET /irq/status` | `action: status` | `emu.irq("status")` | `irq("status")` |
| the newest events and where pulses were lost | `irq report [top=N]` | `GET /irq/report?top=` | `action: report`, `top?` | `emu.irq("report", top=10)` | `irq("report", {top = 10})` |

Configuration: `{"version": 1, "events": ["missed", "guard_busy", "late"], "max_events": 256, "late_t": 200,
"guards": [{"name", "at": "$5C78" | "ram2:$0100", or "symbol", "type": "u8" | "u16le", "idle": 0}]}` (events default
missed + guard_busy; `late_t` without `events` turns late on; at most 16 guards, read with the debugger's
side-effect-free reads at each acknowledge and with each record). An event: `index, kind` (`missed_di`,
`missed_di_halt`, `missed_ei_shadow`, `missed_iff1_set`, `missed_nmi`, `guard_busy`, `late`)`, frame, t, pc, page,
page_name, label?, sp, iff1, iff2, im, halted, latency?, guards? {name: value}`; the ring keeps the newest
`max_events` (`omitted` counts the rest), the places 256 (page, PC) buckets (`bucket_overflow`). Test plans read the
same counters as metrics `irq:<field>` (`raised`, `accepted`, `retriggered`, `missed`, `missed_di`, `missed_di_halt`,
`missed_ei_shadow`, `missed_iff1_set`, `missed_nmi`, `masked`, `guard_busy`, `late`), counted from the plan's start.
WebSocket: the routes as `call`s, topic `debug.irq`.

#### Wait accounting (`waits`)

The CPU time a program spends polling a status until it changes: an FT812 register over the VDAC2 SPI (`REG_DLSWAP`,
`REG_CMD_READ`, ...), a TS-Conf register (`DMA_STATUS` #27AF), the VDAC4 ESP link's markers, ports you name. The frame
cost counts such a loop as work; with `waits` on, `frame_cost` adds the last frame's `tstates_wait` and `tstates_work`
([reference](../../analysis/waits.md), `core/src/debugger/waits/`). Off, every source tests one pointer.

| Verb | CLI | WebAPI | MCP `analyze_performance` | Python | Lua |
| :--- | :--- | :--- | :--- | :--- | :--- |
| start counting | `waits start [max_gap=T sources=ft812,tsconf,vdac4_link,port,all ports=0x27AF,0x00FE/0x00FF]` | `POST /waits/start` `{max_gap?, sources?, ports?}` | `action: waits`, `op: start`, `max_gap?`, `sources?`, `ports?` | `emu.waits("start", max_gap=2000)` | `waits("start", {ports = "0x00FE/0x00FF"})` |
| stop (the counters stay) | `waits stop` | `POST /waits/stop` | `op: stop` | `emu.waits("stop")` | `waits("stop")` |
| zero the counters | `waits clear` | `POST /waits/clear` | `op: clear` | `emu.waits("clear")` | `waits("clear")` |
| the totals and the last frame | `waits status` | `GET /waits/status` | `op: status` | `emu.waits("status")` | `waits("status")` |
| the statuses with most wait | `waits report [top=N]` | `GET /waits/report?top=` | `op: report`, `top?` | `emu.waits("report", top=10)` | `waits("report", {top = 10})` |

A status row: `source, address, name, reads, wait_intervals, wait_tstates, wait_share, last_frame_wait_tstates,
longest_wait_tstates, last_value, pcs [{pc, page, page_name, count, loop_tstates, where?}]`. WebSocket: the routes as `call`s.

#### FT812 display log (`displaylog`)

Each display list swap of the TS-Conf VDAC2 / VDAC4 card's FT812 as it is asked for (a host write of `REG_DLSWAP`
with the Z80 PC, or the coprocessor's `CMD_SWAP`) and as it is applied (the FT812 frame and line, whether the words
changed, the list's version), in the machine's time; per apply how many FT812 frames the list before was shown. Where
a game's jerks come from: a list held longer than its neighbors, a swap that showed the same words, a line swap inside
the picture ([reference](../../analysis/display-log.md), `core/src/emulator/platforms/tsconf/evedisplaylog.h`); with
`hazards=true` also the `RAM_G` blocks a frame's drawing read that the host or the coprocessor wrote in the same frame,
with the host writes' PC. Off, the chip has no observer.

| Verb | CLI | WebAPI | MCP `analyze_performance` | Python | Lua |
| :--- | :--- | :--- | :--- | :--- | :--- |
| start logging (`hazards`: the RAM_G hazards too) | `displaylog start [capacity=N hazards=true]` | `POST /displaylog/start` `{capacity?, hazards?}` | `action: displaylog`, `op: start`, `capacity?`, `hazards?` | `emu.displaylog("start", capacity=8192, hazards=True)` | `displaylog("start", {capacity = 8192, hazards = true})` |
| stop (the events stay) | `displaylog stop` | `POST /displaylog/stop` | `op: stop` | `emu.displaylog("stop")` | `displaylog("stop")` |
| forget the events | `displaylog clear` | `POST /displaylog/clear` | `op: clear` | `emu.displaylog("clear")` | `displaylog("clear")` |
| the totals and the hold histogram | `displaylog status` | `GET /displaylog/status` | `op: status` | `emu.displaylog("status")` | `displaylog("status")` |
| the newest events | `displaylog report [last=N]` | `GET /displaylog/report?last=` | `op: report`, `last?` | `emu.displaylog("report", last=64)` | `displaylog("report", {last = 64})` |
| the shown list walked | `displaylog list [which=shown\|pending \| event=N \| frame=N] [max=N vertices=true]` | `GET /displaylog/list?which=&event=&frame=&max=&vertices=` | `op: list`, `which?`, `event?`, `frame?`, `max?`, `vertices?` | `emu.displaylog("list", vertices=True)` | `displaylog("list", {which = "pending"})` |

An event: `seq, kind (requested / applied), source (host / coprocessor / state), mode (line / frame), clock, hz,
chip_frame, line, list, machine_frame, frame_tact`; applied adds `changed, unscanned, mid_frame, held?, latency_clocks?`,
a host request by the Z80 `pc, page, page_name, where?`. A list step: `index, word, text, depth, primitive, handle,
cell, translate_x, translate_y`, a vertex adds `x, y` (1/16 px, translate applied), `format, source, stride,
layout_height, width, height, transform`. WebSocket: the routes as `call`s.

#### Picture and sound comparison (`unreal-ssim`, `unreal-wavcmp`)

Offline tools beside the emulator binaries ([design](../../../inprogress/2026-12-10-inspeccy-borrowings/07-compare-tools.md)),
ported from Inspeccy's companions (BSD 2-Clause, `tools/compare/LICENSE-inspeccy`); the library is
`core/src/common/compare/` (`ssim.h`, `audiosimilarity.h`), used by the plan's `expect_screen` `similar`. The options
and printed lines are Inspeccy's, so its scripts work with the binary name changed. Exit codes: 0 pass, 1 below the
threshold, 2 bad input. Scores are diagnostics, not proof: SSIM is greyscale, the sound metrics are heuristic.

| Tool | Arguments | What |
| :--- | :--- | :--- |
| `unreal-ssim A B` | two folders of numbered `.bmp` / `.png` frames (name order) or two images; `--offset N`, `--search [--search-range N --search-step N --sample N]`, `--windows N` (per-window alignment: drift), `--window N` (SSIM window, 8), `--worst N`, `--min-ssim X` | mean / median / min / max SSIM of the frame pairs, the shares above 0.9 / 0.7 and below 0.5, the worst pairs |
| `unreal-wavcmp REF TEST` | integer PCM WAV (8 / 16 / 32-bit, any rate, downmixed, resampled to 11025 Hz); `--skip-s S`, `--max-shift-s S` (alignment search, 5), `--min-spec X` (0.75), `--min-env X` (0.6), `--verbose` (per-window drift) | the alignment, spectral / envelope / raw-wave correlation, RMS levels, the drift in ms/s; the envelope is not enforced on material without dynamics |

### 3. State Inspection

Commands to view and analyze the internal state of the selected emulator instance. Essential for debugging, reverse engineering, and understanding program behavior.

| Command | Aliases | Arguments | Description |
| :--- | :--- | :--- | :--- |
| `registers` | `regs`, `r` | | Display complete Z80 CPU register state. Shows main registers (AF, BC, DE, HL, IX, IY, SP, PC), alternate register set (AF', BC', DE', HL'), special registers (I, R, MEMPTR, IFF1, IFF2, IM, HALT), flags (S, Z, Y, H, X, P/V, N, C), and the time (frame, CPU T-states since the frame's start). `registers <name> [value]` / `registers get|set` read or write one register: the table names, MEMPTR (alias WZ), IM (0-2), IFF1 / IFF2 (0-1). |
| `debugmode <on\|off>` | | `on` or `off` | Enable or disable detailed memory access tracking. When ON, the emulator records every memory read/write for analysis via `memcounters`. **Warning**: Significant performance impact (~50% slower). Use only when analyzing specific memory access patterns. |
| `memcounters [reset]` | `memstats` | `[reset]` | Display memory access statistics when debug mode is active. Shows: <br/>• Read/write/execute access counts per address<br/>• Hotspot identification (most frequently accessed)<br/>• Access type breakdown (code vs data)<br/>If `reset` is specified, clears all accumulated statistics. Requires `debugmode on` to collect data. |
| `calltrace [depth]` | | `[max-entries]` | Display execution call trace history (CALL/RET tracking). Shows:<br/>• Call stack with return addresses<br/>• Function entry points<br/>• Nesting level<br/>• Symbolic names if loaded from .map file<br/>Default shows last 50 entries. Specify `depth` to override (max 1000). The trace buffer is circular and maintained during execution. |

`--cpu gs` (`--cpu ms`: the MultiSound card's General Sound) on `registers`, `memory`, `memory info` and `disasm`
reads and writes the sound card CPU (General Sound / NeoGS) instead of the machine's: its registers (the card's own
clock `card_time` for the frame time), its 64K as its four windows map them, its code from its PC with the card's
own labels (its firmware's symbols load by themselves, see 4.4). `registers pc --cpu gs`, `r a 0x10 --cpu gs`, `memory 0x4000 32 --cpu gs`,
`memory write 0x4000 01 02 --cpu gs`, `memory info --cpu gs` (the windows: ROM / RAM and page), `disasm --cpu gs`.
Edits are tool edits (recorded by a time travel session; in the recorded past they fork a branch there). A card without a CPU or an
empty slot answers that the CPU is not there. On `step [count]`, `steps <count>`, `stepover` and `stepout` it steps
the card CPU: the machine resumes until the card's step ends and pauses again; the main CPU moves on to where the
card catches up (a host port access or the frame end). The reply names the card's PC and SP and the main PC.
`selected-cpu [main|gs|ms]` sets or shows the CPU the debugger front-ends show: a card shown follows the main CPU's
steps of the paused machine, so its state is the one at the main CPU's moment. Every
plane: [the sound card CPU](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu).

`--cpu` on the rest of the debugger (debugger model Phase 3): `debug-targets` lists the CPUs (`main`, `gs`, `ms`:
there now or not, the card); `debug-snapshot --cpu gs` is the card CPU's snapshot (`cpu` stays `z80`, `debug_cpu`
names it); `memory read rom|ram <page> <offset> [len] --cpu gs` reads the card's own page (a page write is refused),
`memory fill <addr> <len> <byte> --cpu gs` fills its view; `find <pattern> --cpu gs` searches its 64K view;
`assemble <addr> <code> --write --cpu gs` writes there. `calltrace`, `pchist` and `disasm_page` are the main CPU's:
`--cpu gs` is refused. Errors end with `(code: <code>)`, the one code of every surface (`cpu_unavailable`,
`invalid_argument`, `not_supported`, ...: [protocol §4.5](../../../inprogress/2026-09-28-debugger-model/protocol.md#45-errors)).
The same on every plane: [the sound card CPU](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu).

`board [list]`, `board <id> [values]` and `board <id> <action> [arg]` read the device boards: a device's hardware as
groups of named controls with their values (the GS slot's card publishes `gs`, or on NeoGS `neogs`, `neogs_dma`,
`neogs_sd`, `neogs_mp3`, `neogs_flash`). `board neogs_sd insert <image or folder>` and `board neogs_sd eject` go to the
media manager's slot `sd.ngs`, `board neogs_flash save` saves the flash. Every plane: WebAPI `GET /debug/boards`,
`GET /debug/boards/{id}` (`?values=1`), `POST /debug/boards/{id}/actions/{action}`; MCP `inspect_state` aspects
`boards` / `board.<id>` and `emulator_manage` `board_action`; Lua and Python `boards()`, `board(id)`,
`board_action(id, action, arg)` ([gs-debugger design §6.5](../../../inprogress/2026-09-27-gs-debugger/design.md#65-device-boards-n4-n8)).
After the hand-written boards (`source` `device`) every available device report of `state devices` follows as a board
of its own (`source` `catalog`, id = the catalog id: `board screen`, `board fdc`, `board next-regs`), converted by one
generic converter with no per-device code: scalars as controls by type, nested objects and array elements as groups,
long arrays capped and the rest named in a "not shown" group; the `gs`, `gs-stats` and `ms-gs-stats` reports are
covered by the hand-written boards and not repeated ([debug plugins, as built](../../../inprogress/2026-09-28-debugger-model/debug-plugins.md#as-built-2026-11-28)).

`gs stats [section] [--since <id>] [--fresh] [--cpu gs|ms]` reads the GS slot's statistics (`--cpu ms`: the
ZX-MultiSound's General Sound, published at that card's frame ends): what the fitted card did, one block for
every card - `card` (resets), `mailbox` (both sides: host commands, data and status polls, the card's reads and acks,
overwrites), `interrupts`, `cpu`, `audio`; on NeoGS also `dma` (transactions per module), `spi`, `sd` (commands by
index, errors), `mp3`, `flash`; `rates` per second over the last 50 frames and `errors` with their total. A running
machine answers from the next frame end (a read keeps the block published for 2 s). `gs stats reset` stores a
baseline and prints its id; `--since <id>` reads the counters since then (the machine keeps counting). Every plane:
WebAPI `GET /state/audio/gs/stats[/{section}]?since=&fresh=1&cpu=ms`, `POST /control/audio/gs` `reset_counters`
(`cpu`); MCP `inspect_state` aspect `audio_gs_stats[.<section>]` (`gs_stats_since`, `gs_stats_fresh`, `gs_cpu`) and
`emulator_manage` `gs_reset_counters`; Lua `gs_stats(section, since, cpu)`, `gs_reset_counters(cpu)`, Python
`gs_stats(section, since, cpu)`, `gs_reset_counters(cpu)`; the debugger's board
`gs_stats` ([neogs-automation-design §10](../../../inprogress/2026-09-19-general-sound/neogs-automation-design.md#10-as-built-2026-11-17)).

`gs firmware [object] [--profile <id>] [--cpu gs|ms]` reads the card's firmware objects through its profile (`--cpu
ms`: the ZX-MultiSound's General Sound; on the lightweight player the window variables its interpreter mirrors, with
`source: mirror`): instances (a struct at
a symbol or address, bound to a physical page, mapped or not) as rows of fields, variables (in memory, in a register
while the card PC is in a range, in an instruction's operand) and the fixed-window variables of the built-in tables.
It also gives the command `dispatch` (each command's handler as the card holds it, the baseline as the firmware
started, the patched and unknown entries; object `dispatch`) and, while the command log records, `unknown_commands`
(the commands the host sent that no profile names, with counts). Object `commands`, given only when asked, is the
profile's command set: each command's name, pre / post byte counts (post -1: variable), its parameters with name and
kind (pre first), the reply bytes and their meaning, documented, note and transfer; the debuggers' GS send tab picks
from it and sends with `gs send`. Without `--profile` it decodes by the profile of the code running on the card (an
upload started by `#13`), else the ROM's. Command log entries carry `card_pc` (the handler from the table) and
`card_label`.
The classic ROMs' profiles (v1.04, v1.05a, v1.05b) have the firmware's tables as instances: `moduleChannels` and
`fxChannels` (8 channel records each: status, position, end, loop, period, frequency, volume, note, priority),
`fx` and `fxHigh` (the effect headers of handles 1-32 and 33-60, as many rows as effects are loaded) and
`moduleSamples` (31 rows once a module is loaded; addresses as page and 16-bit address). The firmware parses a module
at the start of its RAM, so a host loads it before any effect. NeoGS and the lightweight player have none.
`gs firmware profiles` lists the profiles known: the built-in v1.04 / v1.05a / v1.05b and the JSON files of
`<symbols>/gs/profiles/`. Every plane: WebAPI `GET /state/audio/gs/firmware?profile=&object=&cpu=` and
`GET /state/audio/gs/firmware/profiles`; MCP `inspect_state` aspects `audio_gs_firmware[.<object>]`
(`gs_firmware_profile`, `gs_cpu`) and `audio_gs_firmware_profiles`; Lua and Python `gs_firmware(object, profile, cpu)`,
`gs_firmware_profiles()` ([gs-debugger design §8A.9](../../../inprogress/2026-09-27-gs-debugger/design.md#8a9-firmware-metadata-m1-m12)).

`gs zxdma [last] [--since <seq>]` reads the NeoGS ZX-DMA trace: the bytes the Spectrum read from or wrote to the card's
RAM through the ZX-DMA window, a row a byte, oldest first - `seq` (the GS port trace history's number of the event),
`frame` and `host_t` (the host frame and its T-state at the access end, after the wait), `card_time` (card CPU cycles),
`direction` (`read` / `write`), `card_address`, `page` (address >> 14), `value`, `wait` (the /WAIT T-states the module
put on the access, capped at 255), `host_pc`, `dropped` (the pending byte an access of the other direction dropped:
its own direction, address and value). The report also gives `capturing`, `armed`, `total_bytes_kept`, `evicted`,
`last_seq`, `restarted` and the module's `counters` (`bytes_read`, `bytes_written`, `bytes_dropped`, `wait_t_states`)
and `text`. It records only while the GS port trace captures (`gsporttrace start`, `POST /control/audio/gs/porttrace`
`{action: start}`) into a ring of its own (65,536 bytes; the port trace's DAC fetches do not evict them; a full ring evicts its oldest, the text says so). `last`: the newest N
(default 256, 0: every one kept); `--since`: the rows after that seq (a poller passes the `last_seq` it got; a seq past
the history's is a new session, read from the start with `restarted`). Not available without a NeoGS. Every plane:
WebAPI `GET /state/audio/gs/zxdma?last=&since=` (and its WebSocket `call`); MCP `inspect_state` aspect
`audio_gs_zxdma` (`gs_zxdma_last`, `gs_zxdma_since`); Lua and Python `gs_zxdma(last, since)`; the device catalog's
`gs-zxdma` ([neogs-zxdma-design §6.4](../../../inprogress/2026-09-19-general-sound/neogs-zxdma-design.md)).

`gs profile [start|stop|clear] [--cpu gs|ms] [--routines N] [--activity N]` drives and reads the card CPU's profiler
(classic GS, the ZX-MultiSound's GS, NeoGS; the lightweight player has no CPU: "not available"). Off by default;
`start` clears and switches it on from the card's next run, `stop` keeps the data, `clear` zeroes them. All figures
are card CPU cycles (NeoGS by its clock at the time):
- `isr.last_frame` / `isr.since_start`: `count`, `min`, `avg`, `max` of the ISR length (from the INT acknowledge's
  start to the boundary after the instruction that popped its return address, nested interrupts included),
  `used_pct` / `headroom_pct` of `period_cycles` (320 on the classic GS, the NeoGS timer's period), `overruns` (an ISR
  that ended after its period's end), `latency_avg` / `latency_max` (the period start to the acknowledge), `nmis`,
  `lost` (requests merged into a pending one).
- `commands[]`: per host command code `count`, `avg`, `min`, `max`, `total` of the card's busy cycles on it (from its
  read of the command, COMRG, and from each data byte it takes, DATRG, to its next status poll, FLAGS: the firmware
  back in a wait loop; interrupt time apart; summed until the next command), with `name` / `handler` from the
  firmware profile; `current_command` the one still running.
- `routines[]`: the top N by inclusive cycles (`address`, `page_kind`, `page`, `label` from the card CPU's symbols,
  `calls`, `interrupts`, `inclusive`, `exclusive`, `avg`, `min`, `max`, `inclusive_pct`). A routine starts at a taken
  CALL / RST, an accepted interrupt starts its handler's frame; a frame ends when SP goes above its return address's
  slot. Interrupt time never counts in a routine's time; the handler is its own root.
- `activity[]`: per host frame (up to 256) `cycles`, `isr_pct`, `idle_pct` (the idle poll loop the runner slept
  through), `halt_pct`, `busy_pct`, `commands`, `interrupts`, `overruns`, `lost`, `isr_max`.
- `stack_overflows`, `routines_dropped`, `resyncs` (the stack dropped after a time jump: TTD seek, a run not
  profiled).

`gs events [--cpu gs|ms] [--first N] [--count N] [--rows N]` maps the last complete host frame per card interrupt
period: `rows[]` {`period`, `start` (cycles from the frame's start), `isr[]` {`accept`, `end`, `length`, `entry`, `nmi`}
(cycles from the period's start; `end` null: still running at the frame's end), `events[]` `[cycle, kind, value,
detail]`} with kinds `host_data_write`, `host_data_read`, `host_command`, `host_status`, `host_control`, `dac` (detail:
the channel), `page` (detail: the port), `volume` (detail: the channel), `zxdma_read`, `zxdma_write`; `totals` per
kind. The ISR bars come from the profiler, the dots from the GS port trace (`gsporttrace start`). Every plane: WebAPI
`GET /state/audio/gs/profile?cpu=&routines=&activity=`, `GET /state/audio/gs/events?cpu=&first=&count=&rows=` (and
their WebSocket `call`), `POST /control/audio/gs` `{action: profile_start | profile_stop | profile_clear, cpu}`; MCP
`inspect_state` aspects `audio_gs_profile` (`gs_cpu`, `gs_profile_routines`) and `audio_gs_events` (`gs_cpu`,
`gs_events_first`, `gs_events_count`), `emulator_manage` `gs_profile_start` / `gs_profile_stop` / `gs_profile_clear`
(`gs_cpu`); Lua and Python `gs_profile(cpu, routines, activity)`, `gs_profile_control(action, cpu)`,
`gs_events(cpu, first, count, rows)`; the device catalog's `gs-profile`, `gs-events`, `ms-gs-profile`, `ms-gs-events`
([gs-debugger design §8A.3](../../../inprogress/2026-09-27-gs-debugger/design.md)). The cost: while it is on the card
runs its record loop (a call per instruction, about the execution history's price); off, one test per card run.

`gs analysis [status|on|off|reset|release] [--cpu gs|ms] [--decay N]`, `gs coverage ...` and `gs heatmap ...` are the
card CPU analysis of the GS slot's card (`--cpu gs`, the default) or the ZX-MultiSound's GS (`--cpu ms`): classic GS,
the MultiSound's GS and NeoGS; the lightweight GS has no card CPU ("not available"). It is off by default and costs the
card CPU nothing while off: `on` allocates the arrays (about 3 MB on a 512 KB NeoGS) and the card installs its marking
bus callbacks at its next run; `off` stops marking and keeps the data; `reset` clears it; `release` frees it; `--decay`
sets the heat lost per frame (0-255, default 8).

- `gs coverage [--space rom|ram] [--page N] [--ranges N] [--raw]`: the code / data log, a flag byte per physical byte of
  the ROM (the flash on NeoGS) and of each 16 KB RAM page, OR-merged over every session since `on` or `reset`: exec 1
  (an instruction start), operand 2, read 4, write 8 (the CPU, or a DMA master writing RAM), jump 16 (a jump or
  interrupt target), sub 32 (a CALL / RST target), dac 64 (read by the DAC fetch, #6000-#7FFF), written 128 (RAM
  written since the last card reset). Per space the totals and the pages with a mark (counts, code / data / DAC ranges as
  page offsets); `--page` one page with its CALL / RST entries (`--raw`: its 16,384 flags as base64). Then the command
  handlers of the firmware profile's dispatch table that ran (`handlers.executed` / `not_executed`), and the reads of
  RAM never written since the card reset (`never_written.rows`: address, page, offset, PC, frame, read or fetch; 1,024
  kept, `dropped` counts the rest; each byte once per card reset).
- `gs heatmap [--channels <list>] [--recent <list>] [--frames N] [--cells N] [--format none|hex|base64]`: the card RAM in
  cells (16 bytes up to 1 MB, at most 65,536 cells), a heat byte per cell and channel - `fetch`, `read`, `write` (the
  card CPU), `dac`, `sd_dma` (NeoGS SD writes and MP3 reads), `zx_dma` (the host through the NeoGS ZX-DMA window). An
  access adds 32 (saturating at 255), each host frame takes the decay off. `recent`: the RAM ranges a channel touched in
  the last N frames (default `dac`, 50 frames: the samples playing), trimmed to the bytes the code / data log marks. The
  grid (`data` base64, or `rows` hex) is merged by maximum to at most `--cells` cells; the CLI text gives the counts and
  the ranges (`--format hex` adds the rows).

Every plane: WebAPI `GET /state/audio/gs/analysis|coverage|heatmap` (the options as query parameters) and
`POST /control/audio/gs/analysis {action, cpu, decay}` (and their WebSocket `call`); MCP tool `gs_analysis`
(`action` status / on / off / reset / release / coverage / heatmap, the same options); Lua `gs_analysis(action,
{cpu, decay})`, `gs_coverage({...})`, `gs_heatmap({...})`; Python `gs_analysis(action, cpu, decay)`,
`gs_coverage(cpu, space, page, ranges, raw)`, `gs_heatmap(cpu, channels, recent, frames, cells, format)`; the device
catalog's `gs-coverage`, `gs-heatmap`, `ms-gs-coverage`, `ms-gs-heatmap`
([gs-debugger TODO P5.6](../../../inprogress/2026-09-27-gs-debugger/TODO.md)).

#### 3.1 Memory Commands

The `memory` command provides unified access to emulator memory with two addressing modes:
- **Z80 Address Space**: Virtual 64KB through current bank configuration
- **Physical Pages**: Direct access to RAM/ROM/Cache/Misc pages

##### Memory Command Summary

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `memory read <addr> [len]` | Z80 address | Read from Z80 virtual address space |
| `memory write <addr> <bytes...>` | Z80 address + data | Write to Z80 virtual address space |
| `memory read <type> <page> <offset> [len]` | type + page + offset | Read from physical page |
| `memory write <type> <page> <offset> <bytes...>` | type + page + offset + data | Write to physical page |
| `memory dump <type> <page>` | type + page | Dump entire 16KB page to stdout |
| `memory save bank <N> <file>` | bank 0-3 + file | Save Z80 bank (16KB) to file |
| `memory save <type> <page> <file>` | type + page + file | Save physical page (16KB) to file |
| `memory save <space>:<addr>:<len> <file>` | window + file | Save any window (`cpu:0x8000:256`, `ram5:0x1800:768`, `ram:0x14000:4096`; at most 65536 bytes) to file |
| `memory load bank <N> <file>` | bank 0-3 + file | Load file into Z80 bank |
| `memory load <type> <page> <file> [--force]` | type + page + file | Load file into physical page |
| `memory fill <type> <page> <offset> <len> <byte>` | type + page + offset + fill params | Fill region with byte |
| `memory info` | | Show memory configuration |
| `find <pattern>` | Z80 pattern search | Search the Z80 address space for a byte pattern (see below) |
| `out <port> <value>` | port write | A debugger's port write through the machine's decoder, like a CPU OUT (the WebAPI `POST /ports/out`): `out #13AF #20` maps RAM page #20 into window 3 on TS-Conf; no breakpoints, no device waits, a TTD tool edit; prints `Port #13AF <- #20 (paused)` |
| `pchist [depth]`, `pchist on\|off` | PC history | The newest instructions with their window's page, newest first (the WebAPI `GET /debug/pchist`); the first read starts recording; `debug-snapshot --pchist N` |
| `timeline [gs\|ms] [span=T] [recent=N] [json]`, `timeline on [lease_ms]\|off` | twin timeline | The GS debugger's twin timeline ([gs-debugger design §5.4](../../../inprogress/2026-09-27-gs-debugger/design.md#54-instruction-progress-for-the-main-cpu)): the main CPU and a sound card's CPU on one clock. Paused: NOW (main T minus the gap to the card), each lane's recent blocks with their measured widths (`at` and `duration_t` in main T, a card's `duration_units` in its own units), the next instruction of each lane, markers (breakpoints, host port accesses, INT / NMI, the NeoGS clock change); running: the density per frame (the main lane's GS port accesses, the card's steps / idle / interrupts). The WebAPI `GET /debug/timeline` (`POST /debug/timeline/arm`), Lua / Python `timeline()` / `timeline_arm()`, MCP `inspect_state` aspect `timeline`, snapshot `pause.timeline`, WebSocket topic `debug.timeline`. Zero cost off: the first read takes a lease (CLI / scripts until `off`, REST / MCP 30 s renewed by each read) that arms the histories it reads |
| `debug-wait [since] [--timeout ms]` | long-poll | Block until the debugger snapshot's `seq` moves past `since` (default: the current one) or the timeout passes (the WebAPI `GET /debug/wait`) |
| `debug-snapshot [--disasm N] [--stack N] [--memory space:addr:len]...` | debugger snapshot | Registers, pages, time, code from PC, stack and memory windows read at one moment (the WebAPI `GET /debug/snapshot`) |

**Page Types**: `ram` | `rom` | `cache` | `misc`

**Address Formats**: All commands support multiple formats:
- `0x8000` (C-style hex), `$8000` (assembly), `#8000` (ZX Spectrum), `32768` (decimal)

##### Z80 Address Space Commands

**`memory read <addr> [len]`** (aliases: `mem`, `m`)

Read from Z80 virtual 64KB address space using current bank configuration.

```bash
> memory read 0x5C00
5C00: 00 00 C3 CB 11 FF 00 00 | ........
5C10: F7 C9 FE 06 38 11 A9 6F | ....8..o

> memory read 0x5C00 32
> m $8000 16
```

**`memory write <addr> <bytes...>`**

Write to Z80 virtual address space. ROM writes are silently ignored (hardware behavior).

```bash
> memory write 0x5000 FF 00 C3
Wrote 3 bytes at 0x5000
```

##### Physical Page Commands

**`memory read <type> <page> <offset> [len]`**

Read from physical memory page, bypassing Z80 bank configuration.

| Type | Pages | Size | Description |
| :--- | :--- | :--- | :--- |
| `ram` | 0-255 | 4MB max | Main RAM (model-dependent: 48K=3, 128K=8, Pentagon=16) |
| `rom` | 0-3 | 64KB | ROM: 0=48K, 1=128K, 2=TR-DOS, 3=System |
| `cache` | 0-15 | 256KB | Cache RAM (ZX-Evo/TSConf only) |
| `misc` | 0-15 | 256KB | Misc pages (ZX-Evo/TSConf only) |

```bash
> memory read ram 5 0 256      # Read 256 bytes from RAM page 5
> memory read rom 2 0 16       # Read TR-DOS ROM signature
```

**`memory write <type> <page> <offset> <bytes...> [--force]`**

Write to physical memory page. ROM writes require `--force` flag.

```bash
> memory write ram 5 0x1800 07 07 07    # Write to screen attributes
> memory write rom 0 0x0000 F3 --force  # Patch ROM (requires --force)
```

**`memory dump <type> <page>`**

Dump entire 16KB page as hex.

```bash
> memory dump ram 5 > screen.hex
```

**`memory save bank <N> <file>`** / **`memory save <type> <page> <file>`**

Save memory to binary file.

```bash
> memory save bank 0 bank0.bin        # Save Z80 bank 0 (current mapping)
> memory save ram 5 screen.bin        # Save RAM page 5
> memory save rom 2 trdos.bin         # Save TR-DOS ROM
> memory save cpu:0:65536 all.bin     # The whole CPU view as the CPU sees it now
> memory save ram5:0x1800:768 attr.bin  # A window of a page, mapped or not
```

**`memory load bank <N> <file>`** / **`memory load <type> <page> <file> [--force]`**

Load binary file into memory.

```bash
> memory load bank 2 code.bin              # Load into Z80 bank 2
> memory load ram 5 screen.bin             # Load into RAM page 5
> memory load rom 0 custom.bin --force     # Load into ROM (requires --force)
```

**`memory fill <type> <page> <offset> <len> <byte>`**

Fill region with byte value.

```bash
> memory fill ram 5 0x1800 768 0x38
Filled 768 bytes with 0x38 in RAM page 5 at offset 0x1800
```

**`find <pattern>`**

Search memory for a byte pattern. The pattern is hex bytes, spaced or not:
`find AF 3C`, `find AF3C`; `??` matches any byte and `A?` / `?5` any value of the
wildcard nibble (`find CD ?? 00`). At most 64 bytes. The same search answers the
WebAPI `POST /memory/find`, Lua / Python `mem_find` and MCP `find_bytes`.

| Flag | Default | Description |
| :--- | :--- | :--- |
| `--space <s>` | `cpu` | `cpu`: what the CPU sees now (0x0000-0xFFFF); `ram`: every RAM page, matches as page + offset; a page `ram5` / `rom2` / `cache0`: its offsets 0x0000-0x3FFF, mapped or not; or a device memory region by name or alias (`vram`, `neogs.ram`, `tsconf.cram` ...; `memory regions`), matches as region + offset |
| `--mask <hex>` | none | As long as the pattern: 1 bits must match (replaces the wildcards) |
| `--from <addr>` | start of the space | Search range start (`ram`: a linear offset over all pages) |
| `--to <addr>` | end of the space | Search range end, inclusive |
| `--align <1\|2>` | 1 | Require matches at 1- or 2-byte alignment |
| `--max <N>` | 64 | Maximum number of matches |

Each match prints its address (`ram5:$1234` for a page) and the bytes around
it: 4 before, the match in brackets, 4 after.

**`memory info`**

Show memory configuration for current model.

```bash
> memory info
Memory Configuration (Pentagon 128):
  RAM:   pages 0-15 (256KB)
  ROM:   pages 0-3  (64KB)
  Cache: not available
  Misc:  not available

Current Z80 Bank Mapping:
  Bank 0 (0x0000-0x3FFF): ROM page 0 (48K BASIC)
  Bank 1 (0x4000-0x7FFF): RAM page 5 (contended)
  Bank 2 (0x8000-0xBFFF): RAM page 2
  Bank 3 (0xC000-0xFFFF): RAM page 0
```

##### Implementation Details

**Z80 Address Commands**:
- Uses `Memory::DirectReadFromZ80Memory()` / `Memory::DirectWriteToZ80Memory()`
- Respects current bank configuration (ROM/RAM page switches)
- Output format: 16 bytes per line with hex + ASCII

**Physical Page Commands**:
- RAM: `Memory::RAMPageAddress(page) + offset`
- ROM: `Memory::ROMPageHostAddress(page) + offset`
- ROM writes modify in-memory buffer only (not ROM file on disk)
- Changes persist until emulator reset or ROM reload

**File Operations**:
- Binary format (raw bytes, no headers)
- File size validated (max 16KB per page)
- Files smaller than 16KB load from offset 0, remaining bytes unchanged

**Tips**:
- Use `memory info` to see current bank configuration before reading/writing
- Use physical page access to manipulate memory not currently mapped to Z80 address space
- Use `memory save`/`memory load` for memory snapshot comparison during debugging

**Implementation Details (Other Commands)**:

**`registers`**:
- Reads CPU state via `Z80::GetState()`
- Formats output with register names aligned for readability
- Flags are shown as individual bits with mnemonics
- Example output:
  ```
  Main:  AF=0x44C4 BC=0x3F00 DE=0x0000 HL=0x5C00
  Alt:   AF'=0x0044 BC'=0x174B DE'=0x369B HL'=0x107F
  Index: IX=0x03D4 IY=0x5C3A
  Stack: SP=0xFF24  PC=0x0605
  Int:   I=0x3F R=0x1B IFF1=1 IFF2=1 IM=1
  Flags: SZ-H-PNC [S=0 Z=1 H=0 P=1 N=0 C=0]
  ```

**`debugmode`**:
- Implemented via `MemoryAccessTracker` component
- When enabled, intercepts all `Memory::Read()`, `Memory::Write()`, `Z80::Execute()` calls
- Maintains per-address access counters in hash table
- Memory overhead: ~2-4 MB for full 64KB tracking
- Performance overhead: ~50% slower (depends on tracking granularity)
- Useful for:
  - Finding code entry points
  - Identifying self-modifying code
  - Locating data structures
  - Understanding memory access patterns

**`memcounters`**:
- Only works when `debugmode on`
- Statistics include:
  - Total reads/writes/executes
  - Per-address frequency counts
  - Access type classification
  - Temporal access patterns
- Output sorted by access frequency (hottest addresses first)
- `reset` clears counters but keeps debug mode active

**`calltrace`**:
- Implemented via `CallTraceManager`
- Automatically tracks all `CALL`, `RST`, `RET`, `RETI`, `RETN` instructions
- Maintains circular buffer (default 10,000 entries)
- Shows call stack depth and relationships
- Can load symbolic names from `.map` files (Pasmo, TASM, Z80ASM format)
- Example output:
  ```
  Depth  PC      Target   Type    Symbol
  -----  ------  ------   -----   ------
  0      0x0605  0x09C0   CALL    cls_screen
  1      0x09C0  0x0E9B   CALL    fill_attr
  1      0x0E9E  ----     RET
  0      0x0608  ----     RET
  ```

**General Tips**:
- Use `registers` after each `step` to see instruction effects
- Enable `debugmode` only for short debugging sessions
- Use `calltrace` to understand program flow without stepping through each instruction
- Combine `memory` with breakpoints to watch memory regions change

#### 3.2 Screen State & Frame Cost

Analysis commands for the video subsystem state — raster position, screen
content digests, and per-frame cost accounting. Available on all automation
interfaces (CLI, WebAPI, Lua, Python).

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `beam` | | Show the current raster position: frame, scanline, t-state within the frame, and the beam zone (`vsync`, `vblank`, `top_border`, `screen`, `bottom_border`, plus `hblank`/`left_border`/`paper`/`right_border` within the active area). Computed from the same raster descriptors the renderer uses. |
| `digest <start> <end>` | `<from> <to>` | Compute a stable 64-bit digest over a Z80 address range (typically the screen bitmap `0x4000-0x57FF` and attributes `0x5800-0x5AFF`). The border color is folded into the digest unless `--no-border` is passed. `digest --banks p1,p2` digests physical RAM pages instead of a Z80 range. `digest --active` (P1-3) hashes the RAM pages the **current video mode actually displays** (on the Sprinter, default and active both hash its 256 KB video RAM with the mode page, HOLD and frame height: `Mode: ..., surface: vram`) — ATM hardware modes follow the 7FFD-selected bit-plane pair `{videoPage-4, videoPage}`, ZX modes keep pages 5/7 — instead of the model-dependent defaults, and the answer reports the derived `active_surface` (video mode + pages); flipping FF77 between ZX and 16c surfaces flips the digest even with constant underlying pages. Explicit range/banks still override. Prints the digest, covered byte count, and whether it changed since the previous call — a cheap way to detect "did the screen change" in scripts. |
| `ports` | | Static port map with live routing flags (P1-5 + P1-2 tagged registry): one row per decoded port family — address, mask, match, device, the gating condition that flips the row on/off, the semantic **Tags** (keyboard, memory, rom, screen, storage, mouse, joystick, system, sound members like `sound_ay`/`sound_covox`/`sound_sounddrive`) and the **Latch** live-value binding (`p7FFD`, `p1FFD`, `pDFFD`, `pEFF7`, `pFE` = the ULA port, …) — derived from the machine's port decoder, then a **Latches** section with each latch's value now and its fields decoded (`pFE 0x07  border 7, mic 0, ear 0`), plus the live state right now: TR-DOS active, Kempston mouse routing (`decoded` / `shadowed` with the reason), Scorpion Shadow Monitor latch. The entry point for "which device answers this port on this machine?" triage. Same source as the WebAPI `GET /ports` / Lua & Python `ports_map()` / MCP `inspect_state` aspect `ports`. |
| `paging` | | Tagged paging latches + bank table (P1-2 design): shows all Memory-tagged latch rows (port, value, decoded bits) from the machine's port decoder and the current 4-bank mapping (type RAM/ROM, page, ROM name/role/signature when applicable), plus `paging_locked` and `trdos_active` flags. The entry point for "what is the paging state?" triage. Same source as the WebAPI `GET /state/paging` / Lua & Python `paging_state()` / MCP `inspect_state` aspect `paging`. |
| `frame_cost` | | Show per-frame cost accounting: t-states spent halted vs running in the last frame and cumulatively, effective CPU frequency (frame budget × frequency multiplier), and the number of frames in the sample. Use it to quantify HALT-heavy main loops. |

#### 3.3 Device State Reports (AY / SSG, TurboSound FM, Beta Disk FDC)

Ground rule (2026-09-13): **every device state that is useful for analysis is
reachable from every automation interface** — WebAPI, Python, Lua, CLI and
MCP — and all of them return the same report. The core builds each report
once (`core/src/emulator/state/devicestate.h`, a small dependency-free tree);
each interface only converts it (JSON / dict / table / text). Adding a report
to the core makes it available everywhere; interfaces never re-implement it.

**The device catalog** (`core/src/emulator/state/devicecatalog.h`) says which of these reports a machine has: it
builds every report of its table and lists the ones whose `available` is true, in a fixed order, each with `id`,
`title`, a one-line `summary` taken from the report (`description`, else `model` / `controller` / `type` / `card` /
`name`), and the name every plane gives it: `route` (REST, under `/api/v1/emulator/{id}/`), `cli`, `script` (Lua and
Python) and `mcp` (the `inspect_state` aspect). A front end (a debugger's device view, a companion) lists the machine's
devices from it instead of knowing the routes and probing them. A Pentagon with TSFM and no General Sound card lists
`execution`, `screen`, `contention`, `slots`, `ay` (`TurboSound FM (2 x YM2203, SSG halves)`), `fm`, `fdc`, ...; the
same machine with a NeoGS adds `gs`. The `all` form lists every report of the table, an absent one with `available`
false and why (`description`: the report's own reason, such as `General Sound card not fitted (plug one: ...)`, or
`not on this machine` - an AY report without a chip). The set changes only with the machine's devices: a slot change makes a new
emulator instance, which the WebSocket `instances` topic announces, so the catalog has no topic of its own.

| Report | CLI | WebAPI | Lua | Python | MCP `inspect_state` aspect |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Device catalog: the reports this machine has, with id, title, summary and each plane's name (WebSocket: a `call` of the route) | `state devices [all]` (`--json`) | `GET /state/devices[?all=1]` | `devices_state([all])` | `devices_state(all=False)` | `devices` (the present ones) |
| AY / SSG overview (chip count, slot device, `psg_clock_hz` = the AY clock now, 1500000 on a Profi in hi-res, `active_chip`, each chip's `latched_register`) | `state audio ay` | `GET /state/audio/ay` | `audio_ay_state()` | `audio_ay_state()` | `audio_ay` (overview + every chip) |
| AY / SSG chip N (registers decoded, `latched_register`, `selected`) | `state audio ay N` | `GET /state/audio/ay/N` | `audio_ay_state(N)` | `audio_ay_state(N)` | `audio_ay` |
| TurboSound FM overview | `state audio fm` | `GET /state/audio/fm` | `audio_fm_state()` | `audio_fm_state()` | `audio_fm` (overview + both chips) |
| TurboSound FM chip N (0/1) | `state audio fm N` | `GET /state/audio/fm/N` | `audio_fm_state(N)` | `audio_fm_state(N)` | `audio_fm` |
| General Sound / NeoGS | `state audio gs` | `GET /state/audio/gs` (`?ram=1`: #4000-#7FFF window) | `gs_state()` | `gs_state()` | `audio_gs` |
| Covox / SoundDrive | `state audio covox` | `GET /state/audio/covox` | `audio_covox_state()` | `audio_covox_state()` | `audio_covox` |
| `state audio moonsound` | | `[fm\|pcm]` | Show the MoonSound card (ZXM-MoonSound, YMF278B OPL4) - the same reports as WebAPI `/state/audio/moonsound[/fm\|/pcm]`, Lua/Python `audio_moonsound_state()` and MCP `audio_moonsound` / `audio_opl4_fm` / `audio_opl4_pcm`. A snapshot as of the chip's last guest access or frame run (reading never advances the chip):<br/>• Overview: NEW / NEW2, status, the guest address latches, block mix #F8 (FM) / #F9 (PCM) per side (level, dB, muted), wave memory (ROM size and loaded bytes, SRAM size, dirty pages), keyed FM channels and PCM slots<br/>• `fm`: timers 1/2 (count, load, enabled, masked, flag), 4-op connections, rhythm, tremolo depth (dB), vibrato depth (cents), note select; 18 channels (bank, F-number, block, Hz, key-on, feedback, connection, output route, 4-op role and algorithm `fm` / `additive` / `fm_fm` / `am_fm` / `fm_am` / `am_am`, rhythm part, sounding, render peak) each with `operators[2]`: slot, register offset, MULT and multiplier, KSR, tremolo, vibrato, sustaining (EGT), KSL and dB/octave, TL and `total_level_db`, AR, DR, SL and `sustain_level_db`, RR, waveform and its name, key-on, live `envelope` (phase attack / decay / sustain / release / off, attenuation index and its maximum), sounding; both register banks as hex<br/>• `pcm`: wave enable, memory address, 24 slots (wave, octave, F-number, playback rate, key-on, total level and `total_level_db`, level direct, pan and `pan_attenuation` left/right dB (null = off), damp, sample width, start / loop / end, position, current `sample_address` and `memory` rom / ram, envelope phase / attenuation / rates / D1L and dB, LFO and `lfo_hz`, LFO active, vibrato / AM depth, sounding, render peak), register file as hex | ✅ Implemented |
| MoonSound overview | `state audio moonsound` | `GET /state/audio/moonsound` | `audio_moonsound_state()` | `audio_moonsound_state()` | `audio_moonsound` |
| MoonSound FM / PCM half | `state audio moonsound fm\|pcm` | `GET /state/audio/moonsound/fm\|pcm` | `audio_moonsound_state("fm"\|"pcm")` | `audio_moonsound_state(part="fm"\|"pcm")` | `audio_opl4_fm`, `audio_opl4_pcm` |
| ZX-MultiSound card (slot and options - DIP functions, `gsRam`, `ctrlMask` with the note on the unofficial `classic` mask -, fit, the built-ins its slot shadows, CPLD latches, the YM2203 pair: each chip's SSG half as the AY chip report and FM half as the TurboSound FM chip report, SAA1099 registers / voices / envelopes, the General Sound report under `gs` with the `state audio gs` fields plus the card firmware state (`firmware_ready`, `cpu_steps`, `dac_fetches`), the four DACs, a MIDI summary; the GS's card panes are the catalog's `ms-gs-commands` (history `<slot>.gs.commands`), `ms-gs-firmware` and `ms-gs-stats` (`gs firmware --cpu ms`, `gs stats --cpu ms`)) | `multisound` (`--full`, `--json`) | `GET /state/audio/multisound` | `multisound_state()` | `multisound_state()` | `audio_multisound` |
| MIDI line and SAM2695 synthesizer (the YM pin, level, edges; bank; 16 parts: program, preset name, volume, pan, expression, pitch bend, voices, the notes sounding; polyphony, effects, UART / parser counters) | `midi` (`--json`) | `GET /state/audio/midi` | `midi_state()` | `midi_state()` | `audio_midi` |
| MIDI panic: every voice stops (All Sound Off on all 16 parts; programs, controllers and the MIDI stream in progress stay), applied at the next instruction boundary as a TTD live input (journaled, replayed) | `midi panic` | `POST /control/audio/midi {"action": "panic"}` | `midi_panic()` -> `ok, message` | `midi_panic()` -> `{ok, message}` | `invoke_api` |
| Disk controller: Beta Disk WD1793, the +3's uPD765A, or the Pentagon 2.666 LE's RAM-disk Beta Disk emulator (no floppy controller on that board: registers, status, `phase`, `system_register`, head, `ram_disk` pages, drive A) | `state fdc` | `GET /state/fdc` | `fdc_state()` | `fdc_state()` | `fdc` |
| IDE board (disks, CD-ROM) | `state ide` | `GET /state/ide` | `ide_state()` | `ide_state()` | `ide` |
| CD audio of the ATAPI CD drives (disc and tracks, status 11h-15h, head as LBA / MSF / track / index, play range, page 0Eh volume, mixer row) | `state cdaudio` / `cdaudio` | `GET /state/cdaudio` | `cdaudio_state()` | `cdaudio_state()` | `cdaudio` |
| CD audio control: `play` (`track=N [to=M]`, `lba=X frames=N`, `msf=MM:SS:FF end=..`), `pause`, `resume`, `stop`, `volume` (`left= right= route= sotc=`), `mixer` (`volume= mute= solo=`); `drive` = `ide0.slave` / unit / first CD drive. One source: `CdAudioControl` | `cdaudio <verb> [drive] k=v ..` | `POST /cdaudio/{verb}` | `cdaudio(verb, drive, {k=v})` | `cdaudio(verb, drive, k=v)` | `invoke_api` POST `/cdaudio/{verb}` |
| TS-Conf machine (memory map, video, TSU, interrupts, DMA) | `state tsconf` | `GET /state/tsconf` | `tsconf_state()` | `tsconf_state()` | `tsconf` |
| TS-Conf TSU objects and palette (tile layers, 85 sprites decoded, 256 CRAM cells) | `state tsconf tsu` | `GET /state/tsconf/tsu` | `tsconf_tsu()` | `tsconf_tsu()` | `tsconf_tsu` |
| TS-Conf **VDAC4 board** (Tang FT812 core + ESP32-S3; the `TSL-VDAC4` model, [design §10.2](../../../inprogress/2026-11-15-tsconf-vdac4/design.md#102-automation-planes)): `tang` (personality ts / loading / ft / q2, armed, esp_host, ram_g_3mb, ft_cfg, `q2`: the Quake II core's frames, latched pictures, commands, words, bad words / bad_cmd, MARK, picture size; [quake2.md](../../../inprogress/2026-11-15-tsconf-vdac4/quake2.md)), `esp` (phase, ms, boots, boot_nonce, last_step, last_error, resources, clock_restarts, clock_offset_us, psram_free, `cores` held in the BL616 cache: name / size / usercode), `data` (the app's data files read from the Evo card: files app / name / size / index, open, reading, requests, repeats, failures, bytes, longest_ms; `usb`: the USB drive's reads and `usb.cache`, the app's own folder on it: open, opens, reads, read_bytes, writes, write_bytes, kept, failures, ms), `app` (running, module, name, version, command range, error, `sections`: the running app's loaded sections, ELF address / size / loaded at), `link` (pending bytes, send_blocked, bad_checksums, resyncs, dropped_frames), `packets` (count, the last 64), `audio` (input / output rate, queued, underruns, dropped, sound), `threads` (the ESP app's jobs and the FT work they hand over: esp_thread, ft_thread, ft_draw_thread, ft_draw_threads, esp_latency_ms, job / wait counts and host ms, FT ops / reads / apply and wait ms; [design §7.5](../../../inprogress/2026-11-15-tsconf-vdac4/design.md#75-quantum-model-implemented-jobs)), `log` (the last N ESP lines, default 50, at most 256). Read-only, never parks the emulation thread (polled; no topic); no board = an error with the reason (REST 409). WebSocket: a `call` of the route | `vdac4 state [log N]` / `vdac4 log [N]` | `GET /vdac4/state[?log=N]` | `vdac4_state([log])` | `vdac4_state(log=50)` | tool `vdac4_state` (`log`) |
| VDAC4 **ESP memory** (read-only, no pause; the game state a haptic probe `cpu: esp` watches, [haptics.md §5](../../../inprogress/2026-10-17-controller-manager/haptics.md#5-sources-game-events)): `size` bytes (default 16 / CLI 64, at most 4096) at a D-bus / I-bus / SRAM address, or with `app` at an address of the running app's ELF image (mapped through `app.sections`); no board, no app or unmapped = an error with the reason (REST 409 / 400). WebSocket: a `call` of the route | `vdac4 esp-memory <address> [size] [app]` | `GET /vdac4/esp/memory?address=&size=&app=1` | `vdac4_esp_memory(address [, size [, app]])` → {address, size, app, bytes, hex} | `vdac4_esp_memory(address, size=16, app=False)` → bytes | tool `vdac4_esp_memory` (`address`, `size`, `app`) |
| Sprinter Sp2000 machine (PLD with the configuration module Standard / Game and why it runs, decoder, windows, cells, clock + 21 MHz waits, frame, video summary, accelerator, sound, Z84C15 with wait generator and daisy chain, floppy latch, CMOS / IDE links, BIOS) | `state sprinter` | `GET /state/sprinter` | `sprinter_state()` | `sprinter_state()` | `sprinter` (summary: PLD, windows, accelerator, sound line) |
| Sprinter port table (map / DOS / PN5 / direction) | `state sprinter ports map=0 dos=1 rw=w` | `GET /state/sprinter/ports?map=0&dos=1&rw=w` | `sprinter_ports{map=0, dos=1, rw="w"}` | `sprinter_ports(map=0, dos=1, rw="w")` | `sprinter_ports` (current state); `invoke_api` for another map |
| ZX Spectrum Next machine / NextREG table / 8K MMU slots | `state next` / `state next regs` / `state next mmu` | `GET /state/next` / `/state/next/regs` / `/state/next/mmu` | `next_state()` / `next_regs()` / `next_mmu()` | `next_state()` / `next_regs()` / `next_mmu()` | `inspect_state` aspects `next` / `next_regs` / `next_mmu` |
| NextREG write journal: who wrote which register, when (frame, T, PC), through the NEXTREG instruction, port `#253B` or the copper (the port trace cannot see the copper; it shows the NEXTREG instruction as OUT #243B / #253B, `decode_rule` 252) | `state next journal [regs=07,02] [sources=nextreg,copper] [since=N] [from=F] [to=F] [limit=N]` | `GET /state/next/reg-journal?regs=&sources=&since=&from=&to=&limit=` | `next_reg_journal{regs=, sources=, since=, from=, to=, limit=}` | `next_reg_journal(regs=, sources=, since=, from_frame=, to_frame=, limit=)` | `inspect_state` aspect `next_reg_journal` (`nr_journal_regs`, `nr_journal_sources`, `nr_journal_since`, `nr_journal_limit`) |
| NextREG journal on / off / clear / resize (off by default; off costs one branch) | `state next journal on\|off\|clear` | `POST /next/reg-journal {enabled, clear, capacity}` | `next_reg_journal_control{enabled=, clear=, capacity=}` | `next_reg_journal_control(enabled=, clear=, capacity=)` | `invoke_api POST /next/reg-journal` |
| ZX Spectrum Next **SD cards as the program sees them**: per card `present`, `type` (`SDSC` / `SDHC`), protocol `state` (`power_on` / `idle` / `ready`), `size_bytes`, `in_transfer`, `last_command` / `last_argument`, blocks read / written; the SPI engine (`selected` line, `byte_in_flight`, `last_received`, `too_fast_accesses`); and the **SD journal**: every command (`command` CMD17 / ACMD41, `argument`, `r1` - `none` when the card ignored it, `crc_valid`) and every block `read` / `write` (`block`, `ok`) with `frame`, `t`, `pc`, `card`. Reading changes nothing | `state next sd [kinds=command,read,write] [card=0\|1] [since=N] [from=F] [to=F] [limit=N]` | `GET /state/next/sd?kinds=&card=&since=&from=&to=&limit=` | `next_sd{kinds=, card=, since=, from=, to=, limit=}` | `emu.next_sd(kinds=, card=, since=, from_frame=, to_frame=, limit=)` | `inspect_state` aspect `next_sd` (`nr_sd_kinds`, `nr_sd_card`, `nr_sd_since`, `nr_sd_limit`) |
| SD journal on / off / clear / resize (off by default; off costs one branch per SD event) | `state next sd on\|off\|clear` | `POST /next/sd-journal {enabled, clear, capacity}` | `next_sd_journal_control{enabled=, clear=, capacity=}` | `next_sd_journal_control(enabled=, clear=, capacity=)` | `invoke_api POST /next/sd-journal` |
| **Bus analyzer** (docs/inprogress/2026-10-11-bus-analyzer): every peripheral bus of the machine and its cards - `zc.spi` (TS-Conf / ZX-Evo Z-Controller: SD card, VDAC2 FT812), `next.spi`, `divmmc.spi`, `neogs.sd`, `neogs.mp3.sci`, `neogs.mp3.sdi`, IDE `ide0` / `ide1` (ATA) - with `protocol`, `label`, `byte_time_ns`, `devices[]` (`slot`, `name`, an SD card's `present` / `type` / `state` / `timing` / `seed` / blocks), `trace` (`enabled`, `size`, `capacity`, `evicted`, `rewound`, `last_seq`), `checks` (`enabled`, `findings`, `by_rule`) | `bus [list]` | `GET /bus` | `bus_list()` | `emu.bus_list()` | `bus_analyzer` action `list` |
| Bus trace: chip select / deselect, byte (`mosi`, `miso`, `read`), early access, truncated byte, SD `command` (`argument`, `r1`, `crc_valid`), block `read` / `write` (`block`, `ok`), ATA `reg_read` / `reg_write` (`register`, `value`), `ata_command` (`command`), `data` (`word`, `write`), each with `seq`, `frame`, `t`, `pc`, `source` (`cpu`, `dma`, `card_cpu`, `card_dma`), `slot`. Reading changes nothing | `bus <id> events [kinds=spi,sd,...] [slot=N] [since=N] [from=F] [to=F] [limit=N]` | `GET /bus/{bus}/events?kinds=&slot=&since=&from=&to=&limit=` | `bus_events(bus, {kinds=, slot=, since=, from=, to=, limit=})` | `emu.bus_events(bus, kinds=, slot=, since=, from_frame=, to_frame=, limit=)` | `bus_analyzer` action `events` |
| Bus checks: `early_access`, `select_mid_byte`, `deselect_mid_command`, `command_while_busy`, `command_drops_answer`, `crc_error`, `dma_collision`, ATA `ata_data_without_drq`, `ata_command_drops_data`, `ata_write_while_busy, dma_register_while_busy`, each with `severity`, `pc`, `event_seq`, `detail` (what it means on the real hardware) | `bus <id> findings [rules=] [since=N] [limit=N]` | `GET /bus/{bus}/findings?rules=&since=&limit=` | `bus_findings(bus, {rules=, since=, limit=})` | `emu.bus_findings(bus, rules=, since=, limit=)` | `bus_analyzer` action `findings` |
| Bus trace / checks on / off / clear / resize, protocol only (no single bytes, data words, status reads: a whole boot fits) (off by default; off costs one pointer test per transaction; observes only, no machine change); `all` = every bus | `bus <id\|all> on [checks\|nochecks] [protocol] [capacity=N] \| off \| clear` | `POST /bus/{bus}/trace-journal {enabled, checks, clear, capacity, protocol_only}` | `bus_control(bus, {enabled=, checks=, clear=, capacity=, protocol_only=})` | `emu.bus_control(bus, enabled=, checks=, clear=, capacity=, protocol_only=)` | `bus_analyzer` actions `enable` / `disable` / `clear` |
| SD card timing profile `ideal` / `realistic` (seeded) / `slow` (specification worst case), applied at the card's next access; a machine change | `bus <id> sd-timing [ideal\|realistic\|slow] [seed=N] [slot=N]` | `GET` / `POST /bus/{bus}/sd-timing {slot, profile, seed}` | `bus_sd_timing(bus, {profile=, seed=, slot=})` | `emu.bus_sd_timing(bus, profile=, seed=, slot=)` | `bus_analyzer` action `sd_timing` |
| Bus trace export: VCD (SPI wires synthesized at the byte time, for GTKWave / PulseView) or JSON lines | `bus <id> export <vcd\|jsonl> <file> [kinds=] [since=] ...` | `GET /bus/{bus}/export?format=vcd\|jsonl&path=&...` | `bus_export(bus, {format=, ...})` (text) | `emu.bus_export(bus, format=, kinds=, since=, limit=)` (text) | `bus_analyzer` action `export` (`path`) |
| ZX Spectrum Next **DivMMC and why it is in**: `state` (`port_enabled`, `automap_armed` = NR `#0A` bit 4, `control` = `#E3`, `conmem`, `mapram`, `bank`, `automap_latch`, `mapped`, `button_pending`, `nmi_hold`), `entries` = NR `#B8`-`#BB` decoded one by one (`address`, `enabled`, `when` `always` / `rom3_only`, `map` `instant` / `delayed`), and the **DivMMC journal**: `map_in` (fetch `address`, `entry` `rst` / `nmi` / `3dxx` / `rom3_routine`, `map`), `map_out` (`#1FF8`-`#1FFF`), `retn`, `disabled` (NR `#0A` / `#83`), `reset`, `program_start`, `port` (`#E3` write), `mapram_clear`, `button`, and **`esx_call`** for an entry at `#0008`: `call` (the byte after the RST), `name` (`F_OPEN`, `F_READ` ... from the firmware's `esxapi.def`), `return_address`, `basic_rom` (true: RST 8 is a BASIC error report, the byte an error code), `af` / `bc` / `de` / `hl`; each with `frame`, `t`, `pc`. Reading changes nothing | `state next divmmc [kinds=map_in,esx_call] [since=N] [from=F] [to=F] [limit=N]` | `GET /state/next/divmmc?kinds=&since=&from=&to=&limit=` | `next_divmmc{kinds=, since=, from=, to=, limit=}` | `emu.next_divmmc(kinds=, since=, from_frame=, to_frame=, limit=)` | `inspect_state` aspect `next_divmmc` (`nr_dm_kinds`, `nr_dm_since`, `nr_dm_limit`) |
| ZX Spectrum Next **NMI, interrupts and reset**: `sources` (`m1_button`, `drive_button`: `enabled`, `would_fire`, `blocked_by`; `io_trap`: `modelled` false), `in_service` (`multiface_session`, `divmmc_handler`), `multiface` (`type_name`, ports, `memory_in`, `nmi_active`, `invisible`), `nr_02`, `stackless_nmi`, `reset` (`bits` = NR `#02` bits 1:0, `last`), `interrupts` (`mode`, `pending` / `in_service` by source name, `vector_base`) and the **interrupt / NMI / reset journal**: `int_ack` (`source`, hardware IM2 `vector`), `reti`, `nmi_request` (`accepted`, else `reason`), `retn`, `reset` (`soft` / `hard`, `reset_last`); each with `frame`, `t`, `pc`. Reading changes nothing | `state next nmi [kinds= since= from= to= limit=]` | `GET /state/next/nmi?kinds=&since=&from=&to=&limit=` | `next_nmi{kinds=, since=, from=, to=, limit=}` | `emu.next_nmi(kinds=, since=, from_frame=, to_frame=, limit=)` | `inspect_state aspects:["next_nmi"]` (`nr_nmi_kinds`, `nr_nmi_since`, `nr_nmi_limit`) |
| ZX Spectrum Next **sound as configured**: `config` (`chip_model` `ym2149` / `ay8910`, `stereo_mode` `abc` / `acb`, `turbosound`, `dac`, `beeper_excluded`, NR `#06` / `#08` / `#09`), `selected_chip`, `chips` (3: `pan` `stereo` / `left` / `right` / `muted`, `mono`, `registers`, `tone_periods`, `noise_period`, `mixer`, `volumes`, `envelope_period`, `envelope_shape`) and `dac` (`a`-`d`, `left_sum` = A + B, `right_sum` = C + D). Reading changes nothing | `state next audio` | `GET /state/next/audio` | `next_audio()` | `emu.next_audio()` | `inspect_state aspects:["next_audio"]` |
| ZX Spectrum Next **input as configured**: `joystick_modes` (NR `#05`: `left` / `right` `{code, name, port}`), `io_mode` (NR `#0B`), `kempston_1f` (`value`, `bits`, `selected_by_nr_05` = whether `zxnext.vhd` would drive `#1F`, `answers_here`) `kempston_37`, `extended_keys` (NR `#B0` / `#B1`, `pressed` names) and `md_pad_extra` (NR `#B2`: `left` / `right` `{mode, x, y, z}`). Reading changes nothing | `state next input` | `GET /state/next/input` | `next_input()` | `emu.next_input()` | `inspect_state aspects:["next_input"]` |
| ZX Spectrum Next **UARTs** (ESP, Pi): per channel `prescaler` / `baud`, `frame`, `rts`, `rx` / `tx` FIFOs (`count`, `capacity`, `preview_hex`), `status` (the byte a read of `#133B` gives, sticky bits untouched), `bytes`, `interrupts` (NR `#C6`), `peer` (`attached`, `kind`, `target`); `ports.enabled` = NR `#83` bit 4 | `state next uart` | `GET /state/next/uart` | `next_uart()` | `emu.next_uart()` | `inspect_state` aspect `next_uart` |
| ZX Next **magic debug port** (jnext `--magic-port`): the bytes a program writes to one exact 16-bit port as text, `mode` hex / dec / ascii / line; items `seq`, `frame`, `t`, `pc`, `text`; line mode shows the half line as `partial`. Off by default | `state next magicport [since=N limit=N]`; `state next magicport on <port> [mode]\|off\|clear` | `GET /state/next/magic-port?since=&limit=`; `POST /next/magic-port {enabled, port, mode, clear}` | `next_magic_port{since=, limit=}`; `next_magic_port_control{enabled=, port=, mode=, clear=}` | `emu.next_magic_port(since=, limit=)`; `emu.next_magic_port_control(enabled=, port=, mode=, clear=)` | `inspect_state aspects:["next_magic_port"]` (`nr_magic_since`, `nr_magic_limit`); `invoke_api POST /next/magic-port` |
| Interrupt / NMI / reset journal on / off / clear / resize (off by default; off costs one branch per event) | `state next nmi on\|off\|clear` | `POST /next/nmi-journal {enabled, clear, capacity}` | `next_nmi_journal_control{enabled=, clear=, capacity=}` | `emu.next_nmi_journal_control(enabled=, clear=, capacity=)` | `invoke_api POST /next/nmi-journal` |
| DivMMC journal on / off / clear / resize (off by default; off costs one branch per DivMMC event) | `state next divmmc on\|off\|clear` | `POST /next/divmmc-journal {enabled, clear, capacity}` | `next_divmmc_journal_control{enabled=, clear=, capacity=}` | `next_divmmc_journal_control(enabled=, clear=, capacity=)` | `invoke_api POST /next/divmmc-journal` |
| ZX Spectrum Next DMA as programmed and running: `mode` (zxn / z80), `enabled`, `waiting`, `end_of_block`, `burst`, `prescaler`, ports `a` / `b` (address, memory / io, inc / dec / fixed, timing), `direction`, `block_length`, `counter`, `src` / `dst` with the kind of the 8K slot they hit now (`dst_kind: rom` = a write into ROM), `holds_bus`, the read mask / sequence and the status byte; `zxnddma` (the core has the blitter, variant `NEXT-DDMA`) and then `ddma`: the `#DF` flags (`physical`, `two_d`, `transparent`, `fill`, `layer2_xy`, `hidden`), `ext_a` / `ext_b`, the 22-bit `src` / `dst`, `row_length`, `rows`, `stride_a` / `stride_b`, `row` / `column`, `transparent_value`, `fill_value`, `layer2 {x, y}`, `sram {board, bytes, range}` (in physical mode `src_kind` / `dst_kind` name the SRAM: `system area`, `ram`, `ram (sram side)` for banks 5 / 7, `not fitted`); the DMA history (`history dma`) adds the same flags, addresses and rectangle per block on that core; **reading it never advances the DMA's read sequence** | `state next dma` (also `next dma`) | `GET /state/next/dma` | `next_dma()` | `emu.next_dma()` | `inspect_state` aspect `next_dma` |
| ZX Spectrum Next video: layer order (NR `#15`), ULA (`standard` / `screen1` / `hicolour` / `hires` by port `#FF`, scroll, clip, ULANext), LoRes, Layer 2 (resolution, banks, scroll, clip, CPU mapping), tilemap (NR `#6B` bits, map and tile bank + offset - `map_bank: 7` with `map_offset: 0x2000` shows the 8K bank-7 case -, scroll, clip), sprites switches, transparency colours, raster (frame T, `hc`, `vc`), timing family | `state next video` (also `next video`) | `GET /state/next/video` | `next_video()` | `emu.next_video()` | `inspect_state` aspect `next_video` |
| ZX Spectrum Next palettes: the eight 9-bit palettes (`ula_1 layer2_1 sprites_1 tilemap_1 ula_2 layer2_2 sprites_2 tilemap_2`), the selected one (NR `#43`), index, auto-increment, transparent indexes; entries `index`, `rgb9`, `red`, `green`, `blue`, `priority`; no palette index moves | `state next palette [palette=selected\|0-7\|name\|all] [range=0-255]` | `GET /state/next/palette?palette=&range=` | `next_palette{palette=, range=}` | `emu.next_palette(palette=, range=)` | `inspect_state` aspect `next_palette` (`nr_palette`, `nr_range`) |
| ZX Spectrum Next port decode: the internal port enable word NR `#82`-`#85` bit by bit and, for a port, which device answers a read / write, which bit enables it, whether the emulator gates the port by that bit (`enforced`) and the side effect of the access | `state next ports [port=6B] [access=r\|w]` | `GET /state/next/ports?port=&access=` | `next_ports(port, "r"\|"w")` | `emu.next_ports(port, access)` | `inspect_state` aspect `next_ports` (`nr_port`, `nr_access`) |
| ZX Spectrum Next register read **without side effects**: one NextREG (value as a read returns it, stored byte, access, reset, decoded bits of `#02` / `#03` / `#07`) or the table (`changed`: only registers that differ from their reset); select latch, palette index and read counters stay | `state next nextreg [reg=07] [changed=true]` | `GET /state/next/nextreg?reg=&changed=` | `next_nextreg(reg, changed)` | `emu.next_nextreg(reg, changed)` | `inspect_state` aspect `next_nextreg` (`nr_reg`, `nr_changed`) |
| ZX Spectrum Next copper: control mode (NR `#62` bits 7:6: `stopped`, `restart_loop`, `continue_loop`, `restart_each_frame`), write address (NR `#60`-`#63` pointer; reading never steps it), `pc`, line offset (NR `#64`), the list as a disassembly (`op` `wait` / `move` / `halt` / `nop`, `reg`, `reg_name`, `value` or `hpos` / `vpos`, `text`, `current`), a window `from` / `count`, the words around the pc, `raw` = the 2048 bytes as hex | `state next copper [from=0] [count=64] [raw=true]` (also `next copper`) | `GET /state/next/copper?from=&count=&raw=` | `next_copper{from=, count=, raw=}` | `emu.next_copper(from_index=, count=, raw=)` | `inspect_state` aspect `next_copper` (`nr_from`, `nr_count`, `nr_raw`) |
| ZX Spectrum Next sprites: switches (NR `#15`), clip window (NR `#19`), collision / too-many flags (a report does not read-and-clear them; a port `#303B` read does), `visible_count` over all 128, the attributes decoded for the visible sprites of the page (`kind` `basic` / `anchor` / `relative`, 9-bit `x` / `y` with a relative sprite resolved against its anchor, `pattern`, `four_bit`, `palette_offset`, mirrors, `rotate`, `scale_x` / `scale_y`, raw bytes), a pattern-memory summary (non-zero bytes, 8-bit patterns in use) | `state next sprites [from=0] [count=128] [all=true]` (also `next sprites`) | `GET /state/next/sprites?from=&count=&all=` | `next_sprites{from=, count=, all=}` | `emu.next_sprites(from_index=, count=, all=)` | `inspect_state` aspect `next_sprites` (`nr_from`, `nr_count`, `nr_all`) |
| ZX Spectrum Next **layer capture** switch: the screen records, while it draws a frame, the four layers (ULA with the border, Layer 2, tilemap, sprites) as 16-bit pixels, which layer won each pixel and the register state of every line segment (copper effects included), in two sets of buffers swapped at the frame end (3.1 MB). On by default (ini `[NEXT] LayerCapture=on\|off`; measured cost about 4 % of a frame); takes effect at the next frame start. Reports `enabled`, `frames`, `last_frame`, `bytes`; the same four fields are `layer_capture` of the `next_video` report | `next layer-capture [on\|off\|status]` (also `state next layer-capture`) | `POST /next/layer-capture {"enabled": true}` (empty body: only report; 409 not a Next) | `next_layer_capture_control{enabled=}` | `emu.next_layer_capture_control(enabled=None)` | `invoke_api POST /next/layer-capture` |
| ZX Spectrum Next **one layer of the last completed frame**: `ula` (with the border and LoRes), `layer2`, `tilemap`, `sprites` as an image with alpha 0 where the layer does not paint (`alpha=false` flattens onto the fallback colour; `format=rgba` is the raw bytes), `ids` = every pixel coloured by the layer that won it (the legend is in the answer). 640 x 512: the 640 x 256 grid, every line twice, which sits at (32, 32) of the 720 x 576 screenshot ((40, 48) on the Pentagon timing). 409 `not-next`, `layer-capture-off` or `no-frame` | `capture screen --layer=ula\|layer2\|tilemap\|sprites\|ids [--format=png\|rgba] [--alpha=false] [file]` | `GET /capture/screen?layer=&format=png\|rgba&alpha=&path=` (`layer=composed` is the ordinary screenshot) | `capture_screen_layer(layer, {format=, alpha=, path=})` | `emu.capture_screen_layer(layer, format="png", alpha=None, path="")` | `capture_media` screenshot `layer`, `alpha`, `format`, `path` |
| ZX Spectrum Next **all layers of one frame** in one answer (`ula layer2 tilemap sprites ids`, each base64, plus the legend) | `capture screen --layer=...` per layer | `GET /capture/next-layers?format=&alpha=` | `capture_screen_layer` per layer | `capture_screen_layer` per layer | `invoke_api GET /capture/next-layers` |
| ZX Spectrum Next **pixel inspector** for the last captured frame: the `winner` (`ula border layer2 tilemap sprite blend stencil fallback`), the composed `colour`, and per layer `opaque`, `rgb9`, `wins`, `why` (transparent (index 15), clipped (NR #1A window), disabled, layer order LSU: layer2 above, below the ULA (tile attribute bit 0), Layer 2 priority, mixed into the blend result ...) and `source`: where the pixel byte came from - the ULA bitmap / attribute byte, the tile number and its definition byte, the Layer 2 byte, the sprite number and its pattern byte. Winner, colours and opacity are exact (recorded); the addresses are recomputed from the register state of the line segment, the bytes are read from the memory now | `state next pixel <x> <y> [sx]` | `GET /state/next/pixel?x=&y=&sx=` | `next_pixel(x, y, sx)` | `emu.next_pixel(x, y, sx=None)` | `inspect_state` aspect `next_pixel` (`nr_x`, `nr_y`, `nr_sx`) |
| ZX Spectrum Next NextREG **write** through the board's single write choke point (so the NextREG journal sees it): `door` `nextreg` (the NEXTREG instruction, select latch untouched), `port` (`OUT #243B` / `#253B` through the decoder) or `internal`; runs where nothing else drives the machine (paused, never started, between two frames), no breakpoint fires, TTD records a tool edit; 409 when the machine is not a Next | `next nextreg <reg> <value> [nextreg\|port\|internal]` | `POST /next/nextreg {reg, value, door}` | `next_nextreg_write(reg, value, door)` | `emu.next_nextreg_write(reg, value, door)` | `invoke_api POST /next/nextreg` |
| Sprinter port lookup (index, code, name) | `state sprinter port 21BC rw=w` | `GET /state/sprinter/ports/lookup?port=21BC&rw=w` | `sprinter_port(0x21BC, {rw="w"})` | `sprinter_port(0x21BC, rw="w")` | `invoke_api` |
| Sprinter screen text (80 x 32 text squares) | `state sprinter text` | `GET /state/sprinter/text` | `sprinter_text()` | `sprinter_text()` | `sprinter_text` |
| Sprinter mode table per square (map, HOLD, frame length, RGMOD, PORT_Y, palettes in use) | `state sprinter video [page=0\|1] [all=1] [squares=1]` | `GET /state/sprinter/video?page=&all=&squares=` | `sprinter_video{page=, all=, squares=}` | `sprinter_video(page=, all=, squares=)` | `sprinter_video` (the map) |
| Sprinter palettes (8 x 256 pens, R, G, B as video RAM holds them) | `state sprinter palette [0-7\|all\|used]` | `GET /state/sprinter/palette?k=` | `sprinter_palette(k)` | `sprinter_palette(k)` | `sprinter_palette` |
| Sprinter Covox-Blaster ring (256 words, play / write index) | `state sprinter ring` | `GET /state/sprinter/sound/ring` | `sprinter_sound_ring()` | `sprinter_sound_ring()` | `sprinter_sound_ring` |
| Sprinter ZX (Spectrum) mode: active, launcher configuration from the hardware and the launcher's RAM (each `.ZX` option with its evidence), best-matching mode file + confidence, clock (CNF request, F12, MHz, why), frame / INT, ROMs by CRC, the decode of `#7FFD` / `#1FFD` / `#01FD` / `#xxFD` / `#FE` / `#1F` with each port's effect and its TTD query | `state sprinter zx [deep=0]` | `GET /state/sprinter/zx-mode?deep=0` (also the `zx_mode` section of `/state/sprinter`) | `sprinter_zx_mode([deep])` | `sprinter_zx_mode(deep=True)` | `sprinter_zx_mode` |
| Sprinter PLD journal: who changed the PLD setup and when (frame, T, PC): port table writes with the decodes they changed, CNF / turbo, clock, `#7FFD` / `#1FFD` (the port used), ALL_MODE, RGMOD, HOLD, frame length, PLD load, F12, Ctrl+Alt+Del, resets; `source=ttd`: the OUTs of the TTD recording to those PLD codes | `state sprinter journal [kinds=cnf,port_1ffd] [since=N] [from=F] [to=F] [limit=N] [source=live\|ttd]` | `GET /state/sprinter/pld-journal?kinds=&since=&from=&to=&limit=&source=` | `sprinter_pld_journal{kinds=, since=, from=, to=, limit=, source=}` | `sprinter_pld_journal(kinds=, since=, from_frame=, to_frame=, limit=, source=)` | `sprinter_pld_journal` (`pld_journal_kinds`, `pld_journal_source`) |
| Sprinter PLD journal on / off / clear (on by default; off costs nothing) | `state sprinter journal on\|off\|clear` | `POST /sprinter/pld-journal {enabled, clear}` | `sprinter_pld_journal_control{enabled=, clear=}` | `sprinter_pld_journal_control(enabled=, clear=)` | `invoke_api` POST `/sprinter/pld-journal` |
| Sprinter BIOS images, loaded image, its `known_issues`, start options | `state sprinter bios` | `GET /state/sprinter/bios` | `sprinter_bios()` | `sprinter_bios()` | `sprinter_bios` |
| Sprinter BIOS / start options select (loads at the reset) | `state sprinter bios 3.06 [fast_start=0\|1] [accel_int_suspend=0\|1] [reset=0\|1]` | `POST /sprinter/bios {bios, fast_start, accel_int_suspend, reset}` | `sprinter_bios_select{bios="3.06"}` | `sprinter_bios_select(bios="3.06")` | `invoke_api` POST `/sprinter/bios` |
| Sprinter BIOS at create (default: the config's `[ROM] SPRINTER`, shipped 3.07) | `create SPRINTER --sprinter-bios 3.04 [--fast-start 0\|1] [--accel-int-suspend 0\|1]` (also `start`) | `POST /emulator/create\|start {"model":"SPRINTER","sprinter":{"bios":"3.04"}}` | - (scripts run inside a machine: `sprinter_bios_select`) | - (`sprinter_bios_select`) | `emulator_manage` create `sprinter_bios`, `sprinter_fast_start` |
| Sprinter ISA slot population at create (default `[ISA]`: slot 1 none, slot 2 NE2000; fixed for the instance) | `create SPRINTER --isa-slot1 <kind> --isa-slot2 <kind>` (also `start`) | `POST /emulator/create\|start {"model":"SPRINTER","sprinter":{"isa_slot1":"none","isa_slot2":"ne2000"}}` | - | - | `emulator_manage` create `sprinter_isa_slot1`, `sprinter_isa_slot2` |
| Profi keyboard at create (`[PROFI] Keyboard=`: v5 `xt`, v3 `matrix`) and in force | `create PROFI --profi-keyboard xt\|xttable\|matrix` (also `start`); `state` (Profi keyboard), `keyboard route` (controller name) | `POST /emulator/create\|start {"model":"PROFI","profi":{"keyboard":"xttable"}}`; `GET /state/paging` `profi_keyboard`, `GET /keyboard/status` `keyboard_controller` | `paging_state().profi_keyboard`, `keyboard_controller()` | `paging_state()['profi_keyboard']`, `keyboard_controller()` | `emulator_manage` create `profi_keyboard`; `inspect_state` aspect `paging` |
| Device memory regions (declared regions - the Sprinter's 256 KB video RAM `sprinter.vram` (alias `vram`); TS-Conf palette `tsconf.cram` (`cram`) and sprite table `tsconf.sfile` (`sfile`), 512 bytes each, word n at offset 2n, low byte first; `rtc.cmos` (`cmos`) - the CMOS clock's cells, a write is a guest write - on every machine with a clock; the ZX-Evo AVR `evo-avr.eeprom` (`eeprom`), 4 KiB - and every memory time travel records, by its engine name: `sprinter.fastram`, `gs.ram`, `multisound.gs.ram`, `neogs.ram`, `neogs.flash`, `moonsound.wave`, `vdac2.*` (read-only), `smuc.eeprom`, `evo.flash`. Names and aliases are case-insensitive; the list shows `aliases` and `ttd_region`) | `memory regions` | `GET /memory/regions` | `memory_regions()` | `memory_regions()` | `memory_access` `regions` |
| Region read / write | `memory region read vram 0x17F0 3`, `memory region write vram 0x17F0 00 00 A8` | `GET /memory/region/vram?offset=&length=&format=hex\|data\|sparse\|binary`, `POST /memory/region/vram {offset, hex\|data}`, `/memory/page/vram/{0-15}` | `region_read(name, off, len)`, `region_write(name, off, {..}\|"hex")` | `region_read(...)` -> bytes, `region_write(...)` | `memory_access` `read` / `write` (space, offset, length, hex); `inspect_state` `memory_region` |
| Region save / load (files) | `memory region save\|load vram <file> [offset] [len]` | `POST /memory/region/vram {action: save\|load, path, offset, length}` | `region_save(name, path)`, `region_load(name, path)` | `region_save(...)`, `region_load(...)` | `memory_access` `save` / `load` (space, path) |
| Video change log (latches with frame T, line, PC; palette / mode table write counts) - every machine | `video changes [1\|2]` | `GET /video/changes?frames=` | `video_changes([frames])` | `video_changes(frames=2)` | `video_changes` |
| Video layout (layers, beam windows) | `video layout` | `GET /video/layout` | `video_layout()` | `video_layout()` | `video_layout` |
| Pixel sources (memory, registers, palette behind a pixel; `t=` the beam point at a frame T) | `video pixel <x> <y> [layer]`, `video pixel t <tstate>` | `GET /video/pixel?x=&y=&layer=` / `?t=` | `video_pixel(...)`, `video_pixel_at(t)` | `video_pixel(...)`, `video_pixel_at(t)` | `invoke_api` |
| Pixels a byte feeds (RAM page, Z80 address, palette cell, sprite word, device video RAM) | `video address <page> <off>`, `video address z80\|palette\|sprite_ram\|vram <n>` | `GET /video/address?page=&offset=` / `?z80=` / `?space=vram&offset=` | `video_address(...)`, `video_address_in(space, off)` | the same | `invoke_api` |
| Text grid of a text mode (ATM / ZX-Evo / TS-Conf, the Sprinter's text squares) | `video text [layer]` | `GET /video/text` | `video_text()` | `video_text()` | `video_text` |
| Screenshot of the presented frame: the whole frame with border (default) or the working picture (`area=screen`); PNG (default) or GIF; the answer carries the frame geometry (`frame`, `screen_window`, `crop`); optional file path | `capture screen [--area=full\|screen] [--format=png\|gif] [--source=presented\|live\|window] [file]` | `GET /capture/screen?area=&format=&source=&path=` (`mode=` is a deprecated alias of `area`) | `screenshot{area=, format=, source=, path=}` | `capture_screen(format="png", area="", path="", source="")` (`full=` deprecated) | `capture_media` screenshot `area`, `format`, `source`, `path` |
| Raw framebuffer (rgba; the Sprinter's u16 pens with `index`) | `capture framebuffer <file> [rgba\|index]` | `GET /capture/framebuffer?format=&encoding=binary\|base64` | `framebuffer([format])` | `framebuffer(format)` (+ numpy `array`) | `capture_media` framebuffer |
| Screen digest (RAM pages, or the machine's own video RAM on the Sprinter) | `digest [--active] [--banks ..] [<start> <end>]` | `GET /state/screen/digest` | `screen_digest(...)` | `screen_digest(...)` | `screen_digest` |
| Audio channels overview (beeper, AY, GS, Covox, master, mixer devices) | `state audio channels` | `GET /state/audio/channels` | - (`audio_mixer()`) | - (`audio_mixer()`) | `invoke_api` |
| Per-device mixer (mute, solo, volume / gain dB, peak; each row's channels) | `mixer`, `mixer <source>`, `mixer channels`, `mixer <source> [muted=] [solo=] [volume=] [gain_db=]` | `GET /audio/mixer`, `PUT /audio/mixer/{source}` | `audio_mixer()`, `audio_mixer_set(source, {..})` | `audio_mixer()`, `audio_mixer_set(source, ...)` | `audio_mixer` `get` / `set` |
| Mixer channel (`<source>.<channel>`: `ay1.a`, `covox.lb`, `gs.3`, `fm1.2`, `moonsound_fm.18`, `moonsound_pcm.24`, `ms_midi.10`, `next_dac.c`): mute, solo within its row, volume / gain dB; applied at the next frame start, host-side ([mixer channels](../audio/mixer-channels-and-settings.md)) | `mixer ay1.a muted=1` | `PUT /audio/mixer/ay1.a`, `GET /audio/mixer/ay1.a` | `audio_mixer_set("ay1.a", {..})`, `audio_mixer_get("ay1.a")` | the same | `audio_mixer` `set` / `source` |
| Mixer levels (every row's and channel's peak, active, mute, solo; the topic pushes them) | `mixer channels` | `GET /audio/levels`; WS topic `audio.mixer` | `audio_levels()` | `audio_levels()` | `audio_mixer` `levels` |
| Mixer on a control surface: `audio.source_mute`, `audio.source_solo` (toggles), `audio.source_volume`, `audio.volume_by` (`source` a row or channel, or `source` + `channel`); readouts `audio.mixer`, `audio.source.<key>` | `action run audio.source_solo source=ay1.b` | `POST /api/v1/controllers/actions/{id}` | `action(id, [value], [params])` | `emu.action(id, value=None, **params)` | `actions` `run` |
| Sound settings `ay_stereo` (abc / acb / mono), `ay_chip` (ay8910 / ym2149; fixed on a TSFM), `fm_trim_db` (-12..12, 0.5 steps), `neogs_stereo` (separated / gs / mono), `covox_dc_removal`, `fir_filter` (Sound HQ), with `ay_voicing`, `ay_room`, `ay_punch`, `beeper_punch`; `unavailable` where the machine has no such part | `setting <name> [value]` | `GET` / `PUT /settings/{name}` | `get_sound_character()`, `set_sound_character(name, value)` | the same | `audio_mixer` `settings` / `set_setting`; catalogue `set.value` / `set.toggle` |
| Audio capture of one device (its own buffer) | `audiocapture start <seconds> [source]` | `POST /audio/capture {action: start, seconds, source}` | `audio_capture_start(s, source)` | `audio_capture_start(s, source)` | `capture_media` audio_capture `source` |
| CMOS clock (report) | `state rtc` / `rtc` | `GET /state/rtc` | `rtc_state()` | `rtc_state()` | `rtc` |
| Execution arbiter | `state execution` / `state exec` | `GET /state/execution` | `execution_state()` | `execution_state()` | `execution` |
| Automation session (take / release run control; a take takes over another client's implicit session, never an explicit one; release without the id ends the caller's own implicit session; the status shows the holder's kind and lease left, `held_by_other` the same and how to resolve it; [design §6a](../../../inprogress/2026-10-09-execution-arbiter/design.md#6a-automation-sessions-visible-remote-control-x7)) | `session take [name]` / `session release` / `session` | `POST` / `DELETE` / `GET /control/session` + `X-Unreal-Session` | `take_control(name)` / `release_control()` | `take_control(name)` / `release_control()` | `control_execution take_control` / `release_control` |
| Act as a companion client (no session; [companion clients](../../../inprogress/2026-10-16-companion-client/surfaces.md)) | `companion auth <token>` / `companion logout` | `Authorization: Bearer <token>` | - (never) | - (never) | - (never) |
| Companion: status, take back, allow again | `companion` / `companion take-back` / `companion allow-again` | `GET /api/v1/companions/me`, `POST /control/take-back`, `POST /control/allow-again` | - | - | - |
| Companion: the instances' live status, pushed (state, control, actions, model, selected; instances coming and going) | - | WebSocket `/api/v1/companions/events`; or topic `instances` on `/api/v1/ws` ([websocket-interface.md §3.2](websocket-interface.md#32-the-instances-topic)) | - | - | - |
| Debugger events, pushed (paused, resumed, step done, breakpoints changed, asm sync) | - | WebSocket `/api/v1/websocket`; or topics `debug.events`, `debug.asm_sync` on `/api/v1/ws` ([websocket-interface.md §3.3](websocket-interface.md#33-the-debug-topics)) | - | - | - |
| Companions: list, revoke (approval: GUI only) | `companion list` / `companion revoke <id\|name\|all\|me>` | `GET /api/v1/companions`, `DELETE /api/v1/companions[/{id}]` | `companions()` / `companion_revoke(id)` | `companions()` / `companion_revoke(id)` | `companion_manage list` / `revoke` / `revoke_all` |
| ZX Profi board chips (report) | `state profi` | `GET /state/profi` | `profi_state()` | `profi_state()` | `profi` |
| Network adapters (report) | `network` / `net` | `GET /state/network` | `network_state()` | `network_state()` | `network` |
| Network settings (change; a ZX-bus card change restarts the machine, [§14](#14-zx-bus-slots)) | `network set k=v .. [--replace] [--dry-run]` | `POST /network/config` | `network_configure{..}[, opts]` | `network_configure(**kw)` | `emulator_manage` `network_configure` |
| CMOS cells read | `rtc read <start> [n]` | `GET /rtc/cells?start=&count=` | `rtc_read(start, n)` | `rtc_read(start, n)` | `invoke_api` GET `/rtc/cells` |
| CMOS cells write | `rtc write <start> <b>..` | `POST /rtc/cells` | `rtc_write(start, {..})` | `rtc_write(start, [..])` | `invoke_api` POST `/rtc/cells` |
| ZX-Evo saved flash ROM (status / save now / discard; TS-Conf, ATM3) | `romflash [status\|save\|discard]` | `GET` / `POST /memory/rom/flash` `{"action"}` | `rom_flash_state()`, `rom_flash_save()`, `rom_flash_discard()` | same | `emulator_manage` `rom_flash_status` / `rom_flash_save` / `rom_flash_discard` |
| ISA slots (report; Sprinter) | `state isa` / `isa` | `GET /state/isa` | `isa_state()` | `isa_state()` | `isa` |
| ISA ZX-bus adapter + the GS behind it (Sprinter) | `isa` (`zx_bus`), `isa io 1 #BB`, `state audio gs` | `GET /state/isa` (`slots[].zx_bus`, `summary_line`), `POST /control/isa`, `GET /state/audio/gs` | `isa_state().slots[1].zx_bus`, `gs_state()` | `isa_state()['slots'][0]['zx_bus']`, `gs_state()` | `isa` (`[isa]` card line), `audio_gs` |
| ISA IRQ lines (Sprinter) | `isa irq` | `GET /state/isa` (`irq_summary`, `pio_port_b`, `slots[].irq_line`) | `isa_state()` | `isa_state()` | `isa` (`[isa] irq:` line) |
| ISA access journal | `isa journal [n\|clear\|on\|off]` | `GET /state/isa/journal` | `isa_journal(n)` | `isa_journal(last)` | `invoke_api` GET `/state/isa/journal` |
| Ethernet frames (capture / inject) | `network frames [link] [file.pcap]`, `network frame <link> <hex>` | `GET /network/frames`, `POST /network/frame` | `network_frames(link, n)`, `network_inject_frame(link, hex)` | `network_frames(link, last)`, `network_frames_pcap()`, `network_inject_frame()` | `invoke_api` |
| ISA cycle / RESET pulse / latch | `isa io\|mem <slot> <addr> [v]`, `isa peek`, `isa reset`, `isa latch <v>` | `POST /control/isa` | `isa_io_read(slot, addr)` .. `isa_reset()` | `isa_io_read(slot, addr)` .. `isa_reset()` | `invoke_api` POST `/control/isa` |
| Memory contention | `state contention` | `GET /state/contention` | `contention_state()` | `contention_state()` | `contention` |
| Frame interrupts | `state interrupts` | `GET /state/interrupts` | `interrupts_state()` | `interrupts_state()` | `interrupts` |
| Static port map & routing | `ports` | `GET /ports` | `ports_map()` | `ports_map()` | `ports` |
| Paging latches + bank table (the Sprinter: a `sprinter` block with the four windows; its fast RAM reads as page type `cache`) | `paging` | `GET /state/paging` | `paging_state()` | `paging_state()` | `paging` |

Every report carries `available` (false with a `description` when the
device is not on this machine — e.g. `audio/fm` on a plain TurboSound
configuration, `fdc` on a machine without Beta Disk, `ide` without an IDE board, `gs` without a GS card;
`cdaudio` without a CD drive reports `available: false` with a `reason` and answers 200).
The CD audio control verbs that act on the drive (play, pause, resume, stop, volume) are refused while
TTD records (`error: recording`, 409): a replay would not repeat them - the guest's own CD player
commands are recorded. `mixer` (the host's mixer row) is always allowed.
WebAPI answers 404 in that case; Lua/Python return the same object (`gs_state()`
used to return nil - it now returns this object too); the MCP aspect reports it
in the summary instead of failing the call. Field lists for GS and Covox: the
`state audio gs` / `state audio covox` rows in the command table.

**AY / SSG chip report** (`chip_index`, `chip_type`): `registers` (all 16 by
name), `channels[A,B,C]` (period, fine/coarse, `frequency_hz`, volume, tone /
noise / envelope enables), `envelope` (shape, period, `current_output`,
`frequency_hz`), `noise`, `mixer` (decoded R7), `io_ports`. On a TSFM the
two chips are the YM2203 SSG halves.

**TurboSound FM overview**: `board` (`selected_chip`, `status_read_mode`,
`fm_enabled`, `fm_trim_db`) and `chips[2]` summaries (prescaler,
`channel3_mode`, `keyed_channels`, `sounding_channels`, status byte).

**TurboSound FM chip report** (one YM2203 FM half): `prescaler`,
`fm_sample_rate_hz`, `status` (byte, busy, timer flags, busy T-states
remaining), `mode` (register 0x27, `channel3_mode` normal / extended /
extended_csm, `csm`, `extended`), `timers.a/b` (value, period in T-states,
enabled, load, running, `remaining_tstates`), `channels[3]` with block,
`fnum`, `frequency_hz`, feedback, algorithm, `key_on_mask` (register 0x28
slots S1..S4), `key_on`, `sounding`, and `operators[4]` (slot S1..S4,
register offset, DT, MUL, TL and `total_level_db`, KS, AR, DR, SR, SL, RR,
SSG-EG, per-operator block/fnum/`frequency_hz` — channel 3 in extended mode
takes the per-slot registers — live `envelope_state` attack / decay /
sustain / release, `attenuation` and `attenuation_db`, `key_on`,
`sounding`), plus `output` (`dac_last_word`, `dac_last_value`,
`fm_trim_db`). This is the report to read when a tune "keeps playing after
it ended": a channel with `key_on` true and an operator in `decay` with
`decay_rate` 0 holds its level until keyed off.

**Beta Disk report**: `registers` (command, track, sector, data, status),
`last_command`, `status_bits` decoded by the layout the status shows (Type I
after RESTORE / SEEK / STEP and after a Force Interrupt of an idle chip, Type
II / III after a read or write, a Force Interrupt that ended one included: busy,
index / drq, track0 / lost_data, crc_error, record_not_found, head_loaded
/ record_type, write_protected, not_ready), `fsm_state`, `signals`
(intrq, drq), `beta128_register`, `density`, `selected_drive`, `side`, and
`drives[4]` (present, inserted, path, track, side, motor_on,
write_protected, `image` cylinders/sides).

**Memory contention report** (where the CPU waits for the video logic):
`rule` (`none`, `ula48`, `ula128`, `gatearray`), `applicable` (the machine
has a rule), `switch` (the `contention` feature, `on` / `off`), `effective`
(both), `memory_interface` (`fast`, `debug`, `fast_contended`,
`debug_contended`), `io_rule` (`none` on the +2A / +3 and on machines
without contention), `slots[4]` (`range`, `mapping`, `contended` - the same
flag every memory map reports), `floating_bus_latch` on the +2A / +3,
`even_m1` (opcode fetches from RAM wait for an even T-state: the Scorpion with the SC15.1 logic),
`scorpion_turbo_logic` on the Scorpion (`SC15.1` / `SC15.3`, the `[MISC] ScorpionTurboLogic` setting),
`atm710_turbo_waits` on the ATM Turbo 2+ v7.10 (`active`: 7 MHz, every RAM access waits 2-3 T for the CPU's
slot; `off`: 3.5 MHz; `contention_off`: turbo with the `contention` feature off), and
`statistics` while debug mode is on: `current_frame`, `last_frame` and
`total`, each with `fetch` / `read` / `write` / `io` (`accesses`,
`wait_t`) and their sums. Without debug mode `statistics` is a string
saying so - the fast interfaces count nothing.

**Frame interrupts report** (`state interrupts`; whether the program takes the frame INT): the machine's INT is a
level raised again at every instruction boundary inside its window, so a handler shorter than the pulse is taken twice
(as on a real Pentagon); the report counts one pulse a frame. `tracking` (`ula`: counted; `source`: the machine's own
interrupt logic decides INT - TS-Conf, Next, Sprinter... - and nothing is counted; `rzx`: an RZX recording forces the
acceptances), `accepted_total` (every maskable acknowledge), `raised` (frames whose pulse rose), `accepted` (taken at
least once), `retriggered` (taken again inside the same window), `missed` (the window ended untaken) with
`missed_by_reason`: `di` (interrupts off), `di_halt` (off while halted), `ei_shadow` (the window ended right after EI
or a DD / FD prefix), `iff1_set` (interrupts on yet not taken), `nmi` (an NMI dropped the pending pulse); `masked`
(frames whose INT was masked: a ZX-Poly slave), `latency` (`min` / `max` / `mean` T-states from the rise to the first
acknowledge, null before one). Counted since power-on (a reset does not clear them; `irq reset` does); a TTD replay
pass counts nothing, and a restored state does not report a false miss for the frame it left. Each event with the CPU
state, the places and guards: [frame INT diagnostics](#frame-int-diagnostics-irq).

Examples:

```
# CLI
state audio fm 1
state fdc
state contention

# WebAPI
GET /api/v1/emulator/{id}/state/audio/fm/1
GET /api/v1/emulator/{id}/state/fdc

# Lua
local fm = audio_fm_state(1)
print(fm.channels[3].operators[4].envelope_state)

# Python
fm = emu.audio_fm_state(1)
print(fm["channels"][2]["operators"][3]["envelope_state"])

# MCP
inspect_state aspects=["audio_fm","fdc"]
```

### 4. Breakpoints & Watchpoints

Advanced debugging features for the selected emulator instance. The emulator supports sophisticated breakpoint management including execution breakpoints, memory watchpoints, I/O port monitoring, and logical grouping.

#### 4.1 Breakpoint Management Commands

| Command | Aliases | Arguments | Description |
| :--- | :--- | :--- | :--- |
| `bp <addr>` | `break`, `breakpoint` | `<address>[-<end>] [--page ramN\|romN\|cacheN\|bank8kN\|divmmcN\|divmmcrom\|mfrom\|mfram [--slot-only]] [--hits N\|>=N\|%N] [--count [--log N] [--log-keep first\|last]] [--dialect c] [note] [if <condition>]` | Set an execution breakpoint on an address or a range (`bp 0x8000-0x80FF`). Address can be hex (0x8000) or decimal (32768). `--page`: a physical breakpoint on that page at offset `address & #3FFF`, through any slot that shows the page (`--slot-only`: only through the slot of the address). `--page bank8kN`: the 8K RAM bank N (the Next's MMU unit), the half of 16K page N / 2; the offset is the bank's half plus `address & #1FFF`, a range stays in one 8K slot (`bp 0xE000 --page bank8k33`). The Next's DivMMC and Multiface memory by name, 8K each like a bank: `divmmcrom`, `divmmc0`..`divmmc15` (its RAM banks), `mfrom`, `mfram` (`bp 0x0008 --page divmmcrom`). `--hits` stops on the Nth hit only, from the Nth on (`>=N`) or every Nth (`%N`); every hit is counted. `--count`: only count the hits, never stop (also on `wp`, `bport`, `bevent`, `bchip`; `bplist` shows the count, [counting without stopping](../../../features/conditional-breakpoints.md#counting-without-stopping)), and record each hit's frame, T, PC, address and value: the first 1000 (`--log N`: N of them, at most 100000, 0 none; `--log-keep last`: the newest N), `bphits <id>` lists them. `if <condition>` (the rest of the line) stops only when the expression holds: `bp 0x8000 if A == 7`; the hit policy then counts the hits where it held ([conditional breakpoints](../../../features/conditional-breakpoints.md)). Returns the breakpoint id and its description. |
| `wp <addr> <type>` | `watchpoint` | `<address>[-<end>] <r\|w\|rw> [--page ramN\|romN\|cacheN\|bank8kN\|vramN\|divmmcN\|divmmcrom\|mfrom\|mfram [--slot-only]] [--hits N\|>=N\|%N] [--count [--log N] [--log-keep first\|last]] [note] [if <condition>]` | Set a memory watchpoint on an address or a range:<br/>• `r` - break on read access<br/>• `w` - break on write access<br/>• `rw` - break on read OR write<br/>`wp 0x4000-0x57FF w` watches the screen bitmap; `--page` / `--slot-only` / `--hits` / `if` as for `bp` (`wp 0x4000-0x57FF w if VAL != 0`; not on a `vramN` page). `--page vram0`..`vram15`: a 16 KB page of the Sprinter's video RAM, the address its offset (`wp 0x0805 w --page vram1` = video RAM #4805), hit through any graphics window or the accelerator. |
| `bport <port> <type>` | `portbreak` | `<port> <i\|o\|io> [--mask M] [--hits N\|>=N\|%N] [--count [--log N] [--log-keep first\|last]] [note] [if <condition>]` | Set an I/O port breakpoint:<br/>• `i` - break on port IN operation<br/>• `o` - break on port OUT operation<br/>• `io` - break on either IN or OUT<br/>`--mask M` matches every port where `(port & M) == (<port> & M)`: `bport 0xFE i --mask 0x00FF` catches the keyboard read on any high byte. `--hits` and `if` as for `bp`: `bport 0xFE o --mask 0xFF if (VAL & 7) == 2` stops when the border turns red. |
| `bnextreg <reg> <type>` | | `<reg>[-<end>] <r\|w\|rw> [--via nextreg,port,copper] [--value V [--vmask M]] [--hits N\|>=N\|%N] [note]` | ZX Next only. Set a NextREG breakpoint: a read of the register (through port `#253B`) or a write by the `NEXTREG` instructions, `OUT (#253B)` or a copper `MOVE`. `--via` narrows the doors of a write (default all; a read comes through the port only), `--value` stops only on that byte (`--vmask` compares only those bits). The CPU's doors stop after the instruction that did it, before the register takes the write; the copper's stop is at the instruction boundary where the beam has done the write, before the picture's catch-up executes it. `bnextreg 0x07 w`, `bnextreg 0x40-0x44 w --via copper`. |
| `bevent <kind>` | | `<kind> [--value V [--vmask M]] [--hits N\|>=N\|%N] [--count [--log N] [--log-keep first\|last]] [--cpu main\|gs\|ms] [note]` | A General Sound / NeoGS protocol breakpoint. The card's kinds (`int`, `nmi`, `reset`, `page`, `card_command`, `card_data`, `card_reply`, `dac_fetch`, `clock_change`, `dma_start`, `dma_done`, `gscfg0`) go on the card CPU and stop at its next instruction. The host's kinds (`host_command`, `host_data`, `host_reply`: #BB / #B3 from the main CPU) stop after the main CPU's access. The ZX Next's machine events stop the main CPU: `cpu_int` (value the source: 0 line, 1-2 UART RX, 3-10 CTC 0-7, 11 ULA, 12-13 UART TX, #FE spurious), `cpu_reti`, `cpu_nmi` (0 M1 button, 1 drive button, 2 I/O trap, 3 other; bit 7 when refused), `cpu_retn` (0 none, 1 Multiface, 2 DivMMC), `machine_reset` (0 soft, 1 hard), `divmmc_map` (0 RST, 1 NMI, 2 #3Dxx, 3 ROM 3 routine), `divmmc_unmap` (1 #1FF8 exit, 2 RETN, 3 disabled), `esxdos_call` (the call byte), `zxndma_start`, `zxndma_done` (1 end of block). TS-Conf's: `cpu_int` (int_sel: 0 frame, 1 line, 2 DMA, 3 wait port), `tsdma_start` (the device), `tsdma_done` (1 end, 0 aborted). The Sprinter's: `cpu_int` / `cpu_reti` (0-3 CTC, 4-5 SIO, 6-7 PIO, 8 the PLD's /INT), `pld_read` / `pld_write` (the PLD's internal code), `pld_event` (the journal's kind). Every WD1793 (Beta 128 and the others) and the +3's uPD765: `fdc_command` (the command byte), `fdc_done` (the status; uPD765: ST0 when the result phase begins), `fdc_step` (1 in, 0 out; detail the drive << 8 \| cylinder; uPD765: one per seek that moved the head, at its end), `fdc_crc_error` / `fdc_rnf` (the command byte, at its end; uPD765 detail ST1 << 8 \| ST2); the tape: `tape_block_start` / `tape_block_end` (the block's kind: 0 header, 1 data, 2 custom, 3 tone, 4 pulse stream; detail the index), `tape_end` (0 the signal ran out, 1 the fast load took the last block); the screen: `border_change` (the new color, a change only; detail the old one; TS-Conf: its BORDER palette index, #FE or #nnAF), `video_mode` (the new mode; detail the old one; the Next and the Sprinter: their own mode code, compared at the frame start); the bus analyzer (its checks on): `bus_finding` (the rule's number: 6 `dma_collision`, 10 `dma_register_while_busy`; detail the device slot); every model: `int_accept` (after the acknowledge: the mode 0-2, 3 an NMI), `int_return` (the return that popped the address it pushed). `--value` stops only on that byte. `bevent card_command --value 0x23`, `bevent esxdos_call --value 0x9A`. |
| `bevent kinds` | `bevent list` | | The event-kind catalog: every kind `bevent` names and every chip `bchip` names, one a line, `+` when it can fire on this machine (the chip fitted), `-` with what it needs; the kind's default CPU, what it is, what the hit's value and arg carry; a chip's register range and units. Planes: Lua / Python `event_kinds()`, REST `GET /api/v1/emulator/{id}/debug/event-kinds` (and its WebSocket `call`), MCP `control_execution` `bp_event_kinds`. See [breakpoints-and-traces §9](../debugger/breakpoints-and-traces.md#the-event-kind-catalog). |
| `bchip <chip> <reg>` | | `<chip> <reg>[-<end>] [--unit N] [--value V [--vmask M]] [--hits N\|>=N\|%N] [--count [--log N] [--log-keep first\|last]] [note]` | A sound chip register breakpoint: stops the main CPU after its OUT wrote the register. Chips: `ay` (0-15; the SSG of a YM2203 too), `fm` (YM2203 FM #10-#FF), `saa` (0-#1F), `opl4` (MoonSound FM, bank 1 as #100-#1FF), `opl4wave`, `dac` (Covox / SounDrive: the channel 0-3), `cbl` (the Sprinter's Covox Blaster: 0 the data, 1 the control). `--unit` one chip of the kind. `bchip ay 7 --vmask 0x3F --value 0x3F`. See [breakpoints-and-traces §9](../debugger/breakpoints-and-traces.md#9-sound-chip-registers). |
| `bbeam <line>` | | `<line> [--hc N] [--hits N\|>=N\|%N] [note]` | ZX Next and TS-Conf. Stop when the beam passes the place: on the Next `<line>` is the copper's line counter (the `cvc` of `zxula_timing.vhd`, NR #64 applied: 0 is the paper's first line), `--hc` the pixel clock in the row (7 MHz, default 0). `bbeam 99 --hc 255` is where the line interrupt of line 100 fires. On TS-Conf `<line>` is the raster line (0..319) and `--hc` the CPU tact in the 224-tact line (3.5 MHz). |
| `bcopper <index>` | | `<index>[-<end>] [--hits N\|>=N\|%N] [note]` | ZX Next only. Stop when the copper completes the instruction at that list index (0..1023): a WAIT that became true, or a MOVE. |
| `bmagic <edff\|dd01>` | | `<edff\|dd01> [--hits N\|>=N\|%N] [note]` | ZX Next only. Stop after the CPU ran the magic opcode other emulators use as a debug trap: `ED FF` (jnext, ZEsarUX) or `DD 01` (CSpect). The opcode executes as on the hardware (`ED FF` is a NOP, `DD 01` is `LD BC,nn`); the stop is after it. WebAPI types `magic_ed_ff`/`magic_dd_01` (no address), Lua `bp_magic("ed_ff")`, Python `emu.bp_magic("dd_01")`. |
| `bpcond <id> [condition]` | | `<breakpoint-id> [--dialect c] [condition]` | Set, change or (no condition) clear the condition of a memory or port breakpoint. A bad condition is refused with the reason and the old one stays. |
| `callback [list]` | `callbacks` | `[list] \| resume <id> \| remove <id> \| policy <id> <suspend\|disable\|ignore>` | The Lua / Python [script callbacks](../../../features/script-callbacks.md) (registered by a script: `on_tap`, `on_breakpoint`, `on_game_event`): a line each with the target, owner, label, state, policy and statistics (hits, dropped, pending, calls, errors, overruns, max / p99 / total µs, the reason of a suspension, the last error); resume a suspended one (fresh statistics; a disabled one is refused), remove one with its tap, change the over-budget policy. |
| `bphits <id>` | | `<breakpoint-id> [--from K] [--limit N] [--cpu gs\|ms]` | The breakpoint's hits: its hit count (and matches with a condition) and, for one that only counts (`--count`), its per-hit record, one line per hit: `[index] hit N  frame F  t T  PC #pppp  <kind> #aaaa [= #vv]` (a card CPU adds `cpu_time`). `--limit` 1..10000 (default 100); `more: --from K` goes on. The record holds the first (or with `--log-keep last` the newest) N hits; `dropped` counts the rest. Read without pausing the machine ([counting without stopping](../../../features/conditional-breakpoints.md#counting-without-stopping)). |
| `bphits reset [id]` | | `reset [breakpoint-id]` | Set the hit counters back to 0 and empty the per-hit records, of one breakpoint or of all (`bplist` shows them as "(hit Nx)"). |
| `bplist` | `breakpoints` | | List all active breakpoints and watchpoints with their IDs, addresses/ports, types, activation status, and group membership. Shows:<br/>• Breakpoint ID<br/>• Type (exec/read/write/port)<br/>• Address/Port, a range end ("to 0x80FF"), the page ("in ram32", "(this slot only)"), a port mask<br/>• Active/Inactive<br/>• The hit policy ("hits >=5") and the hits so far ("(hit 12x)")<br/>• A condition as it was read ("if (A == 7) && (B > 3)"), its matches ("(matched 40x)") and a run-time failure ("[condition failed: …]")<br/>• Optional annotation |
| `bp import <file>`, `bp export <file>` | | `<file> [--replace] [--cpu main\|gs\|ms] [--select all\|<kind>\|group:<name>]` | Write the user breakpoints of every CPU to a JSON file, or add a file's breakpoints back (new ids; `--replace` removes the selected ones first). `--cpu` / `--select` keep to one CPU / a kind or a group. An import checks every entry first: one refused entry (a bad field, a card CPU without its card: `cpu_unavailable`) and nothing is imported, each refusal listed with its index. The format: [breakpoints §11](../debugger/breakpoints-and-traces.md#11-import-and-export). |
| `bpclear [id\|all]` | `bc` | `[breakpoint-id \| all]` | Clear breakpoints:<br/>• No argument: clear ALL breakpoints and watchpoints<br/>• `<id>`: clear specific breakpoint by ID<br/>• `all`: explicitly clear all (same as no argument)<br/>**Warning**: This permanently deletes breakpoints. Use `bpoff` to temporarily disable instead. |

`--cpu gs` on `bp`, `wp`, `bport`, `bplist`, `bpclear`, `bpon`, `bpoff`, `bptoggle`, `bphits`, `bpgroup` and `bpnote` works on the sound card CPU's breakpoints (General Sound / NeoGS) instead of the machine's: `bp 0x0038 --cpu gs`. `--cpu ms` names the MultiSound card's General Sound. A card stop names the CPU and the card instruction beside the main PC ([the sound card CPU](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)).

#### 4.2 Breakpoint Group Management

Breakpoint groups allow logical organization of related breakpoints (e.g., "graphics", "loader", "game_loop") and bulk enable/disable operations.

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `bpgroup list` | | List all breakpoint group names with their counts. |
| `bpgroup set <id> <group>` | `<breakpoint-id> <group-name>` | Move breakpoint `<id>` to group `<group>`. If group doesn't exist, creates it automatically. A new breakpoint takes `--group G` at once (`bp`, `wp`, `bport`, `bnextreg`, `bbeam`, `bcopper`, `bmagic`, `bkey`). |
| `bpgroup remove <id>` | `<breakpoint-id>` | Remove breakpoint from its current group (moves to "default" group). |
| `bpgroup show <group>` | `<group-name>` | List all breakpoints in the specified group. |
| `bpgroup on\|off\|toggle <group>` | `<group-name>` | Switch the group's breakpoints on, off, or all on when one is off (else all off). |
| `bpclear group <group>` | `<group-name>` | Remove the group's breakpoints. |
| `bpnote <id> [text]` | `<breakpoint-id> [text]` | Set a breakpoint's note (no text clears it). |

#### 4.3 Breakpoint Activation Control

Breakpoints can be temporarily disabled without deleting them. This is useful for conditional debugging workflows.

| Command | Aliases | Arguments | Description |
| :--- | :--- | :--- | :--- |
| `bpon <target>` | | `<id \| all \| kind \| group <name> \| group:<name>>` | Enable (activate) breakpoints:<br/>• `<id>`: enable specific breakpoint<br/>• `group <name>` or `group:<name>`: enable all breakpoints in group<br/>• `all`: enable all breakpoints<br/>• a kind: `mem`, `port`, `read`, `write`, `exec`, `in`, `out`, `nextreg`, `nextreg_read`, `nextreg_write`, `beam`, `copper`, `magic`, `keyboard`<br/>Enabled breakpoints will pause execution when hit. |
| `bpoff <target>` | | `<id \| all \| kind \| group <name> \| group:<name>>` | Disable (deactivate) breakpoints, the same targets as `bpon`. Disabled breakpoints remain in the list but won't trigger. |
| `bptoggle [target]` | | `[id \| all \| kind \| group:<name>]` | All of the target on when one of it is off, else all off (default: all). |
| `bkey <key\|any> [press\|release\|both]` | | `[--hits N\|>=N\|%N] [--group G] [note]` | A keyboard breakpoint: stops on the first keyboard read (`IN #xxFE`, any model's matrix read) that sees the key go down (`press`, default), up (`release`) or either. It catches the program's key handling, not the host's key event; a scanning loop that reads the key again and again stops once per change. Keys: `space`, `enter`, `caps`, `symbol`, `a`..`z`, `0`..`9` (`any`: any key of the rows read). |

**Implementation Details**:

**Breakpoint Architecture**:
- Managed by `BreakpointManager` class
- Each breakpoint has unique ID (auto-incrementing, never reused)
- Breakpoints stored in hash maps for O(1) lookup during execution
- Three separate hash tables: memory address, I/O port, breakpoint ID

**Breakpoint Types**:

1. **Execution Breakpoints** (`bp`):
   - Checked every CPU instruction before execution
   - Implemented as hash lookup: `_breakpointMapByAddress[PC]`
   - Zero overhead when no breakpoints set
   - Minimal overhead (<1% per breakpoint) when active

2. **Memory Watchpoints** (`wp`):
   - Intercept `Memory::Read()` and `Memory::Write()` calls
   - Can differentiate between code execution and data access
   - Types: `BRK_MEM_READ`, `BRK_MEM_WRITE`, `BRK_MEM_EXECUTE`
   - Overhead: ~2-5% depending on memory access frequency

4. **ZX Next breakpoints** (`bnextreg`, `bbeam`, `bcopper`; WebAPI types `nextreg*`, `beam`, `copper`; Lua `bp_nextreg*`, `bp_beam`, `bp_copper`; Python the same; MCP `bp_add`):
   - NextREG: every write passes the board's single choke point, tagged with its door (NEXTREG instruction, port `#253B`, copper); a read is `IN (#253B)`. A tool's write or read (`state next`, `POST /next/nextreg`) is never a hit
   - Beam and copper-instruction breakpoints watch the copper on a copy of its state after every instruction (the picture runs the real copper lazily, a line at a time); with none of the three kinds set the machine pays one load and one test per instruction
   - The stop comes at the first instruction boundary after the beam has done it, before the real copper's catch-up executes the write; the catch-up neither stops nor counts it again

3. **I/O Port Breakpoints** (`bport`):
   - Intercept `Z80::In()` and `Z80::Out()` operations
   - Track I/O to specific ports (0x00-0xFF)
   - Types: `BRK_IO_IN`, `BRK_IO_OUT`
   - Essential for debugging peripheral communication

**Breakpoint Groups**:
- Default group: "default" (all breakpoints without explicit group)
- Group names are case-sensitive strings
- Groups are created implicitly when first breakpoint added
- Useful organization examples:
  - "loader" - breakpoints in tape/disk loading routines
  - "interrupt" - IM1/IM2 interrupt handlers
  - "graphics" - screen rendering routines
  - "keyboard" - keyboard scanning code

**Breakpoint Hit Behavior**:
1. CPU executes instruction or memory access
2. BreakpointManager checks for matching breakpoint
3. If active breakpoint found:
   - Pause emulation immediately
   - Emit breakpoint hit event
   - Return breakpoint ID
   - Update UI with breakpoint info
4. If inactive or no breakpoint: continue execution

**Persistence**:
- Breakpoints are per-emulator instance
- Survive pause/resume and reset
- Cleared only by `bpclear` or emulator destruction
- NOT saved with snapshots (by design)

**Advanced Usage Examples**:

```bash
# Set execution breakpoint at ROM routine
bp 0x0562  # tape loading routine

# Watch for writes to screen memory
wp 0x4000 w  # top-left screen pixel
wp 0x5800 w  # color attributes

# Monitor ULA port access
bport 0xFE both  # border, tape, speaker

# Organize by functionality
bpgroup add 1 loader
bpgroup add 2 loader
bpgroup add 3 graphics

# Enable only graphics debugging
bpoff all
bpon graphics

# List all breakpoints in a group
bpgroup show loader
```

**Limitations**:
- Maximum breakpoints: 65535 (uint16_t ID limit)
- Breakpoints match Z80 address space only (no bank-specific matching yet)
- Port breakpoints limited to 256 ports (0x00-0xFF)
- Conditions (`bp 0x8000 if A == 5`) apply to memory and port breakpoints: [conditional breakpoints](../../../features/conditional-breakpoints.md)

**Performance Notes**:
- Execution breakpoints: minimal overhead (~0.5% per 100 breakpoints)
- Memory watchpoints: moderate overhead (~2-5% per watchpoint)
- Port breakpoints: minimal overhead (~1%)
- Recommend <100 active breakpoints for real-time debugging
- Disable unused breakpoints rather than deleting for faster re-enabling

#### 4.3a Debug tools on every plane (status)

The verbs of breakpoints, profilers and traces, machine state and symbols on each plane. A selection (`select`) is
`all`, an id, a kind (`exec`, `read`, `write`, `mem`, `port`, `in`, `out`, `nextreg`, `nextreg_read`,
`nextreg_write`, `beam`, `copper`, `magic`, `keyboard`) or `group:<name>` (core `BreakpointSelection`): only the
user's breakpoints, never the ones the analyzers, debugger adapters and step traps own. Profilers and traces go
through core `tracecontrol` (names `opcode`, `memory`, `calltrace`, `coverage`, `porttrace`, `gsporttrace`, `pchist`,
`aylog`, `audio`, `all`). Every REST route is also a WebSocket `call`; breakpoint changes are pushed as
`breakpoints_changed` on `debug.events`, script callback changes as `callbacks_changed`, label changes as
`labels_changed`; every tool edit of registers, memory, a page or a port, from any surface, as `edited`; run-control
changes as `run_control`; a card CPU that comes or goes as `targets_changed`
([websocket-interface.md §3.3](websocket-interface.md#33-the-debug-topics)).

| Verb | CLI | Lua | Python | MCP | REST | Catalogue action |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| Add a breakpoint of any kind | `bp`, `wp`, `bport`, `bnextreg`, `bbeam`, `bcopper`, `bmagic`, `bkey` | `bp`, `bp_read`, `bp_write`, `bp_port_in/out`, `bp_nextreg*`, `bp_beam`, `bp_copper`, `bp_magic`, `bp_key` | the same | `control_execution` `bp_add` (type ... `keyboard` + key, on) | `POST /breakpoints` (type ... `keyboard`) | `dbg.bp_add` (kind, address, end, preset `fe` / `7ffd` / `1ffd` / `fffd` / `bffd`, mask, page, hits, key, on, note, group) |
| Toggle at PC / an address | `bp` / `bpclear <id>` | `bp` / `bp_remove` | the same | `bp_add` / `bp_remove` | `POST` / `DELETE /breakpoints` | `dbg.breakpoint_toggle_pc` (state); Qt: `dbg.breakpoint_toggle_cursor` |
| Enable / disable / toggle a selection | `bpon`, `bpoff`, `bptoggle` | `bp_select(select, op)` | `bp_select(select, op)` | `bp_enable` / `bp_disable` / `bp_toggle` with `select` | `PUT /breakpoints/active {select, active: true\|false\|"toggle"}`, `GET /breakpoints/active?select=` | `dbg.bp_enable`, `dbg.bp_disable`, `dbg.bp_toggle` (state `toggle.bp.<select>`) |
| Remove a selection | `bpclear` | `bp_select(select, "remove")` | the same | `bp_remove` with `select` | `POST /breakpoints/remove {select}` | `dbg.bp_remove` |
| Group on / off, list, set | `bpgroup on\|off\|toggle\|list\|set` | `bp_select("group:G", op)`, `bp_groups()`, `bp_group(id, G)` | the same | `bp_toggle select=group:G`, `bp_groups`, `bp_group_set` | `PUT /breakpoints/active`, `GET /breakpoints/groups`, `PUT /breakpoints/{bp_id}/group` | `dbg.bp_group_toggle` (state `toggle.bp_group.<group>`) |
| Note | `bpnote` | `bp_note` | `bp_note` | `bp_note` | `PUT /breakpoints/{bp_id}/note` | - |
| Condition | `bp ... if <cond>`, `bpcond` | `bp(addr, {condition=})`, `bp_condition` | `bp(addr, condition=)`, `bp_condition` | `bp_add` `condition`, `bp_condition` | `POST /breakpoints {condition}`, `PUT /breakpoints/{bp_id}/condition` | `dbg.bp_add` (condition, dialect) |
| Script callback: register ([script callbacks](../../../features/script-callbacks.md)) | - (a function lives in a script) | `on_tap`, `on_breakpoint`, `on_game_event` | `emu.on_tap`, `emu.on_breakpoint`, `emu.on_game_event` | - | - | - |
| Script callbacks: list | `callback list` | `callbacks()` | `emu.callbacks()` | `control_execution` `callbacks` | `GET /callbacks` | - |
| Script callback: resume, remove, policy | `callback resume\|remove <id>`, `callback policy <id> <p>` | `callback_resume`, `callback_remove`, `callback_policy` | `emu.callback_resume`, `emu.callback_remove`, `emu.callback_policy` | `callback_resume`, `callback_remove`, `callback_policy` (`callback_id`, `policy`) | `POST /callbacks/{cb_id}/resume`, `DELETE /callbacks/{cb_id}`, `PUT /callbacks/{cb_id}/policy {policy}`; WebSocket `callbacks_changed` on `debug.events` | - (ids live only as long as the script's session) |
| Count only (never stops) | `bp`/`wp`/`bport`/`bevent`/`bchip` `--count` | `bp(addr, {stop=false})`, `bp_hits(id)` | `bp(addr, stop=False)`, `bp_hits(id)` | `bp_add` `stop: false` | `POST /breakpoints {stop: false}` | `dbg.bp_add` (stop) |
| Per-hit record of a counting breakpoint: size, keep, read | `--log N`, `--log-keep first\|last`; `bphits <id> [--from K] [--limit N]` | `bp(addr, {stop=false, hit_log=, hit_log_keep=})`, `bp_hit_log(id, {cpu=, from=, limit=})` | `bp(addr, stop=False, hit_log=, hit_log_keep=)`, `bp_hit_log(id, cpu=, from_index=, limit=)` | `bp_add` `hit_log`, `hit_log_keep`; `bp_hits` (`bp_id`, `hit_from`, `hit_limit`) | `POST /breakpoints {stop: false, hit_log, hit_log_keep}`, `GET /breakpoints/{bp_id}/hits?cpu=&from=&limit=`; WebSocket `call` of the same route | `dbg.bp_add` (hit_log, hit_log_keep) |
| Clear all, reset hits | `bpclear all`, `bphits reset` | `bp_clear`, `bp_reset_hits` | the same | `bp_clear`, `bp_reset_hits` | `DELETE /breakpoints`, `POST /breakpoints/hits/reset` | `dbg.breakpoints_clear`, `dbg.breakpoint_hits_reset` |
| Import / export the breakpoints as JSON ([breakpoints §11](../debugger/breakpoints-and-traces.md#11-import-and-export)): every CPU, or `cpu` / `select` only; import all or nothing, new ids, `replace` clears the scope first | `bp export <file>`, `bp import <file> [--replace]` (`--cpu`, `--select`) | `bp_export([path][, {cpu=, select=}])` (no path: the document as a table), `bp_import(path \| text \| table[, {replace=, cpu=, select=}])` | `emu.bp_export(path="", cpu="", select="")`, `emu.bp_import(path \| text \| dict, replace=False, cpu="", select="")` | `control_execution` `bp_export` / `bp_import` (`document` or `path`, `replace`, `cpu`, `select`) | `GET /breakpoints/export?cpu=&select=` (the document), `POST /breakpoints/export {path, cpu, select}`, `POST /breakpoints/import` (the document, or `{document \| path, replace, cpu, select}`) | - |
| Profiler / trace start, stop, pause, resume, clear | `profiler`, `coverage`, `porttrace`, `gsporttrace`, `pchist`, `aylog`, `audiocapture` | `trace(name, op, opts)` (+ `porttrace_*`, `gs_porttrace_*`, `coverage_*`, `ay_log_*`, `pc_history*`, `audio_capture_*`) | `trace(name, op, **opts)` (+ the per-profiler functions) | `analyze_performance` `profiler` {profiler, op}, `gs_trace`, `aylog`, `pchist`, `coverage_*`, `profile_*`; `capture_media` audio | `/profiler/{opcode,memory,calltrace,porttrace}/*`, `/profiler/*`, `/coverage/*`, `/control/audio/gs/porttrace`, `/debug/pchist`, `/ay/log`, `/audio/capture` | `prof.toggle`, `prof.pause_toggle`, `prof.clear` (state `toggle.profiler.<name>`, `toggle.profiler_paused.<name>`) |
| Analyzers on / off, clear | `analyzer` | `analyzer_list/enable/disable/active` | `analyzer_*` | `analyze_performance` `analyzers` {op, name} | `GET /analyzers`, `PUT /analyzer/{name}`, `DELETE /analyzer/{name}/events` | `analyzer.toggle` (state `toggle.analyzer.<name>`), `analyzer.clear` |
| Analysis layers: start (optionally recording), stop, status, the L1 build and cancel, explain an address (L0 byte facts or the L1 routine fact sheet), query the L2 structure, export the L2 draft (ctl, skool, fields, geometry, layout, symbols, map), the gallery of the L2 graphics (one as a PNG); L3 review: the findings register, the review queue and its decisions, experiments on muted clones, directed coverage; the CPU access trace of a window | `analysis start [facts\|counters] [z80\|physical] [record]`, `analysis stop\|status\|cancel`, `analysis build [frames] [from_frame=] [from_tinframe=] [to_frame=] [path=] [wait=]`, `analysis explain <addr> [page] [routine\|byte]`, `analysis query [kind] [range] [limit=]`, `analysis export <format> [path] [ranges=] [width=]`, `analysis gallery [kind] [addr [path]] [scale=]`, `analysis findings [list\|add]`, `analysis review [next\|list\|show\|resolve] [id]`, `analysis experiment <spec>`, `analysis cover [budget]`, `analysis trace <path>` | `analysis(action, opts)` | `analysis(action, **opts)` | `analysis` {action: start, stop, status, build, cancel, explain, query, export, gallery, findings, review, experiment, cover, trace} | `POST /analysis/start`, `POST /analysis/stop`, `GET /analysis/status`, `POST /analysis/build`, `POST /analysis/cancel`, `GET /analysis/explain?address=&page=&what=`, `GET /analysis/query?kind=&range=&limit=`, `POST /analysis/export`, `POST /analysis/gallery`, `GET\|POST /analysis/findings`, `GET\|POST /analysis/review`, `POST /analysis/experiment`, `POST /analysis/cover`, `POST /analysis/trace` | topics `analysis.progress`, `analysis.ready` |
| Memory markup ([layers](../../../inprogress/2026-11-05-software-metadata-profile/README.md)): what a range holds by layer (spans, instruction starts, comments), the layers and the runtime feed, the user layer's marks and comments, clear a layer, save to the software profile | `markup [show] [range]`, `markup layers`, `markup mark <range> <kind> [title] [cpu]`, `markup unmark <range>`, `markup comment <addr> [text]`, `markup clear [layer]`, `markup save [profile] [analysis=] [keep]` | `markup(action, opts)` | `markup(action, **opts)` | `debug_code` {action: markup, markup_layers, mark, unmark, markup_comment, markup_clear, save_profile} | `GET /markup?range=&from=&to=&layer=&limit=`, `PUT /markup`, `DELETE /markup?range=`, `GET /markup/layers`, `DELETE /markup/layers?layer=`, `PUT /markup/comment`, `POST /markup/save-profile` | topic `debug.markup` |
| CPU time profile: start (cells, call stack, beam, per-frame series, stream), stop, reset, marks, status, the report per routine (self / inclusive, callers, attribution notes), the per-frame series, exports (kit L1 subset, json, a table per instruction with the TS-Conf DRAM reads / writes / cache hits, entries, sym, ann; folded / speedscope flame graphs with `paths`) | `cpuprofile start [nostack] [beam] [noframes] [paths] [reset] [stream=] [ring_kib=]`, `cpuprofile stop\|reset\|status`, `cpuprofile mark <name> [drop]`, `cpuprofile report [top] [since=] [sort=]`, `cpuprofile frames [last] [top=]`, `cpuprofile export <format> [path] [since=]` | `cpuprofile(op, opts)` | `cpuprofile(op, **opts)` | `analyze_performance` `cpuprofile` {op, ...} | `POST /cpuprofile/{start,stop,reset,mark,export}`, `GET\|POST /cpuprofile/{status,report,frames}` | topic `debug.cpuprofile` |
| Section timer (feature `sectiontimer`): the T-states of code sections between entry and exit markers (address pairs, and opcode markers `LD B,B`..`LD C,C` / `LD D,D`..`LD E,E` in the code) at full speed, net of the interrupts inside, a pause at the exit of a slow pass, live edits of the pairs ([§5.5c](#55c-section-timer)) | `feature sectiontimer on\|off`, `sectiontimer start\|stop\|clear\|status\|result\|markers\|add\|add-op\|update\|remove\|opcodes` | `feature_set("sectiontimer", true)`, `section_timer_start{...}`, `section_timer_stop/clear/result/text/json`, `section_timer_markers/add/update/remove/opcodes` | `emu.feature_set("sectiontimer", True)`, `emu.feature_detail(...)`, `emu.section_timer_start(...)`, `emu.section_timer_stop/clear/result`, `emu.section_timer_markers/add/update/remove/opcodes` | `emulator_manage` `feature`; `analyze_performance` `section_timer` {op, sections, opcodes, stack, kind, pair, name, ...} | `PUT /feature/sectiontimer`, `POST /section-timer {action, ...}`, `GET /section-timer`, `GET /section-timer/markers` | - |
| Set a register | `registers <name> <value>` | `set_register` | `set_register` | `control_execution` `set_register` | `PUT /registers/{name}` | `dbg.register_set` |
| The sound card CPU's registers, memory, disassembly, windows ([§8](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)) | `--cpu gs\|ms` on `registers`, `memory`, `memory info`, `disasm` | `cpu` last on `get_registers`, `get_register`, `set_register`, `mem_read`, `mem_write`, `disasm`; `memory_map("gs")` | `cpu=` on the same; `memory_map("gs")` | `inspect_state` `cpu`, `control_execution` `set_register` `cpu`, `memory_access` space `gs` / `ms` | `?cpu=gs` on `/registers`, `/registers/{name}`, `/memory/{addr}`, `/memory/read/{address}`, `/disasm`, `/memory/map`, `/memory/info`; body `cpu` on `/memory/write` | - |
| The sound card CPU's step in / over / out, run to the cursor ([§8](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)) | `--cpu gs\|ms` on `step`, `steps`, `stepover`, `stepout`, `skip_until` | `cpu` last on `step`, `steps`, `stepover`, `step_out`, `skip_until` | `cpu=` on the same | `control_execution` `step` / `step_n` / `step_over` / `step_out` / `run_until_pc` `cpu` | `?cpu=gs` on `/step`, `/steps`, `/stepover`, `/stepout`, `/skip_until` | - |
| The sound card CPU's run to a card cycle of the frame, its next interrupt, the host's next command, a main T ([§8](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)) | `card_run_to cycle <N> \| int \| command \| main_t <T> [--cpu gs\|ms]` | `card_run_to(until, value, cpu)` | `card_run_to(until, value=0, cpu="gs")` | `control_execution` `card_run_to` `until` `value` `cpu` | `POST /card_run_to {cpu, until, value}` | the REST route as a `call` |
| Write / fill memory | `memory write`, `memory fill` | `mem_write*` | `mem_write*` | `memory_access` `write` | `PUT /memory/{addr}`, `POST /memory/write` | `mem.write` (bytes, or value + count) |
| Port OUT | `out` | `port_out` | `port_out` | `control_execution` `port_out` | `POST /ports/out` | `port.out` (port or a preset, value) |
| Symbols: load, save, import from source / RAM, drop, set on / off | `symbols ...` | `symbols_*` | `symbols_*` | `manage_symbols` | `/symbols/*` | `sym.import`, `sym.export`, `sym.import_source`, `sym.import_live`, `sym.drop`, `sym.set_toggle` (state `toggle.sym_set.<id>`) |

Readout `debug.breakpoints`: `{total, active, inactive, owned, by_kind, groups, last_hit}` (the monitoring value, `GET /api/v1/monitor/debug.breakpoints`) of the user's breakpoints (the surface topic, `readouts`).

#### 4.4 Labels & Symbol Management

Labels provide symbolic names for memory addresses, enabling human-readable debugging. The LabelManager supports bank-aware addressing, multiple symbol file formats, and filtering capabilities.

| Command | Aliases | Arguments | Description |
| :--- | :--- | :--- | :--- |
| `label <name>` | | `<label-name>` | Get label by name. Returns address, bank, type, module, and comment. |
| `label add <name> <addr>` | | `<name> <address> [options]` | Add a label at `<address>`. Options: `--type <code\|data\|const>`, `--module <name>`, `--bank <n>`, `--comment <text>`. |
| `label remove <name>` | | `<label-name>` | Remove label by name. |
| `label toggle <name>` | | `<label-name>` | Toggle label active state (active labels appear in disassembly). |
| `label resolve <query>` | | `<name\|address>` | Resolve a label by name, or resolve everything known about an address: the exact label, all aliases sharing the address, and the nearest labels below and above (context for disassembly annotation). Addresses accept `0x`/`$`/decimal. |
| `labels` | | `[filters]` | List all labels with optional filters: `--module <name>`, `--type <type>`, `--bank <n>`, `--from <addr>`, `--to <addr>`, `--active`. |
| `symbols load <file>` | | `<path>` | Load symbols from file. Auto-detects format: `.sld` (sjasmplus), `.sym`, `.map`. Appends to existing labels. |
| `symbols save <file>` | | `<path>` | Save all symbols to file in SLD format. |
| `symbols clear` | | | Clear all labels from memory. |
| `symbols info` | | | Display label count and loaded symbol file info. |
| `symbols formats` | | | List the symbol file formats (codec id, title, family, extensions). |
| `symbols detect <file>` | | `<path>` | Which format a file is: the candidates by score and the one chosen. |
| `symbols sets` | | | List the symbol sets (`user`, one per loaded file, named): on / off, priority, symbol count. |
| `symbols set <id> on\|off` / `priority <n>` | | `<id>` | Show / hide a set's labels, or change its priority (higher wins). |
| `symbols drop <id>` | | `<id>` | Remove a symbol set. |
| `symbols import <file>` | | `<path> [--format f] [--set s] [--space p] [--base n] [--policy both\|keep\|replace\|fail]` | Import a symbol file with a report. Without options it is `symbols load`; with them the records merge into a set. |
| `symbols export <file>` | | `<path> [--format f] [--sets a,b] [--pages fold\|comment\|drop]` | Write the labels (or the named sets) in a format. `--json` on any `symbols` verb prints the reply as JSON. |
| `asm formats` / `asm dialects` | | | The assembler source formats with their versions; the dialects `asm convert` reads and writes. |
| `asm files [A-D]` | | `[drive]` | The files on the disk in a drive, each with the source format detected. |
| `asm detect <path>` | | `<path>` | Which format a source is (a host file, `disk:A/NAME.T`, or `--file NAME.T` in a .trd / .tap). |
| `asm decode <path>` | | `<path> [--codec c] [--version v] [--codepage cp] [--output f]` | The source as text. |
| `asm encode <text-file>` | | `<file> --codec c [--version v] [--output f\|disk:A/NAME.T] [--start n]` | Text in a source format, to a host file or onto the disk. |
| `asm convert <path>` | | `<path> --to dialect [--codec c] [--from d] [--z80n] [--output f]` | The source in another dialect (sjasmplus, pasmo, z88dk). `asm <addr> <code>` still assembles, as `assemble`. |

**The sound card CPU's labels** (gs-debugger design §6.2): a General Sound / NeoGS card has its own label store,
apart from the machine's. When the card is made, the SHA-256 of each of its ROM pages picks a bundle from
`data/symbols/gs/` (firmware 1.04, 1.05a, 1.05b: set `bundle:gs:<id>`), so the card's disassembly names its firmware
routines (`COMINT`, `COMTABH`). A card label is bank-aware: `ROM1:C000` shows only while window 3 maps ROM page 1. Every
label and symbol verb takes the CPU:

| Plane | Form |
| :--- | :--- |
| CLI | `--cpu gs` (`ms`) on `label`, `labels`, `symbols` (not `scan` / `import live`, they read main RAM): `labels --cpu gs`, `symbols sets --cpu gs` |
| REST / WebSocket | `?cpu=gs` or `cpu` in the JSON body on `/labels*`, `/symbols/load`, `/symbols/save`, `/symbols/sets`, `/symbols/import`, `/symbols/export`, `/symbols/import/source`; `labels_changed` names `cpu` when it is not main |
| MCP | `manage_symbols` `cpu: "gs"` on the label and set actions; listing actions, `scan`, `import_live` refuse it |
| Lua | a last argument: `label_at(0x026B, "gs")`, `labels_list("", "", "gs")`, `symbols_sets("gs")`; table forms take `cpu=` |
| Python | `cpu=`: `label_at(0x026B, cpu="gs")`, `symbols_sets(cpu="gs")`, `symbols_import(path, cpu="gs")` |

**Label Structure**:
- `name`: Unique symbolic identifier
- `address`: Z80 address (0x0000-0xFFFF)
- `bank`: Physical memory bank (or UINT16_MAX for unbanked)
- `bankType`: RAM or ROM designation
- `bankOffset`: Offset within physical page
- `type`: Label category (code, data, const, string, etc.)
- `module`: Module/source file association
- `comment`: Documentation text
- `active`: Whether label appears in disassembly output

**Symbol File Formats**:
- **SLD** (sjasmplus): Primary format with full bank/module support
- **SYM**: Simple `address label` pairs
- **MAP**: Section-based symbol tables

**Filtering API** (for automation):
```cpp
LabelFilter filter;
filter.module = "main";         // Exact module match
filter.bank = 5;                // Bank number
filter.type = "code";           // Label type
filter.addressFrom = 0x8000;    // Address range start
filter.addressTo = 0x9FFF;      // Address range end
filter.activeOnly = true;       // Active labels only
auto labels = labelMgr->GetLabels(filter);
```

### 5. Feature Management & Configuration

Commands to view and control emulator runtime features for the selected emulator instance. Features control debugging and analysis capabilities and can be toggled at runtime without restarting the emulator.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `feature` | `feature list` | | Display all available features with the state in effect (on/off). Shows feature name, state, mode, and description in table format. A feature that time-travel debugging holds off shows as `off`. | ✅ Implemented |
| `feature <name> on` | | `<feature-name> on` | Enable a specific feature by name or alias (every feature is listed under **Available Features** below). Changes take effect immediately. A feature that time-travel debugging holds off (see below) is refused with `cannot enable ... while TTD recording is active or history is being replayed`. | ✅ Implemented |
| `feature <name> off` | | `<feature-name> off` | Disable a specific feature. Useful for improving performance when feature is not needed. | ✅ Implemented |
| `feature reset` | | | Reset all features to their default state (typically all off). Useful for returning to standard configuration after debugging. | 🔮 Planned |

**Implementation Details**:

**Feature Manager**:
- Implemented via `FeatureManager` class in the emulator core
- Features are registered at emulator initialization
- Each feature has:
  - Unique string name (case-insensitive)
  - Boolean enabled/disabled state
  - Optional mode string (future: "light", "full", etc.)
  - Description text
  - Optional callback for state change notification

**Available Features**:

| Feature Name | Alias | Default State | Purpose | Performance Impact |
| :--- | :--- | :--- | :--- | :--- |
| `calltrace` | `ct` | OFF | Collect call trace information (CALL/RET/RST tracking). Records function calls, return addresses, and call depth for debugging. Maintains circular buffer of recent calls. | Medium (~10-15% CPU overhead) |
| `breakpoints` | `bp` | OFF | Enable breakpoint handling. When enabled, the emulator checks for breakpoint hits on every instruction. Required for execution breakpoints, watchpoints, and port breakpoints to work. | Low (~2-5% CPU overhead with <100 breakpoints) |
| `memorytracking` | `memtrack` | OFF | Collect memory access counters and statistics. Records read/write/execute counts per address, identifies hotspots, and tracks access patterns. Required for `memcounters` command. | High (~40-50% CPU overhead, significant memory usage) |
| `debugmode` | `dbg` | OFF | Master debug mode switch. When enabled, activates all debug features (calltrace, breakpoints, memorytracking). When disabled, deactivates all debug features for maximum performance. Convenient toggle for entering/exiting debug sessions. | High (sum of all enabled debug features) |
| `sound` | `snd` | ON | Enable/disable all sound generation. When disabled, skips all audio processing including AY chip emulation and beeper. Essential for headless mode, videowall, and turbo mode where audio is not needed. | Medium (~18% CPU savings when OFF) |
| `soundhq` | `hq` | ON | High-quality DSP mode. When enabled, uses 192-tap FIR filters and 8x oversampling for audiophile-grade sound. When disabled, uses direct chip output for faster but lower quality audio. Only affects AY chip output. | Low-Medium (~15% CPU savings when OFF) |
| `screenhq` | `vhq` | ON | High-quality video mode. When enabled, uses per-t-state rendering for cycle-accurate "racing the beam" multicolor effects in demos. When disabled, uses batch 8-pixel rendering (25x faster) but breaks demo multicolor effects. | Very High (~25x faster screen rendering when OFF) |
| `recording` | `rec` | OFF | Enable recording subsystem (video, audio, GIF capture). When enabled, the RecordingManager is active and ready for recording commands. When disabled, all recording API calls early-exit with zero overhead. Heavy functionality - enable explicitly when needed. | Varies (zero when OFF, depends on codec when recording) |
| `sharedmemory` | `shm` | OFF | Export emulator memory via POSIX/Windows shared memory for external tool access. Enables real-time memory inspection by debuggers, analyzers, or visualization tools. Memory content preserved during enable/disable transitions. | Low (startup overhead when enabled, minimal runtime impact) |
| `opcodeprofiler` | `op` | OFF | Track Z80 opcode execution statistics and sequential trace. Records execution counts for all 1792 opcode variants (non-prefixed + CB/DD/ED/FD/DDCB/FDCB prefixes) and maintains a 10,000-entry ring buffer of recent executed instructions with PC, flags, and A register for crash forensics. Required for `profiler opcode` commands. | Medium (~12-18% CPU overhead, ~174KB memory) |
| `timetravel` | `ttd` | OFF | Record execution history for rewind and reverse debugging (time-travel debug, see the `ttd` commands). | Varies (depends on the recording mode, write journal on or off) |
| `overscan` | `osc` | OFF | Pentagon overscan mode (384x304): shows the border areas a normal picture hides. Pentagon only; for demo development. The switch of the frame itself (as View > Overscan and `video.overscan_toggle`, with the symmetric viewport): it follows the frame, stays off on a machine without one, and is not restored from `features.ini` or the GUI's settings: every new Pentagon starts without overscan, the viewport full. | Low (a larger picture to render) |
| `porttrace` | `pt` | OFF | Port I/O trace: a ring buffer of IN/OUT events for diagnosing peripherals. | Low while on (one ring-buffer entry per IN/OUT) |
| `deviceaccess` | `dacc` | OFF | Device access watch, kept on all the time. Every IN / OUT counts for the device that answers it on this machine (the slot registry's claims, as configured), with its channel (a keyboard half-row, a selected AY / NextREG register), the code sites, and the bits the code tests after an input read. Evidence: `controller auto` (`evidence.channels[]`). Off, a media load still opens a 30 s window for the auto connector. Design: [device access watch](../../../inprogress/2026-11-02-device-access-watch/README.md) | None when off (one flag test per IN / OUT); see the design's A/B |
| `fasttape` | `ftape` | ON | Fast tape loading: standard ROM tape loads finish at once through the ROM LD-BYTES trap. Custom loaders fall back to playing the tape signal. Same switch as `setting fast_tape`. | None (saves loading time) |
| `turbotape` | `ttape` | ON | Turbo tape loading: runs the emulator at warp speed while the tape signal plays, so blocks the trap cannot serve (headerless, custom timing, pulse streams) still load fast. Ends with the read-gap watchdog, the end of the tape, or any stop. Same switch as `setting turbo_tape`. | None (saves loading time) |
| `fastdisk` | `fdisk` | ON | Fast disk loading: shortens floppy controller timing and traps the TR-DOS ROM read loops, so disk operations finish almost at once. Same switch as `setting fast_disk`. | None (saves loading time) |
| `turbomode` | `turbo` | OFF | Turbo mode: run the whole emulation as fast as the host allows. Audio is muted unless `setting turbo_audio on`. Same switch as `setting speed unlimited`. | Runs the host as fast as it can while on |
| `hud` | `hud` | OFF | On-screen HUD: indicators and messages drawn over the emulator picture. | None when off |
| `kempstonmouse` | `kmouse` | ON | Kempston Mouse on the bus, when the machine config fits one (`[INPUT] Mouse=KEMPSTON`). Off: the mouse ports are not decoded. | None |
| `ttdrestart` | `ttdre` | OFF | Start a new TTD session after one ends: a reset, an autostart, a snapshot load and a change of the machine itself END the recording session; with this on a new session starts at the next frame boundary. Off: the machine is left without a recording. A black box always restarts. See *TTD Session Rules* |
| `gs_lightweight` | `gslw` | OFF | General Sound lightweight personality: fit the built-in ProTracker player card, which needs no coprocessor firmware. Off keeps the personality from `[SOUND] GSType`. | None (a choice of card, not a cost) |
| `esxdos` | `esx` | OFF | ZX Spectrum Next esxDOS mode: on the bare machine (no `[NEXT] BootRom`) the emulator serves the esxDOS API itself (`RST $08` calls `$80` and up: files, directories, +3DOS headers, `DISK_FILEMAP` and the stream, the date from the RTC) against the FAT volume of SD card 0, so a program that uses it runs without NextZXOS. Off: `RST $08` runs the ROM as on the board. Design: [esxdos-and-sd.md](../../../inprogress/2026-10-07-zx-next/esxdos-and-sd.md) section 5a | None (one compare at `#0008`) |
| `fdcmicrocode` | `fdcmc` | ON | The Beta 128's WD1793 runs the chip's own microprogram (the 256 words of the 1818VG93 die) and equals the reverse engineered die cycle by cycle. Off: the hand-written state machine, also for the exact replay of a TTD session recorded with it. `fastdisk` works with both. A switch keeps the registers and drops a command in flight. The +D's and DISCiPLE's WD1772 is not concerned. `state fdc` names the engine (`engine`: `state_machine` / `microcode`). Design: [wd1793-microcode-engine.md](../io/fdc/wd1793-microcode-engine.md) | None noticed: the chip runs only when something looks at it |
| `esp_jit` | `jit` | ON | ESP32 code (the VDAC4 board's apps) translated to host code (arm64, x86_64). OFF runs it in the interpreter: the same results, slower; the fallback for code the translator gets wrong. Switches at the next frame end. `UNREAL_XTENSA_JIT=0/1` overrides it. Design: [POC 053](../../../../tools/poc/053-xtensa-jit/README.md) | OFF: ESP code ~1.3x slower |
| `lowlatency` | `ll` | OFF | Low latency: each frame is due at its latch, so the newest finished frame is shown at once instead of when its sound is heard, and the sound path is shortened (the audio ring held from 15 ms instead of 40 ms, lowered to 6 ms on macOS, 10 ms on Linux, 15 ms on Windows after quiet spells, raised by gaps and near-gaps; a 128-frame device period on macOS, two 10 ms WASAPI periods on Windows). The picture comes about 50 ms sooner and leads the sound by the shortened audio path's delay (~20-30 ms; ~45 ms on Windows). Steam Deck Game Mode turns it on for the machine its window shows; in Qt it is Machine > Low Latency (Game Mode). A temporal effect (ZX DLSS) still delays the picture by its look-ahead. The temporal status's `video_delay_frames` / `video_delay_ms` and the screenshots' frame on screen follow it. | None |
| `contention` | `cont` | ON | Video memory contention on the machines that have it (48K / 128K / +2 ULA, +2A / +3 gate array): the CPU waits for the screen fetches, opcode fetches included. OFF runs those machines uncontended for comparison; no effect on machines without contention. `state contention` shows the rule, the switch and where the CPU waits. | None on machines without contention |

**Features held off by time-travel debugging (TTD).** A recording must show the code running at real speed and replay must run the same code paths, so TTD holds some features off:

| Feature | Held off while |
| :--- | :--- |
| `esxdos` | cannot change either way while the machine is bound to a TTD timeline or an RZX recording plays: it changes what `RST $08` does |
| `fdcmicrocode` | cannot change either way while the machine is bound to a TTD timeline or an RZX recording plays or is made: the two engines differ in timing, and a recording holds the state of one of them |
| `contention` | cannot change either way while the machine is bound to a TTD timeline (recording, replay, positioned in history): the timeline replays only with the timing it was recorded with |
| `fastdisk` | a recording is active, a stopped or loaded session is being replayed (seek, step), or the machine sits in history (`detached`): it also compresses the FDC's timing, which a replay cannot repeat |
| `fasttape`, `turbotape` | a stopped or loaded session is being replayed (seek, step), or the machine sits in history (`detached`). A recording keeps them: the tape trap is a recorded edit |

While a feature is held off, `feature` (and the WebAPI features endpoint, and Lua/Python `feature_list`) shows it as `off`: the list always shows the state in effect, not the stored choice. Switching a held feature on is refused: the CLI prints `Error: cannot enable 'turbomode' while TTD recording is active or history is being replayed.` and the WebAPI answers HTTP 409. The stored choice comes back when the session returns to `idle`. See "Acceleration lock" in the TTD section below.

**On the planes.** CLI `feature` / `feature <name> on|off`; WebAPI `GET /features`, `GET|PUT /feature/{name}`
(`{"enabled": false}`); MCP `emulator_manage` `features` (the list as text: id, alias, on / off, description) and
`feature` (`name`: id or alias, `enabled`; an unknown name is refused with the valid ones and the nearest); Lua /
Python `feature_list` and `feature_set(name, enabled)`.

**The Kempston mouse and a game's own `#DF` port.** `kempstonmouse` is on by default and every shipped machine
config has `[INPUT] Mouse=KEMPSTON`, so the mouse answers `#FADF` (buttons) / `#FBDF` (X) / `#FFDF` (Y) outside
TR-DOS. The standard decode is A9 = 1 with A5-A0 = `#1F`: any such port reads the mouse unless a higher-priority
device has it (the Kempston joystick at low byte `#1F`). A program that reads its stick or keys at `#DF` (high byte
with A9 set) gets the mouse counters. `feature kempstonmouse off` (MCP `emulator_manage action=feature
name=kempstonmouse enabled=false`) takes the mouse off the bus at once and frees those ports. `joystick status`
(every plane) reports both sides: whether `#1F` is decoded right now and whether the mouse is on.

**Feature Dependencies**:

- `debugmode` is a master switch that controls other features
- When `debugmode on` is executed:
  - Enables `calltrace`
  - Enables `breakpoints`
  - Enables `memorytracking`
- When `debugmode off` is executed:
  - Disables all debug features
  - Restores normal execution speed

**Use Cases**:

1. **Enable Call Tracing**: Track function calls during execution
   ```
   feature calltrace on
   # Run program
   calltrace 50  # Show last 50 calls
   feature calltrace off
   ```

2. **Breakpoint Debugging**: Enable breakpoint system
   ```
   feature breakpoints on
   bp 0x8000        # Set breakpoint
   resume           # Run until breakpoint
   # ... debug ...
   feature breakpoints off  # Disable when done
   ```

3. **Memory Hotspot Analysis**: Find most frequently accessed memory
   ```
   feature memorytracking on
   # Run program for a while
   memcounters      # Show access statistics
   memcounters reset
   feature memorytracking off
   ```

4. **Full Debug Session**: Enable all debug features at once
   ```
   feature debugmode on     # Enable everything
   # Set breakpoints, run, analyze...
   feature debugmode off    # Disable everything, return to full speed
   ```

5. **Reset After Debugging**: Return to default configuration
   ```
   feature reset    # All features off (default state)
   ```

**Performance Notes**:

- **Production Use**: Keep all features OFF for maximum emulation speed
- **Light Debugging**: Enable only `breakpoints` for minimal overhead
- **Deep Analysis**: Enable `memorytracking` only when analyzing memory access patterns
- **Full Debug**: Use `debugmode on` when you need comprehensive debugging (accepts significant slowdown)
- **Feature Toggle Overhead**: Minimal (<1ms to enable/disable a feature)

**Output Format**:

```
> feature

--------------------------------------------------------------------------------
| Name           | State  | Description
--------------------------------------------------------------------------------
| debugmode      | off    | Master debug mode, enables/disables all debug features for performance
| breakpoints    | off    | Enable or disable breakpoint handling
| memorytracking | off    | Collect memory access counters and statistics
| calltrace      | off    | Collect call trace information for debugging
| sound          | on     | Enable or disable sound generation
| soundhq        | on     | Enable high-quality DSP (FIR filters, oversampling). Disable for low-quality/faster audio.
| screenhq       | on     | Enable per-t-state video for demo multicolor effects. Disable for 25x faster batch rendering.
| recording      | off    | Enable recording subsystem (video, audio, GIF capture).
| sharedmemory   | off    | Export emulator memory via shared memory for external tool access.
--------------------------------------------------------------------------------
```

**Notes**:
- Feature states persist across pause/resume but NOT across reset
- Emulator reset returns all features to default (off) state
- Feature changes are logged to debug output
- Python/Lua bindings provide programmatic feature control
- CLI: `CLIProcessor::HandleFeature()`
- WebAPI: `/api/v1/emulator/{id}/feature` endpoint
- Python: `emulator.feature(name, state)` or `emulator.feature.list()`
- Lua: `emu:feature(name, state)` or `emu:feature_list()`

#### 5.1 Opcode Profiler Commands

The opcode profiler tracks Z80 instruction execution for debugging and performance analysis. Requires `feature opcodeprofiler on`.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `profiler opcode start` | | Start capture session, clear previous data | ✅ Implemented |
| `profiler opcode stop` | | Stop capturing, data remains accessible | ✅ Implemented |
| `profiler opcode pause` | | Pause capture (retain data) | ✅ Implemented |
| `profiler opcode resume` | | Resume paused capture | ✅ Implemented |
| `profiler opcode clear` | | Reset all counters and trace buffer | ✅ Implemented |
| `profiler opcode status` | | Show capture status and totals | ✅ Implemented |
| `profiler opcode counters [limit]` | `[N]` | Show top N opcodes by execution count (default: 50) | ✅ Implemented |
| `profiler opcode trace [count]` | `[N]` | Show last N trace entries (default: 100) | ✅ Implemented |
| `profiler opcode save <file>` | `<file-path>` | Export profiler data to YAML file | ✅ Implemented |

**Data Collected**:

- **Counters**: Execution count for each of 1792 unique opcodes (256 non-prefixed + CB/DD/ED/FD/DDCB/FDCB variants)
- **Trace**: Ring buffer (10,000 entries) with PC, prefix, opcode, flags, A register, frame number, t-state

**Example Usage**:

```bash
# Enable profiler feature
feature opcodeprofiler on

# Start capture session
profiler opcode start

# Run program / reproduce crash
resume
# ... execution ...
pause

# View top executed opcodes
profiler opcode counters 20

# View trace (crash forensics)
profiler opcode trace 50

# Export for analysis
profiler opcode save /tmp/profile.yaml

# Clear and restart
profiler opcode clear
```

**Output Format (counters)**:

```
Opcode Profile (capturing: YES, total: 15,234,567)
┌──────────────────┬───────────┬─────────┐
│ Opcode           │ Count     │ %       │
├──────────────────┼───────────┼─────────┤
│ LD A,(HL)   7E   │ 2,156,789 │ 14.15%  │
│ JP NZ,nn    C2   │ 1,023,456 │  6.72%  │
│ LD (HL),A   77   │   890,123 │  5.84%  │
└──────────────────┴───────────┴─────────┘
```

**WebAPI Endpoints**:

| Method | Path | Description |
| :--- | :--- | :--- |
| POST | `/api/v1/emulator/{id}/profiler/opcode/start` | Start capture |
| POST | `/api/v1/emulator/{id}/profiler/opcode/stop` | Stop capture |
| POST | `/api/v1/emulator/{id}/profiler/opcode/clear` | Clear data |
| GET | `/api/v1/emulator/{id}/profiler/opcode/status` | Get status |
| GET | `/api/v1/emulator/{id}/profiler/opcode/counters` | Get counters (JSON) |
| GET | `/api/v1/emulator/{id}/profiler/opcode/trace?count=N` | Get trace (JSON) |

**Python/Lua Bindings**: See [python-interface.md](./python-interface.md) and [lua-interface.md](./lua-interface.md).

#### 5.2 Memory Profiler Commands

The memory profiler tracks memory access patterns (reads/writes) across all 64KB address space. Requires `feature memorytracking on`.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `profiler memory start` | | Start memory tracking session | ✅ Implemented |
| `profiler memory stop` | | Stop tracking, data remains accessible | ✅ Implemented |
| `profiler memory pause` | | Pause tracking (retain data) | ✅ Implemented |
| `profiler memory resume` | | Resume paused tracking | ✅ Implemented |
| `profiler memory clear` | | Reset all counters | ✅ Implemented |
| `profiler memory status` | | Show tracking status | ✅ Implemented |
| `profiler memory counters` | `[space=cpu\|phys\|ram\|ram5] [start=N] [length=N\|end=N] [addresses=A,B,C-D] [view=top\|sparse\|dense] [kinds=rwx] [min=N] [limit=N]` | Per-address read / write / execute counters (`MemoryCounters`): the CPU's 64K, the whole physical array (every page, the cell's page named), all RAM or one page; a window, a list of cells, the touched cells or the heaviest ones. Default: the top 32 of `cpu`. All planes | ✅ Implemented |
| `profiler memory cell` | `<address> [space]` | One cell's counters | ✅ Implemented |
| `profiler memory watch add` | `<name> <start> <length> [callers] [values]` | Watch CPU addresses (`MemoryWatch`): reads, writes, executes, the PCs and the values. Counts while the session captures | ✅ Implemented |
| `profiler memory watch port` | `<name> <port> [mask] [callers] [values]` | Watch a partially decoded port: `mask` selects the address lines compared (`0x00FF`: the low byte; `0x1F` Kempston, `0xFE` keyboard) | ✅ Implemented |
| `profiler memory watch remove` / `clear` / `list` | `<name>` / - / - | Remove one, remove all, list with counts (`profiler memory watches` = list). Topic `debug.watches` pushes the totals | ✅ Implemented |

**Alias**: `profiler mem` is equivalent to `profiler memory`.

Every plane reaches the counters and the watches; the module page is
[memory-counters.md](../debugger/memory-counters.md):

| Plane | Counters | Watches |
| :--- | :--- | :--- |
| CLI | `profiler memory counters ...`, `profiler memory cell` | `profiler memory watch add\|port\|remove\|clear\|list` |
| Python | `memory_counters(space, start, length, addresses, view, kinds, min, limit)`, `memory_counter(address, space)` | `memory_watch_add`, `memory_watch_port`, `memory_watch_remove`, `memory_watch_clear`, `memory_watches()` |
| Lua | `memory_counters{...}`, `memory_counter(address [, space])` | the same names as Python |
| MCP | `analyze_performance` `memory_counters` | `analyze_performance` `memory_watch` (op add / remove / clear / list) |
| REST | `GET /profiler/memory/counters?space=&start=&length=&addresses=&format=top\|sparse\|dense\|binary&kinds=&min=&limit=` | `GET\|POST\|DELETE /profiler/memory/watches`, `DELETE /profiler/memory/watches/{name}` |
| WebSocket | `call` of the same routes | `call` of the same routes; topic `debug.watches` |

#### 5.3 Call Trace Profiler Commands

The call trace profiler records CPU control flow events (CALL, RET, JP, JR, RST, etc.) for debugging and analysis. Requires `feature calltrace on`.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `profiler calltrace start` | | Start call trace capture | ✅ Implemented |
| `profiler calltrace stop` | | Stop capture, data remains accessible | ✅ Implemented |
| `profiler calltrace pause` | | Pause capture (retain data) | ✅ Implemented |
| `profiler calltrace resume` | | Resume paused capture | ✅ Implemented |
| `profiler calltrace clear` | | Clear trace buffer | ✅ Implemented |
| `profiler calltrace status` | | Show capture status and buffer info | ✅ Implemented |

**Alias**: `profiler ct` is equivalent to `profiler calltrace`.

#### 5.4 Unified Profiler Control

Control all profilers (opcode, memory, calltrace) simultaneously for coordinated capture sessions.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `profiler all start` | | Start all profilers (enables features automatically) | ✅ Implemented |
| `profiler all stop` | | Stop all profilers | ✅ Implemented |
| `profiler all pause` | | Pause all profilers (retain data) | ✅ Implemented |
| `profiler all resume` | | Resume all paused profilers | ✅ Implemented |
| `profiler all clear` | | Clear all profiler data | ✅ Implemented |
| `profiler all status` | | Show status of all profilers | ✅ Implemented |

**Session State Model**:

```
┌───────────┐   start    ┌─────────────┐   pause   ┌────────────┐
│  STOPPED  │──────────▶ │  CAPTURING  │─────────▶│   PAUSED   │
└───────────┘            └─────────────┘          └────────────┘
      ▲                        │    ▲                  │
      │         stop           │    │                  │ resume
      └────────────────────────┘    └──────────────────┘
                               │
                         clear ▼
                        (reset data)
```

#### 5.5 Coverage Analyzer

Tracks which Z80 addresses have been executed — the basis for dead-code
detection and untested-path analysis. Built on the `coverage` analyzer
(`CoverageAnalyzer`); activate it, run the workload, then inspect executed
ranges and gaps.

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `coverage start` | `[--keep]` | Activate the coverage analyzer. `--keep` preserves previously collected ranges instead of starting clean. |
| `coverage stop` | | Deactivate the analyzer (collected data is retained). |
| `coverage clear` | | Clear all collected coverage data. |
| `coverage gaps [start] [end]` | `[<from> <to>]` | List executed ranges and unexecuted gaps within a window (default 0x0000-0xFFFF). |
| `coverage status` | | Show activation state, executed instruction count, and coverage statistics. |
| `coverage export [path]` | `[<path>] [--format skoolkit-map] [--start A] [--end B] [--merge]` | Write the executed instruction starts as SkoolKit's code execution map (`$HHHH` lines, for `sna2ctl.py -m` / `sna2skool.py -m`); no path: the map is returned. `--merge` adds the addresses of the map already at the path. REST/WebSocket `POST /coverage/export`, MCP `analyze_performance` `coverage_export`, Lua / Python `coverage_export`. Recipe: [SkoolKit code execution map](../../../../.recipe/analysis/code-coverage-and-analyzers.md#skoolkit-code-execution-map). |

#### 5.5a Analysis Layers (L0 access facts, L1 code behaviour)

Per-byte facts of how the program uses memory, recorded by the memory tracker at level `facts` on top of its
counters: the access kinds (`OpcodeFetch`, `OperandFetch`, `DataRead`, `DataWrite`, `StackRead`, `StackWrite`,
`BlockAccess`, `WrittenWhileCode`), the last reader and writer PC, the first and last frame, the smallest and largest
value written and how many distinct values (1, 2, 3+), and whether several instructions read or wrote the byte. One
core handler (`analysis::Execute`, `core/src/debugger/analyzers/analysis/analysiscontrol.h`) serves every plane; the
module doc is [analysis layers](../../analysis/analysis-layers.md).

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `analysis start` | `[facts\|counters] [z80\|physical] [record]` (or `level=`, `mode=`, `record=true`) | Switch on debug mode and memory tracking, set the level (default `facts`) and mode (default `z80`; `physical` keeps facts per RAM / ROM page, a page allocated when first touched, and no 64 KB Z80 table) and start a fresh session. `record` also starts a TTD recording (the input of `build`); 409 when it cannot start. |
| `analysis stop` | | Stop the session and the recording `record` started; the facts stay readable until the next start. |
| `analysis build` | `[frames] [from_frame=] [from_tinframe=] [to_frame=] [path=<file>] [wait=<ms>] [sessions=<list>] [ignore_readers=<ranges>]` | L1: capture the recording as a trace bundle (the recording stops), replay it on a muted analysis instance (a clone of the machine, never the live one) with per-instruction hooks, build the L1 structures. A job: `{job, state, bundle, progress, ready}`; `frames` caps the replay; `from_frame` / `from_tinframe` (an arrival's `frame` and `tinframe`) and `to_frame` (exclusive) build one window of the recording, one stage of a program that arrives in steps ([stages and windows](../../analysis/analysis-layers.md#stages-and-windows)); `path` writes the L1 JSON, `wait` (at most 30000 ms) blocks until the end; `sessions` (`current` and session files of `ttd dump`, comma separated) builds one L1 over several recordings of the program, `ignore_readers` (Z80 ranges) leaves a depacker's data reads out of the byte uses ([several sessions](../../analysis/analysis-layers.md#several-sessions)). 409 while a build runs or without a recording. Topics `analysis.progress` and `analysis.ready` report the job. |
| `analysis cancel` | | Cancel the running build; 409 when none runs. |
| `analysis status` | | State, level, mode, frame, bytes allocated, Z80 addresses touched, pages with facts. |
| `analysis explain <addr>` | `<addr> [page] [routine\|byte\|auto]` (`$80BC`, `#80BC`, `0x80BC`, `80BCh`, decimal, a label; page: index, `ram:N`, `rom:N`; `what=`) | `auto` (default): the L1 fact sheet of the routine holding the address when a build is ready (entries, callers, callees, time, reads / writes, loops, patterns, branches, at most 1 KB with at most 24 disassembly lines), otherwise the byte. `byte`: what L0 knows of one byte, as lines: kinds, last writer and the values, last reader, frames, counters, labels; refused (409) at level `counters`. `routine`: 404 when no routine holds it, 409 without an L1 build. |
| `analysis query` | `[kind] [range] [limit=<n>]` (or `kind=`, `range=`) | L2: the claims of the detectors (signatures, code map, text, init tables, pointer / handler tables, records, variables) that cover the range (hex `8000-83FF`, `$8000-$83FF`; default all memory): `kind` `all` (default), `conflicts` (pairs of clashing claims) or a region kind (`code`, `data`, `text`, `buffer`, `init_table`, `records`, `variable`, `pointer_table`, `handler_table`, ...); `limit` (default 200) caps the list, `truncated` says when it cut. One line per claim: range, kind, detector, confidence, status, label or title. 409 before an L1 build. |
| `analysis export <format>` | `<format> [path] [ranges=<r,...>] [width=<n>]` (`format=`, `path=`) | The L2 draft: `ctl` (SkoolKit control file for `sna2skool.py -c`), `skool` (a skool file that assembles relocatable: `@label` on referenced addresses, `@isub` where an operand points inside an instruction or names a page, `@keep` on constants equal to an address, ALIGN 256 and the ORG of a range start after the instruction before), `fields` / `geometry` (JSON: record field lists, graphics geometry), `layout` (zx-reaper `re/layout.mk` lines `REGION_START`, `SHIFT_END`), `symbols` (the unreal-asm symbol codec), `map` (one line per claim). `ranges` (comma separated, no overlap; default `4000-FFFF`) are the Z80 ranges written, `width` (1-64, default 8) the bytes per DEFB line; with `path` the file is written there, without it the answer carries it (`content`; the text up to 16 KB). |
| `analysis gallery` | `[kind] [<addr> [path]] [scale=<n>] [limit=<n>]` (`address=`, `kind=`, `path=`) | L2 graphics (fonts, sprites, tiles, screens and back buffers, level maps): without an address, the list with the geometry; with one (or a label), the region starting there (else covering it) drawn as a PNG from the memory at the end of the replay ([the gallery](../../analysis/analysis-layers.md#the-gallery)), zoomed `scale` (1-8, default 2) times; written to `path`, else base64 in `png`. 404 when no graphics region holds the address, 409 before an L1 build. |
| `analysis findings` | `[list\|add] [kind=] [status=] [range=] [limit=] [format=table\|markdown\|jsonl] [path=]` (add: `claim=`, `evidence=`, `by=`) | L3: the findings register, ids `F1..` in a fixed order, each with a status (observed, inferred, refuted, confirmed) and evidence ([findings](../../analysis/analysis-layers.md#findings-register)); markdown is zx-reaper's `re/findings.md`. 409 before an L1 build. |
| `analysis review` | `[next\|list\|show\|resolve] [<id>] [ok\|wrong\|skip] [label=] [title=] [comment=] [experiment=]` | L3: the review queue of the findings that need a decision, capped at 40 plus a summary; `next` gives an item's fact sheet (at most 1 KB), `resolve` writes the decision into the register and the draft export ([review queue](../../analysis/analysis-layers.md#review-queue)). |
| `analysis experiment` | `<spec.json\|{json}> [finding=<id>] [parallel=<n>] [keep_branches=asked\|observed\|all] [run=<id>]` (`spec=`, `path=`) | L3: pokes / registers / input, N frames, checks over memory, the screen, watches and new code, on muted clones from the recording; observed / refuted marks the finding. A spec with `keep_branch` (or `keep_branches`) is replayed afterwards as a TTD branch of this machine (created by `analyzer`, the run id `run`, its memory checks read back: `reproduced`) ([experiment runner](../../analysis/analysis-layers.md#experiment-runner)). |
| `analysis trace` | `<path> [from_frame=] [from_tinframe=] [to_frame=] [to_tinframe=] [max_cycles=] [kinds=in,out] [pc=8000-9FFF] [addresses=4000-5AFF]` (the last three a filter: only these records are written) | the CPU access trace of a window of the recording: every instruction (frame, T-state, registers) and every fetch, read, write and port access (address, value, T-state) after it, with the memory the window starts from, written to `path` for scripts (format: [access trace](../../analysis/analysis-layers.md#access-trace)); the window defaults to one frame, at most 3000; 409 with no recording or outside it. |
| `analysis cover` | `[budget] [per_branch=] [frames=] [parallel=] [limit=] [ranges=]` | L3: directed coverage: one-sided branches flipped by a held byte or a held key; flips are coverage findings and draft notes ([directed coverage](../../analysis/analysis-layers.md#directed-coverage)). |

All commands take `--json` for the fields. REST / WebSocket `call`: `POST /api/v1/emulator/{id}/analysis/start`
`{level?, mode?, record?}`, `POST .../analysis/stop`, `GET .../analysis/status`, `POST .../analysis/build`
`{frames?, from_frame?, from_tinframe?, to_frame?, path?, wait?, sessions?, ignore_readers?}`, `POST .../analysis/cancel`, `GET .../analysis/explain?address=&page=&what=`,
`GET .../analysis/query?kind=&range=&limit=`, `POST .../analysis/export` `{format, path?, ranges?, width?}`,
`POST .../analysis/gallery` `{address?, kind?, scale?, path?, limit?}`, `GET|POST .../analysis/findings`,
`GET|POST .../analysis/review`, `POST .../analysis/experiment` `{spec, path?, parallel?, finding?, keep_branches?, run?}`,
`POST .../analysis/cover` `{budget?, per_branch?, frames?, parallel?, limit?, ranges?}`, `POST .../analysis/trace`
`{path, from_frame?, from_tinframe?, to_frame?, to_tinframe?, max_cycles?, kinds?, pc?, addresses?}` (every answer
has `text`, the CLI's lines). MCP: one tool `analysis` {action, level, mode, record, frames, path, wait, address, page,
what, kind, range, limit, format, ranges, width, scale, op, id, verdict, label, title, comment, by, status, claim,
evidence, spec, experiment, finding, parallel, keep_branches, run, budget, per_branch, to_tinframe, max_cycles}; `build` waits 20 s by default; `gallery` with an address
answers the PNG as an image content block; its calls
are counted per action in `host.clients.mcp.tools`. Lua `analysis(action, opts)`, Python
`emu.analysis(action, **opts)`.

#### 5.5b CPU Time Profile

Where the CPU's T-states go per executed instruction and per routine, live on the running machine, with no recording,
no code map and no labels: routines are found from the CALL / RST / interrupt targets as they run and named by the
loaded labels, else `sub_XXXX`. One core handler (`profile::Execute`,
`core/src/debugger/analyzers/profile/profilecontrol.h`) serves every plane; the module doc is
[CPU time profile](../../analysis/cpu-profile.md).

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `cpuprofile start` | `[nostack] [beam] [noframes] [reset] [stream=<file>] [ring_kib=<n>]` (`stack=`, `beam=`, `frames=`) | Switch the profile on (the CPU held for the switch): the cells (executions and T-states per executed byte), with the call stack (default) the routines' self / inclusive time, entries, callers and attribution notes, `beam` the self time per 1/64 of the frame, the per-frame series ring (default on, `ring_kib` 64..262144, default 4096) and `stream` its JSONL file. A first start, `reset` or another `stack` setting starts a fresh window, otherwise the window goes on. |
| `cpuprofile stop` | | Switch it off; the counters stay readable. |
| `cpuprofile reset` | | A fresh window from now; the marks are dropped. |
| `cpuprofile mark <name>` | `<name> [drop]` | Copy the counters as the baseline `name` (at most 8); `since=<name>` reads the time after it. `drop` removes it (404 when there is none). |
| `cpuprofile status` | | Running or not, the settings, frames, T-states, instructions, acknowledges, routines found, pages, stack depth, discontinuities, the series' frames kept / streamed / lost, the marks. Polled: no hold, no copy. |
| `cpuprofile report` | `[<top>] [since=<mark>] [sort=self\|inclusive\|calls] [callers=] [beam=]` | The top (24) routines: self and inclusive T-states and share, entries by kind (call, rst, interrupt, dispatch, jump), callers, the attribution notes (JP entries and tail calls stay with the jumper, PUSH + RET dispatches, frames abandoned by SP moves, patched returns). |
| `cpuprofile frames` | `[<last>] [top=<n>]` | The per-frame series: the last (50) frames, each with its T-states and the top (8) routines' self / inclusive; 409 with the series off. |
| `cpuprofile export <format>` | `<kit\|json\|instructions\|entries\|sym\|ann\|folded\|speedscope> [path] [since=<mark>]` | `kit`: the subset of L1's `l1.json` the case kit's figure scripts read (`kit/fig_budget.py`); `json`: the same as the profile's own format (on TS-Conf with the DRAM reads, writes and cache hits per instruction); `instructions`: a text table per executed instruction (on TS-Conf with the DRAM columns per execution); `entries`: the routine entries found (JSON); `sym` / `ann`: `name = $ADDR` lines / an `.ann` seed. Written to `path`, else in `content`. |

All commands take `--json` for the fields. REST / WebSocket `call`: `POST /api/v1/emulator/{id}/cpuprofile/start`
`{stack?, beam?, frames?, ring_kib?, stream?, reset?}`, `POST .../cpuprofile/stop`, `POST .../cpuprofile/reset`,
`POST .../cpuprofile/mark` `{name, drop?}`, `GET .../cpuprofile/status`, `GET .../cpuprofile/report?since=&top=&sort=&callers=&beam=`,
`GET .../cpuprofile/frames?last=&top=`, `POST .../cpuprofile/export` `{format, path?, since?}` (the reads also take a
POST with a body; every answer has `text`, the CLI's lines). WebSocket topic `debug.cpuprofile` (the totals). MCP:
`analyze_performance` action `cpuprofile` {op, stack, beam, series (= frames), ring_kib, stream, reset, name, drop,
since, top, sort, callers, last, format, path}. Lua `cpuprofile(op, opts)`, Python `emu.cpuprofile(op, **opts)`.

#### 5.5c Section Timer

How long a piece of code takes, every pass, while the machine runs at full speed: an entry marker and one or more
exit markers per section, exec taps on them (the machine never stops for a marker), the CPU's `int_accept` /
`int_return` events for the interrupts. A pass's gross time is exit minus entry in global CPU T-states (the closed
frames, each at the length it ran at, + T in the frame: a pass may cross frames and a speed change, contention and
waits included; `frame-t T` brings back the old frame x T + T-in-frame clock); net is the gross minus the
interrupts that ran inside it (from the acknowledge to the end of the return). A section with no exit
(`name=ENTRY:`) is a **period**: each visit of its entry closes the previous turn and opens the next (one turn of a
main loop, interrupts included). Each section has a **budget**: `@T` after it (`Work=#8001:#8005@20000`), or the
frame as the machine runs it when the pass closes (turbo followed); `over_budget` counts the passes longer than it.
The **median and p95** (gross and net) are computed when the results are read, from the kept passes:
`percentiles.basis` is `all` while the ring holds every pass of the section, `last` (with `passes`) once it dropped
some. One core class
(`SectionTimerAnalyzer`, `core/src/debugger/analyzers/sectiontimer/sectiontimeranalyzer.h`) serves every plane;
the module doc is [Section timing](../debugger/breakpoints-and-traces.md#10-section-timing), the agent recipe
[`.recipe/analysis/section-timer-markers.md`](../../../../.recipe/analysis/section-timer-markers.md).

**The feature.** The timer lives behind the feature `sectiontimer` (alias `st`, off by default): `feature sectiontimer
on` starts it with the default markers and says which opcode markers are on (or why none), `off` stops it and frees
all its memory. While it is off every command below but `stop`, `clear`, `status`, `result` and `markers` is refused
naming the feature (REST 409).

**Opcode markers.** The code marks a section itself with an `LD r,r` of one register (a no-op): by default `op1` =
`LD B,B` (#40) start / `LD C,C` (#49) end and `op2` = `LD D,D` (#52) / `LD E,E` (#5B). They are on unless the spec
says `no-opcodes` (REST / MCP / Lua / Python `opcodes: false`); `opcodes PAIR[,PAIR]` names other pairs from #40 #49
#52 #5B #64 #6D #7F (or the registers b c d e h l a), each opcode once, `[name=]START:END`. Sprinter (its PLD
accelerator takes these opcodes as commands) and ZX Spectrum Next never get them: asking is refused with the reason;
address pairs still work there. Address pairs and opcode markers time side by side.

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `sectiontimer start` | `[SECTION ...] [break-if [net:]NAME<op>T] [extra A,B] [recursive] [frame-t T] [capacity N] [stack] [no-opcodes \| opcodes PAIR[,PAIR]] [spans FILE]` | Arm the markers; a timer already running is replaced and the results start afresh. The answer's last line says which opcode markers are on. `stack` keeps the top 8 stack words at each pass's start. `SECTION` = `NAME` (the labels `NAME` and `NAME.End`), `name=ENTRY:EXIT[,EXIT]` (labels or numbers `#8000`, `$8000`, `0x8000`, `32768`) or `name=ENTRY:` (a period), each optionally `@T` (a budget; default the frame); none = every label `X` that has an `X.End`. `spans FILE` adds the spans of an Inspeccy span statistics file (`{"version":1,"spans":[{name, start, end?, budget_cycles?}]}`, a location `{"pc": N \| "$hex"}` or `{"symbol": NAME}`; no `end` = a period; a `page` is refused); `notes` in the result says what differs: a second visit to a span's start while it is open restarts the pass here (counted in `dropped`), Inspeccy keeps it open. `break-if` (repeatable) pauses at the exit of a pass that meets it (op `>` `<` `>=` `<=` `==` `!=`, `net:` compares the net time). `extra` = taps with no action; `recursive` nests an entry of an open section instead of dropping the open pass; `frame-t` = T-states a frame for the clock (default the machine's); `capacity` = passes kept one by one (default 100000; the statistics count them all). A spec that does not resolve leaves a running timer as it was. |
| `sectiontimer stop` | | Disarm the markers; the results stay. |
| `sectiontimer clear` | | Drop the results; a running timer goes on measuring. |
| `sectiontimer status` | | A line per section: entry..exit (`loop` for a period), count, min, median, p95, avg, max, net max, interrupted passes, the max as % of the budget, the passes over it; then a line per section with its budget (and what the percentiles cover when the ring dropped passes); the unpaired markers (exits with no entry, passes left without their exit, open now) and the pass a break condition stopped at. Any time, running or paused. |
| `sectiontimer result` | `[offset] [limit]` | The same as JSON with the kept passes `[name, frame, t, elapsed, net, interrupts, sp, pc, tinframe(, [8 stack words])]` (`pc` the start marker's address, `tinframe` t in TTD time: `ttd seek <frame> <tinframe>` lands at the pass's start), oldest first, from `offset` (at most `limit`, default 1000, at most 10000 a call); `passes_total`, `passes_kept` (the ring of the last `capacity`), `passes_overwritten`, `first`, `opcode_markers`. |
| `sectiontimer markers` | | The marker pairs now, address and opcode, with their names, and the opcode markers' line. |
| `sectiontimer add` | `name=ENTRY:EXIT[,EXIT]` | Add an address pair, also while the timer runs. |
| `sectiontimer add-op` | `[name=]START:END` | Add an opcode pair (named `opN` without a name). |
| `sectiontimer update` | `NAME PAIR` | Replace the pair `NAME` (same kind); its results are dropped, the others stay. |
| `sectiontimer remove` | `NAME` | Remove the pair with its results. |
| `sectiontimer opcodes` | `on\|off` | Switch the opcode markers off (their pairs are kept) or on again (those pairs, else the default ones). |

The state machine: an entry pushes a pass; an entry of a section that is still open means the open pass left
without its exit (a jump out): it and the passes above it are dropped (`recursive` nests instead); an exit closes the
innermost open pass of its section and drops the passes above it; an exit with no open pass is an orphan once the
section was entered. A break condition stops the machine before the exit's instruction, with the registers of the
slow pass; going on from there does not count the exit again. Like a breakpoint, it stops the machine's own run,
`steps` and `run_until` / `run_until_pc` with `breakpoints: true`; `run_frames` skips breakpoints, so it measures
and runs on (and `stopped` stays as it was: only a stop that took place is recorded). Every change is a WebSocket
event on `debug.events`: `section_timer_started`, `section_timer_stopped`, `section_timer_cleared`,
`section_timer_markers` (a live edit), and `section_timer_break` {condition, section, frame, t, elapsed, net,
interrupts} at a stop, before its `paused`.

REST / WebSocket `call`: `PUT /api/v1/emulator/{id}/feature/sectiontimer {enabled}` (the answer adds `detail`, the
opcode markers' line also in `message`, and `active`, `pairs[]`, `opcode_markers` {enabled, allowed, reason, pairs,
text}); `POST /api/v1/emulator/{id}/section-timer` `{action: start|stop|clear, sections?, break_if?, extra?,
recursive?, frame_t?, capacity?, stack?, opcodes?, opcode_pairs?, spans_file?}` or a live edit `{action: add, kind:
address|opcode, pair}`, `{action: update, name, pair}`, `{action: remove, name}`, `{action: opcodes, enabled}` (409
while the feature is off, 400 with the reason when the spec or the edit does not resolve; answers the results
without the passes and `text`: on start the opcode markers' line first, on an edit the pairs), `GET
.../section-timer?offset=&limit=&text=` (`feature`, `active`, `frame_t`, `capacity`, `stack`, `sections[]` {name,
kind, text, entry + exits + period or start_opcode + end_opcode, budget (T or "frame"), median, p95, net_median,
net_p95, percentiles {basis: all | last, passes}, max_pct, median_pct, p95_pct (of budget_t), budget_t (the budget
the last pass was checked against), over_budget, max_tstate_abs (the worst pass's start on the timer's clock), count,
min, max, avg, net_min, net_max, net_avg, interrupted, last, max_frame, max_t, max_tinframe, max_pc, starts (the
first 8 distinct addresses its passes started at)}, `passes[]` oldest first, `first`, `limit` (at most 10000), `passes_total`,
`passes_kept`, `passes_overwritten`, `hits`, `orphan`, `dropped`, `open`, `stopped` {condition, section, frame, t,
elapsed, net, interrupts, sp, pc, tinframe} or null, `opcode_markers`, `notes`), `GET .../section-timer/markers` (`feature`, `active`,
`pairs[]`, `opcode_markers`, `text`). MCP: `emulator_manage` action `feature` {name: sectiontimer, enabled} (the
text adds the opcode markers' line); `analyze_performance` action `section_timer` {op: start / stop / clear / status
/ markers / add / update / remove / opcodes, sections, break_if, extra, recursive, frame_t, capacity, stack, opcodes,
opcode_pairs, spans_file, kind, pair, name, offset, limit}; status answers the table, offset / limit add the passes; op opcodes
takes `opcodes: true|false`. Lua `feature_set("sectiontimer", true)` (true and the opcode markers' line),
`feature_detail(name)`, `section_timer_start{sections = {...}, break_if = {...}, stack = true, opcodes = false,
opcode_pairs = {...}, spans_file = "...", ...}` (the results, or nil and the reason), `section_timer_stop()`, `section_timer_clear()`,
`section_timer_result([offset [, limit]])`, `section_timer_text()`, `section_timer_json([offset [, limit]])`,
`section_timer_markers()`, `section_timer_add("address"|"opcode", PAIR)`, `section_timer_update(NAME, PAIR)`,
`section_timer_remove(NAME)`, `section_timer_opcodes(on)` (true, or nil and the reason). Python
`emu.feature_set("sectiontimer", True)`, `emu.feature_detail("sectiontimer")`,
`emu.section_timer_start(sections=[...], break_if=[...], extra=[...], recursive=False, frame_t=0, capacity=100000,
stack=False, opcodes=None, opcode_pairs=[], spans_file="")` (ValueError with the reason), `emu.section_timer_stop()`,
`emu.section_timer_clear()`, `emu.section_timer_result(offset=0, limit=1000, text=False)`,
`emu.section_timer_markers()`, `emu.section_timer_add(kind, pair)`, `emu.section_timer_update(name, pair)`,
`emu.section_timer_remove(name)`, `emu.section_timer_opcodes(enabled)` (ValueError with the reason).

#### 5.6 AY Register Log

Records every access to the AY-3-8910 register interface (ports 0xFFFD /
0xBFFD) — the register sequence needed to replay or rip music. Built on the
`aylog` analyzer (`AYLogAnalyzer`).

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `aylog start [N]` | `[capacity]` | Start logging AY register accesses (default capacity 4096 entries; oldest entries are dropped when full). |
| `aylog stop` | | Stop logging (log is retained). |
| `aylog clear` | | Clear the log. |
| `aylog dump [N]` | `[count]` | Show the last N entries (default 16): frame, t-state, PC, port, chip, register, value, and decoded access type (`select`/`switch`/`write`). |
| `aylog status` | | Show logging state, entry count, capacity, and dropped-entry count. |

#### 5.7 Audio Capture

Captures the emulator's audio output (stereo, 16-bit) for a fixed duration,
with live level statistics and WAV export. Built on the `audiocapture`
analyzer (`AudioCaptureAnalyzer`).

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `audiocapture start <s>` | `<seconds>` | Capture `<seconds>` of audio from now. |
| `audiocapture stop` | | Stop capture (samples are retained). |
| `audiocapture clear` | | Discard captured samples. |
| `audiocapture result` | | Show sample count, duration, and per-channel peak/RMS levels. |
| `audiocapture save <file>` | `<path.wav>` | Export the captured audio as a 16-bit stereo WAV file. |

#### 5.8 Video Recording

Records the emulator screen to a video file. Built on the recording
subsystem (`RecordingManager`); requires a build with `ENABLE_RECORDING`
(otherwise the CLI reports that recording is not compiled in).

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `videorecord start [format] [file]` | `[h264\|h265\|vp9\|gif\|rawvideo] [path] [--preset NAME] [--mode single\|multi\|audio] [--container EXT] [--fps N] [--scale N] [--region full\|screen] [--audio-rate N\|auto] [--audio CODEC] [--video-bitrate KBPS] [--audio-bitrate KBPS] [--profile native\|1080p\|1440p\|4k] [--acceleration auto\|hardware\|software]` | Start recording. Default format `gif`, video only; `--preset` takes one of the core's presets (below; what the command line names wins); `--mode multi` records an audio track per fitted sound source (master first), `--mode audio` audio only (`wav`, `flac`, `mp3`, `ogg`, `m4a`; `split`, a track per AY channel, is not implemented: 501); `--region` `full` (default) records the whole frame with its border, `screen` the working picture (the file keeps the size of the working window at the start, a window that changes later is scaled into it with its aspect kept and black bars); `--audio aac` adds the sound track (see below). Default output file under the system temp directory (`--container`, else the format's: `.mp4` for h264/h265, `.webm` vp9, `.avi` rawvideo). |
| `videorecord toggle` | | Stop a running recording, else start one (the `cap.record_toggle` action). |
| `videorecord presets` | | The core's presets: `gameplay` (Gameplay (MP4): H.264 + AAC, 2x), `music` (Music (FLAC): audio only), `audio` (Audio Only (WAV): PCM), `gif` (GIF Animation), `hq` (High Quality (MKV): H.265 + FLAC, 2x), `multitrack` (Multi-Track (MKV): H.264 + a FLAC track per source). The Qt Tools > Quick Record menu shows the same ones. |
| `videorecord stop` | | Stop recording and finalize the file. |
| `videorecord pause` | | Pause recording. |
| `videorecord resume` | | Resume a paused recording. |
| `videorecord status` | | Show recording state, output file, frames, region, output profile, acceleration, video codec and the audio track (codec, rate, channels, samples and seconds recorded). |

One layer for every plane: `capture::RecordingControl` (`core/src/emulator/capture/recordingcontrol.h`) takes the
same option names on the CLI, `POST /api/v1/emulator/{id}/video/record` (`action` start / stop / pause / resume /
toggle / status, `preset`, `mode`, `container`, ...; `GET /api/v1/recording/presets` lists the presets), MCP
`capture_media` (`record_start` with `preset`, `container`, `record_mode`; `record_presets`), Lua
`video_record(action, opts)` / `recording_presets()`, Python `emu.video_record(action, opts)` /
`unreal_emulator.recording_presets()` and the catalogue actions `cap.record_toggle` / `cap.record_pause` / `cap.record_start` / `cap.record_stop`; the
WebSocket `call` of the route, the topic `cap.record` (recording, paused, video, audio_only, frames, seconds, bytes,
output) pushes the state.

**Sound track**: `--audio CODEC` records the emulated sound with the picture (the default is video
only). The codec must fit the file's container: `.mp4` aac/mp3/opus/flac, `.mov` aac/mp3/pcm_s16le,
`.mkv` any of aac/mp3/opus/vorbis/flac/pcm_s16le, `.webm` opus/vorbis, `.avi` aac/mp3/pcm_s16le. A GIF
has no audio track, so `gif` + `--audio` is refused. On macOS h264/hevc + aac in `.mp4`/`.mov` uses
the native encoder; every other combination needs ffmpeg. The WebAPI (`"audio"`), MCP
(`capture_media record_start` `audio`), Lua and Python (`audio` option) follow the same rules.
Example: `videorecord start h264 scratch/run.mp4 --scale 2 --audio aac`.

**Output profiles (1080p / 1440p / 4K)**: `--profile 4k` (WebAPI/MCP/Lua/Python `profile`) records a fixed
3840x2160 frame (`1080p` 1920x1080, `1440p` 2560x1440; aliases `uhd` / `2160p`). The picture is fitted into it
with its aspect kept - as large as the frame allows (a 4:3 picture takes the full height of the 16:9 frame:
352x288 -> 2640x2160, bars left and right), centered, black bars - and sampled nearest neighbor, nothing is blurred
(the algorithm of the emulator window, which samples with Nearest; at a factor that is not whole, source pixels are
k and k+1 output pixels wide, an exact multiple such as 1080p in 4K is exact blocks). `native` (the default) keeps the old behavior (picture x `--scale`).
A fixed frame takes **h264 or h265 only**, in any container (mp4/mov: native macOS encoder; mkv and the rest:
ffmpeg); `--scale` is ignored; the default video bitrate of 4k is 35000 kbps; the other formats are refused
(`400` on the WebAPI) with the reason. `--acceleration auto|hardware|software` (alias `gpu` / `cpu`) picks the
encoder: `auto` a GPU encoder (VideoToolbox, NVENC, QuickSync, VA-API, AMF) when the machine has one,
`hardware` GPU only (the start fails without one), `software` libx264 / libx265 through ffmpeg even when a GPU
encoder exists. Both choices are reported by `videorecord status` / `GET /video/record/status`
(`profile`, `acceleration`). The Qt app has them in the Tools > Video Recording... dialog and on the recording
toolbar; the videowall records its wall with the same profiles. Example:
`videorecord start h264 scratch/wall.mkv --profile 4k --acceleration software`.

**Audio rate**: `--audio-rate N` (one of 44100, 48000, 88200, 96000, 176400, 192000)
pins the core audio rate before the first sample is stamped, so the whole
recording is made at that rate; `auto` releases the pin (the rate then follows
the resolution chain — see section 7: connected device rate > `[SOUND] CoreRate`
> 44100). The pin applies at the next frame boundary: the command waits up to
1 s and fails with a clear message if the emulator is paused, so a file can
never be silently mislabeled. The same switch exists as `setting audio_rate`,
WebAPI `PUT /settings/audio_rate`, Lua/Python `set_audio_rate` and the Lua
`video_record` `audio_rate` option.

#### 5.9 Temporal Effects (ZX DLSS De-flicker)

Some ZX Spectrum programs show more colors by switching two pictures every
frame (a "gigascreen" or flicker effect). On a modern display this flickers;
the ZX DLSS de-flicker blends such frames into one steady picture. It runs on
every emulated frame just before the frame is shown.

To decide how to blend a frame the algorithm looks at the frames that follow
it, so while it is on the picture is shown a few frames later. The sound is
delayed by the same extra amount so picture and sound stay in sync. Example:
`mod-tpgwafsd` (the default) needs a 7-frame video delay; with the default
A/V delay of 2 frames the sound is delayed by 5 more frames (about 100 ms at
50 frames per second). Emulation itself is not delayed: only what you see and
hear.

| Command | Arguments | Description |
| :--- | :--- | :--- |
| `video temporal` / `video temporal status` | | Show the selected algorithm, whether it runs, the video and audio delay it causes, frame counters and processing time. |
| `video temporal list` | | List the algorithms that can be switched on (the default is `mod-tpgwafsd`). |
| `video temporal <algorithm>` | algorithm name | Switch the de-flicker on with that algorithm. An unknown name is an error that lists the valid ones. |
| `video temporal off` | | Switch the de-flicker off (the delays return to the normal A/V delay). |

#### GUI window display settings

How the unreal-qt window draws the picture: the View menu's GPU acceleration, CRT effects and profile, temporal
blending (gigascreen smoothing, the window's own, apart from ZX DLSS) with its frames, weights and decay, full screen
and the window scale, the toolbar and status bar, the HUD with its theme and notice categories, the on-screen keyboard
and its picture, the ZX Next layers window. The window belongs to the front end: the GUI registers it with the core
(`WindowView`), the core has no UI dependency. Headless there is no window and every surface answers `no-window`. The
settings are the window's, whichever instance it shows; screenshot `source=window` shows their effect. They persist
across sessions (QSettings `View/*`; `UNREAL_QT_VIEW_SETTINGS=off` neither reads nor writes them). The overscan frame
and its viewport do not: they are the machine's, off on every new Pentagon.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `video window` / `video window status` | | Show the settings. | ✅ CLI, REST, WebSocket, Lua, Python, MCP |
| `video window <key>=<value> ...` | `gpu`, `crt`, `blending`, `fullscreen`, `integer_scale` (any window size: the picture at the largest whole multiple of device pixels that fits, black around it; default on), `toolbar`, `status_bar`, `hud`, `osd_keyboard`, `next_layers` = on / off; `renderer` = gl / vulkan (one of `renderers`: re-creates the GPU screen, the other settings carry over; not offered: unavailable); `crt_profile` = one of `crt_profiles` (none, basic, ..., shader:<name>: a libretro preset or a custom shader, GPU only); `blending_frames` = 2..5; `blending_weights` = equal / exponential; `blending_decay` = 0.1..0.9 (exponential: each older frame's share of the newer one); `smooth_motion` = off / blend / interpolate / interpolate-lite / auto (interpolate-lite: the cheap interpolation for a machine the full one is too slow on, about 1 / 30 of its time on one thread; auto: View > Video Synchronization, interpolate only while the display has neither VRR nor a fitting rate) and `effects_device` = gpu / cpu (the shown instance's `[VIDEO] SmoothMotion` / `EffectsDevice` until it restarts; frame presenter design, section 4.3-4.5); `present_policy` = auto / vrr / vsync (the shown instance's `[VIDEO] PresentPolicy`: the native presenter shows each frame at its own time or on the refresh grid, at once; `UNREAL_PRESENT_POLICY` overrides it); `display_rate` = keep / match (the shown instance's `[VIDEO] DisplayRate`: with `match`, while the emulator is the active application, the display under the window runs its mode at the same resolution whose rate fits the machine's, e.g. 50 Hz for a 48.83 Hz Pentagon on a 60 Hz monitor; its own mode back on focus loss, another display, `keep` and quit; macOS and Windows; frame presenter design, section 4.7); `lip_sync_offset_ms` = -200..200 (the shown instance's `[VIDEO] LipSyncOffsetMs`, added to every frame's target time from the next frame, positive = the picture later); `view` = full / screen / content (which part of the frame the window shows, see below); `scale` = 1..4; `hud_theme` = one of `hud_themes`; `hud_notice.<id>` = on / off (ids of `hud_notices`); `osd_keyboard_picture` = one of `osd_keyboard_pictures`; `osd_keyboard_style` = photo / schematic / hybrid; `next_layers_mode` = layers / composed / winner; `next_layer.<ula\|layer2\|tilemap\|sprites>` = on / off | Change any of them, the way the View menu does (its checks follow). `gpu` re-creates the screen and carries the other settings over; a profile other than `none` switches CRT on, `none` switches it off; `scale` leaves full screen and fits the window to the picture; full screen follows after the window system's transition. | ✅ CLI, REST, WebSocket, Lua, Python, MCP |
| `video window crt_params` | `[<name>=<value> \| <name>+=<steps> \| <name>-=<steps> \| reset \| reset=<name> ...]` | The active CRT profile's parameters: list them, set one (clamped to its range), move one by a dial's steps (its own step), reset all or one. A libretro preset (`shader:crt-geom`, ...) has its own (its `preset.json`, 3..177); `basic` and a custom shader take the built-in ones (`curvature`, `corner_radius`, `scanline_weight`, `bloom_strength`, `bloom_radius`, `saturation`, `brightness`, `contrast`, `gamma`); `none` and the beam models (`crt-lottes`, ...) have none. A preset's values are kept per preset across a GPU switch and in the settings. | ✅ CLI, REST, WebSocket, Lua, Python, MCP |

Fields: `backend` (`gpu` / `software`), `gpu_available`, `gpu`, `renderer` (`gl` / `vulkan`, View > Renderer as
asked, kept across sessions; `UNREAL_RENDERER` overrides it at start), `renderers` (offered: `gl`; `vulkan` in a build
with it, Linux by default, on a hardware Vulkan 1.3 GPU), `renderer_active` (what the GPU screen draws with now; `""`
the software screen; `gl` under `vulkan` after a fall back), `crt`, `crt_profile`, `crt_profiles` (offered),
`blending`, `blending_frames`, `blending_weights`, `blending_decay`, `smooth_motion`, `effects_device`, `present_policy`, `display_rate`, `lip_sync_offset_ms`, `present` (how
the frames reach the screen: `presenter` metal / dxgi / gl-timed (Linux: a thread swaps GL at the frame's time) /
vulkan (the Vulkan renderer's swapchain, `UNREAL_RENDERER=vulkan`) / gl / software, `fixed_display`, `vrr` (each frame at its own time, else on the refresh grid), `vrr_support` {`state`
yes / no / unknown, `reason`: X11 RandR `vrr_capable` and a fullscreen window, unknown on Wayland and Windows}, `sync` {mode: off / vrr / display_rate / interpolate, reason: why the steps before
it are not} (View > Video Synchronization's step in effect), `refresh_hz` {min, max}, `clock` (what timed the frame
on screen: `audio` when its sound is heard, `emulated` with no audio device delivering, `latch` in turbo or under the feature `lowlatency`, `none`),
`low_latency` (the frame on screen shown at once by `lowlatency`: `error_ms` is then its way from the hand-over to the
screen, `late` and `lead_ms` judge nothing), `timed_at` (`screen`: a native presenter's screen times; `paint`: the
software screen's paints of new frames, `presented` / `dropped` / `error_ms` from them, not the screen; `""`: none),
`timing` {`delay_clamped` (the frame timed last: its sound comes later than the screen holds its frames, a long audio
path such as a Bluetooth headset or a large lip-sync trim, so it is due `max_delay_ms` after its frame's end and the
picture leads its sound; the one-line summary says so), `max_delay_ms` (9 frames), `clamped_frames`, `early`
(refreshes that found no frame due yet: start up), `carried` (steps of the frames' clock carried and paid back by
0.2 ms a frame: a device came or went, an underrun), `cuts` (breaks of the frame sequence: a pause, a seek, turbo),
`carry_ms` (the carry being paid back now)}, `presented`, `shown`, `dropped`, `late` (a refresh late after its own time; presents at once, the low-latency ones, are not counted), `beat` {`frames` judged, `off`: on screen for a refresh count
outside floor / ceil of their span over the refresh, a refresh missed, a frame held or never shown}, `lead_ms`,
`error_ms` {p50, p99, max}, `sound_offset_ms` {p50, p99: screen time minus the picture's sound, the lip-sync trim
taken out}, `gpu_wait_ms` {p50, max}: the native presenter's last 600 presents (the beat since the start); `gpu_ms` {`smooth`, `smooth_cpu`, `picture`: {p50, max over the last 600, `longest` since the GL context was made, `measured`}: `smooth` the GPU time of smooth motion's passes alone (timer-query segments, the CPU's work between them left out), `smooth_cpu` its whole refresh on the CPU's clock (the readback waits included), `picture` the GPU time of the picture (CRT composition, beam model, custom shader or preset), a pass over 100 ms logged; where GL has no timer (macOS reads 0) `smooth` and `picture` stay `measured` 0; `smooth` {`mode` in effect, `device`, `game`, `frames`, `pictures`,
`renders`, `blended`, `interpolated`, `motion_fields`, `on_device`, `held_flicker`, `lite` (interpolated pictures the cheap interpolation drew: `interpolate-lite`, or the step down), `stepped_down` (the interpolation's pictures came a refresh late too often on this machine, 4 of 20: the cheap interpolation instead, until the settings are set again), `too_slow` (the cheap interpolation's pictures were late as well, or it was the mode chosen: blended instead; `mode` says what draws), `behind` (refreshes its newest frame was two or more behind the frame due: that frame was shown as it is), `starved` (frames due with no next frame yet: the lead, the lip-sync trim or the core's delay used up the look-ahead, the picture repeats)}; `display` {`state` keep / matched / unchanged, `reason` (why unchanged), `hz` the display's rate now, `original_hz` its own, `machine_hz` the machine's own frame rate: its frame length at its CPU clock, 48.83 on a Pentagon}), `emulator` (the instance the window shows),
`fullscreen`, `view` (`full`) with `views` (`full`, `screen`, `content`), `scale` (1..4 while the window is fitted to the picture, 0 when resized by hand, maximized or full
screen; on a scaled desktop - Windows at 125 % / 150 %, a Retina Mac - a scale is the nearest whole number of device
pixels per picture pixel, a tie rounded up: at 125 % 1..4 draw 1, 3, 4, 5, at 150 % 2, 3, 5, 6, so every column is
alike), `integer_scale` (View > Scale > Integer Scaling, on by default and kept in the settings: any other window size -
maximized, full screen, resized by hand - shows the picture at the largest whole multiple of device pixels that fits,
black around it, as the original Unreal Speccy does; off: the picture fills the window, its pixels a device pixel apart
in width), `toolbar`, `status_bar`, `hud`, `hud_theme`, `hud_themes` (`dark_glass`, `retro_zx`, `cyberpunk`,
`amber_crt`, `emerald_crt`, `light_modern`), `hud_notices` ({id: shown}, the 22 categories of View > HUD
Notifications: `ram-page`, `rom-page`, `screen-page`, `audio-beeper`, ..., `breakpoints`, `file-loading`),
`osd_keyboard`, `osd_keyboard_picture`, `osd_keyboard_pictures` (the shown machine's: Pentagon `pentagon` /
`pentagon2plus`, the PC clones a PC keyboard and `zxmatrix`, ...), `osd_keyboard_style`, `osd_keyboard_styles`
(`photo`, `schematic`: flat and outlined, `hybrid`: the photo's keys on a flat case with a tag on each combination
key, EDIT `CS+1`; one style for every model), `next_layers`, `next_layers_mode`,
`next_layers_shown` ({ula, layer2, tilemap, sprites}). CRT parameters: `profile`, `kind` (`preset` / `profile` /
`none`), `parameters` [{`name`, `description`, `value`, `initial`, `minimum`, `maximum`, `step`}]. Errors:
`bad-parameter` (an unknown key or value; an unknown profile, theme, notice, picture or parameter lists the offered
ones), `unavailable` (`gpu=on` on a host without OpenGL, a shader without the GPU, a keyboard picture on a machine
without one, a parameter of a profile without parameters), `no-window`. The same as WebAPI `GET` / `PUT
/api/v1/emulator/{id}/video/window` (also `hud_notices: {id: bool}` and `next_layers_shown: {name: bool}` objects) and
`GET` / `PUT /video/window/crt_params` (`{values: {name: number}, steps: {name: steps}, reset: true | name | [names]}`),
`POST /video/window/crt_params/reset`, the WebSocket `call` of them, Lua and Python `window_display()` /
`window_display_set(...)` / `window_crt_params()` / `window_crt_params_set(...)`, MCP `capture_media`
`window_display` / `window_display_set` / `window_crt_params` / `window_crt_params_set`. The catalogue's
`video.*`, `view.*`, `hud.*`, `osd.keyboard_picture` and `osd.keyboard_style` actions (§16) change the same settings; the readouts
`video.window` and `video.crt_params` show what the window published.

**`view`: which part of the frame the window shows.** Every picture is drawn fitted by height, aspect kept (bars at the
sides when the window is wider), in the CRT's shape (`DisplayGeometry::WindowAspect`). `full` (the default) shows the
whole frame with its border. `screen` shows the working picture the frame's geometry names (`screen_window` of
`capture/screen`): the 256x192 paper of a Spectrum, and the whole picture in a mode that has no border (the ZX Next's
320x256 grid with Layer 2 at 320x256 or 640x256, an FT812 card's picture). `content` cuts further to what the layers draw: on a ZX Next
the bounding box of the clip windows of the layers that are on (the ULA and LoRes cut to the paper, Layer 2, the
tilemap, the sprites when one shows; a game that clips everything to x 8..247, y 8..183 shows 480x352 of the 720x576
frame, no black around it), on every other machine the same as `screen`. The cut follows the frame it came with, so
a mode switch or a program that moves its clip window changes it at once; `content` moves with the program's clip
registers, so a game that animates them moves the picture too. unreal-qt keeps the choice in its settings (View >
Picture) and the Steam Deck client has it as `--view` and a button (router action `view.next`, the Up arrow).

#### GUI window recording

The picture as the unreal-qt window draws it (CRT shader and all, no HUD), the on-screen keyboard lighting the keys the
machine holds next to it, and the machine's sound, to a full-colour file through ffmpeg (ProRes 4444 `.mov` or H.264
4:4:4 `.mp4`: a CRT mask a pixel wide survives; on a Mac `hardware=on` uses the project's VideoToolbox encoder instead). On a Mac with the GL window and the hardware encoder, the GPU composes each
file frame straight into the encoder's IOSurface buffer (no read back, no CPU copy), the `scale` blocks and a fit to
the frame included, the window shown, minimized or covered alike; the keyboard is drawn over it on the CPU; elsewhere (Vulkan, the software
screen, ffmpeg) the frame is read back and composed on the CPU. The clock is the machine's: one video frame per emulated frame at its
rate (48.828 fps on a Pentagon), each with the samples it mixed, so picture and sound stay together whatever the host's
load. A paused machine stepped with `record frames` gets every frame; a running one repeats the picture for frames the
window skipped. The keyboard and the sound are delayed by the window's present delay (A/V sync, ZX DLSS look-ahead), so
a key lights, clicks and draws in one frame. GUI only: headless every surface answers `no-window`; needs `ffmpeg` on
the host. Recipe: [.recipe/media/window-recording.md](../../../../.recipe/media/window-recording.md).

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `video window record` / `video window record status` | | The recording: on or off, the file, its frame size and rate, frames and sound samples so far, the keyboard. | ✅ CLI, REST, WebSocket, Lua, Python, MCP |
| `video window record <path> [<key>=<value> ...]` | `keyboard` = `default` (the one the window shows) / a picture id of the machine (`pentagon2plus`) or of another with the same matrix (`zxnext` on a Pentagon, for the recording only) / `off`; `codec` = `prores` (default) / `h264` / `h265`; `hardware` = on / off (h264 / h265 on the GPU's encoder: macOS VideoToolbox, no ffmpeg, 4:2:0, H.265 4:2:2; elsewhere ffmpeg's NVENC (4:4:4 on Turing and later), on Linux VA-API (HEVC 4:4:4 low power), QuickSync, AMF, the first a trial encode opens; real time at 4K; default off = x264 / x265 4:4:4 through ffmpeg); `engine` = `native` (default: hardware h264 / h265 and prores by the Mac's own writer) / `ffmpeg` (always ffmpeg: ProRes, or with `hardware` its GPU encoder found by probing; the GUI's MKV); `fit` = on / off (the picture scaled to a given `width` x `height` frame, aspect kept, with the keyboard: below as wide as the picture, beside in half the width at least, instead of refusing a mismatch); `audio` = on (default) / off; `fps` = 1..100 (only with `audio=off`; left out = the machine's rate); `scale` = 1..4 (the picture in blocks); `picture_height` = 0..4320 (the CRT drawn at that height, on the GPU and the software screen); `width`, `height` (the file's frame; left out = the picture with the keyboard under it); `layout` = `below` / `side`, `transfer` = `auto` (default: `nv12` where the file is 4:2:0 anyway, a hardware encoder without 4:4:4; `yuv444` for a 4:4:4 encoder up to 1080p; else `picture`) / `picture` (the window's picture at its own size, ffmpeg scales and borders it) / `nv12` (the frame at the file's size as NV12, 4:2:0, the GPU encoder's own input; ffmpeg engine only, not prores; the GPU window converts the picture in its place and reads back 1.5 bytes a pixel, the CPU only puts the keyboard in) / `yuv444` (the same in planar 4:4:4, 3 bytes a pixel: x264 / x265, NVENC and VA-API 4:4:4, ProRes without ffmpeg's scaling and conversion) | Start recording the window showing the selected instance. A wrong keyboard lists the offered ones; a frame smaller than the picture is refused with the sizes. | ✅ CLI, REST, WebSocket, Lua, Python, MCP |
| `video window record frames <N>` | 1..100000 | A paused machine runs N frames, each one drawn by the window and written before the next runs; no time limit. Run control held by another surface: refused. | ✅ CLI, REST, WebSocket, Lua, Python, MCP |
| `video window record stop` | | Finish the file: waits for ffmpeg, then muxes the sound in (the picture copied, seconds). | ✅ CLI, REST, WebSocket, Lua, Python, MCP |

Fields: `recording`, `path`, `keyboard` (the picture in the file, empty = none), `frames`, `width`, `height`, `fps`,
`audio`, `sample_rate`, `audio_samples` (sample pairs so far), `frames_pending` (taken, not yet in the encoder) and the
timings in ms since the start, 0 = not reached yet: `writer_start_ms` (the writer thread began running),
`encoder_ready_ms` (the encoder is up), `first_frame_ms`, `slowest_frame_ms` (the longest one picture took in the
writer). A recording that starts late or stalls says there where the time went. `record frames` adds `ran`. Errors: `bad-parameter` (a
value out of range, an unknown key, a sound track with an `fps`), `unavailable` (no ffmpeg, not recording, the window
shows another instance, a keyboard of another matrix, a frame too small), `not-paused`, `revoked` (the user took
control back), `no-window`. The same as WebAPI `POST` / `GET /api/v1/emulator/{id}/video/window/record`, `POST
.../record/frames {frames}`, `POST .../record/stop`, the WebSocket `call` of them, Lua and Python `window_record(path,
...)` / `window_record_frames(n)` / `window_record_stop()` / `window_record_status()`, MCP `capture_media`
`window_record_start` / `window_record_frames` / `window_record_stop` / `window_record_status`.

#### Overscan viewport

The Pentagon's 384x304 overscan frame (feature `overscan`, View > Overscan, PUT `/state/screen/overscan`, the
catalogue's `video.overscan_toggle`) and the viewport that crops it, the View > Overscan > Viewport menu's four presets.
The viewport is the machine's (it answers headless too); the GUI window follows a change made anywhere
(`NC_VIDEO_VIEWPORT_CHANGED`). Without overscan the picture is the full frame.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `video viewport` / `video viewport status` | | Overscan, the viewport, the frame and display size. | ✅ CLI, REST, WebSocket, Lua, Python, MCP |
| `video viewport <name>` | `full` (384x304), `symmetric` (352x304, the default when overscan goes on), `standard` (352x288), `screen_only` (256x192), `next`, `prev` | Crop the overscan frame. A crop other than `full` needs overscan on (`unavailable` / 409 otherwise). | ✅ CLI, REST, WebSocket, Lua, Python, MCP |

Fields: `overscan`, `overscan_available` (a Pentagon), `viewport`, `viewports`, `framebuffer`, `display`,
`video_mode`, `crop` `{x, y, width, height}` (the display's rectangle in the framebuffer: what a client crops a
full-frame picture to; the whole frame without overscan; WebSocket topic `video.viewport`). The same as WebAPI `GET` / `PUT /api/v1/emulator/{id}/video/viewport` (`{viewport}`; overscan itself stays
on `PUT /state/screen/overscan`, which takes the viewport too and now answers it), Lua and Python `video_viewport()` /
`video_viewport_set(name)`, MCP `capture_media` `viewport` / `viewport_set`, the catalogue's `video.viewport`, the
readout `video.viewport`.

The same status and switch are available as WebAPI
`GET` / `PUT /api/v1/emulator/{id}/video/temporal`, Lua and Python
`video_temporal()` / `video_temporal_set(name)`, and the MCP `capture_media`
actions `temporal_status` / `temporal_set`. Status fields: `algorithm` (empty
when off), `active`, `inactive_reason`, `applicable` (false while the machine
shows no ZX screen: a Sprinter native mode or a frame that is no ZX raster - the
reason then starts with `not applicable:`; the Sprinter's Spectrum mode is
applicable), `correcting` (a detector fired in the
frame on screen and an averaging mask formed - the Qt dialog's LED; every frame
is analyzed, but a frame with nothing detected passes unchanged),
`showing_processed` (the frame on screen went through the algorithm, changed
or not), `video_delay_frames`, `video_delay_ms`, `audio_extra_delay_frames`,
`processed`, `corrected_frames` (outputs with a detection), `written` (outputs
in their frame's slot before it was shown), `shown_raw` (frames shown raw:
their output came after they were on screen - the worker was too slow), `late`
(outputs whose slot was already reused), `restarts`, `last_ms`, `average_ms`,
`shown_frame` (the averaging mask of the frame on screen: `pattern` -
"period 2".."period 5", "two-page field", "scene average" or "none" - the
percent of pixels each detector put in the mask `period2`..`period5`, `field`,
and `field_stage`, `whole_paper`, `scene_average`; null when unknown),
`last_frame` (the same for the newest output, 7 frames ahead of the screen),
`algorithms`,
`default_algorithm`.

### 6. System State Inspection

Commands to inspect the runtime hardware configuration and peripheral state of the selected emulator instance. All state inspection commands are organized under the `state` command hierarchy for consistency and discoverability.

**Command Structure**: `state <subsystem> [subcommand] [args]`

**Quick Reference**:

| Subsystem | Base Command | Purpose |
| :--- | :--- | :--- |
| `memory` | `state memory` | Memory configuration (ROM/RAM banking, paging) |
| `ports` | `state ports` | All available I/O ports (model-specific) |
| `port` | `state port <port>` | Specific I/O port values and monitoring |
| `sysvars` | `state sysvars` | ZX Spectrum system variables (0x5C00-0x5CB5) |
| `tape` | `state tape` | Tape device status and position |
| `disk` | `state disk [drive]` | Disk drive status and FDC state |
| `screen` | `state screen [verbose\|mode\|flash\|attributes]` | Screen state, video mode, FLASH and decoded attributes ([6.6](#66-screen-configuration)) |
| `ula` | `state ula` | ULA chip state and timing |
| `audio` | `state audio` | Audio devices (beeper, AY chip) |

**Example Usage**:
```bash
# Show all memory information (ROM + RAM + paging)
state memory

# Check only RAM configuration
state memory ram
# or shorter alias
state ram

# Check only ROM configuration
state memory rom
# or shorter alias
state rom

# List all available ports for current model/config
state ports

# Read specific ULA port value
state port 0xFE

# Check BASIC program pointer
state sysvars PROG

# Show tape status
state tape

# Show disk catalog for drive A
state disk catalog A

# Show video mode
state screen mode

# Show brief AY chip overview
state audio ay

# Show detailed info for first AY chip
state audio ay 0

# Show detailed decoding for AY register 0 of chip 0
state audio ay 0 register 0

# Show beeper state
state audio beeper

# Show all audio channels mixer state
state audio channels
```

#### 6.1 Memory Configuration & Paging

Inspect current memory configuration including ROM/RAM bank mapping. Critical for understanding 128K memory models, clones with extended memory, and troubleshooting paging issues.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `state memory` | | | Display complete memory configuration:<br/>• **ROM**: Active ROM page, signature, version<br/>• **RAM**: All RAM banks mapping to Z80 address space<br/>• **Paging**: Current paging mode and lock state<br/>• **Contention**: Contended memory regions<br/>• **Model-specific**: Pentagon/Scorpion extended modes, +2A/+3 special modes<br/>Shows comprehensive memory layout in one view. | 🔮 Planned |
| `state memory ram` | `state ram` | | Show RAM bank mapping detail:<br/>• Bank 0 (0x0000-0x3FFF): RAM page or ROM<br/>• Bank 1 (0x4000-0x7FFF): RAM page<br/>• Bank 2 (0x8000-0xBFFF): RAM page<br/>• Bank 3 (0xC000-0xFFFF): RAM page<br/>Includes page numbers, read/write state, contention status.<br/>Shows Z80 address space to physical RAM page mapping. | 🔮 Planned |
| `state memory rom` | `state rom` | | Show ROM configuration:<br/>• Active ROM page (0 or 1 for 128K, 0-3 for +2A/+3)<br/>• ROM signature detection (48K ROM, 128K Editor, +2/+3 ROM)<br/>• ROM version and checksum (CRC32)<br/>• Custom ROM indicator if non-standard<br/>• ROM size and bank count | 🔮 Planned |
| `state memory history [N]` | | `[count]` | Show memory paging history - last N paging changes (port 0x7FFD/0x1FFD writes):<br/>• Timestamp (T-states)<br/>• Port address and value written<br/>• Resulting RAM/ROM configuration<br/>• PC address that made the change<br/>• Change type (RAM remap, ROM switch, paging lock)<br/>Default: last 10 changes. Useful for tracking paging bugs. | 🔮 Planned |

**Implementation Notes**:

**Implementation Notes**:

**128K Memory Paging** (Port 0x7FFD):
```
Bit 0-2: RAM page mapped to bank 3 (0xC000-0xFFFF) [0-7]
Bit 3:   Active screen (0 = screen 0 at 0x4000, 1 = screen 1 at 0x7000)
Bit 4:   ROM select (0 = 128K Editor, 1 = 48K BASIC)
Bit 5:   Paging lock (1 = disable further paging until reset)
Bit 6-7: Reserved
```

**Pentagon/Scorpion Extended Paging**:
- Pentagon: 128KB-512KB RAM with extended port 0x7FFD decoding
- Scorpion: 256KB RAM with additional port schemes

**+2A/+3 Special Modes** (Port 0x1FFD):
```
Bit 0:   Paging mode (0 = normal, 1 = special)
Bit 1:   All-RAM mode configuration
Bit 2:   Disk motor control
Bit 3:   Printer strobe
Bit 4-7: Reserved
```

**ROM Signature Detection**:
- CRC32 checksum of ROM contents
- Known ROM signatures database (48K, 128K, +2, +3, custom ROMs)
- Version detection from ROM header/copyright strings
- Custom ROM flagging for non-standard images

#### 6.2 I/O Port Inspection

Monitor and query I/O port values. Ports control all peripheral devices, memory banking, and hardware configuration. Available ports are **model-specific** and **configuration-dependent** - determined by the active clone model and connected peripherals.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `state ports` | | | List all available I/O ports for the current model and configuration:<br/>• **Port address** (hex and binary)<br/>• **Port decoding** (how hardware decodes the address - from PortDecoder)<br/>• **Device/Function** name<br/>• **Current value** (hex and binary)<br/>• **Value decoding** (bit-by-bit interpretation of value)<br/>• **Direction** (IN/OUT/BOTH)<br/>• **Last access** (timestamp and PC)<br/>Fetches port map from **PortMapper** which maintains model-specific port definitions based on:<br/>• Base model (48K, 128K, +2, +2A, +3, Pentagon, Scorpion, etc.)<br/>• Connected interfaces (Beta Disk, DivIDE, Kempston, etc.)<br/>• Active peripherals (AY chips, Covox, etc.)<br/>Port address decoding rules from **PortDecoder** (e.g., ULA = `xxxxxxx0`, Beta = `xxx11111`).<br/>**Static half shipped (2026-09, P1-5):** the `ports` command / `GET /ports` / `ports_map()` already return the static decode map (address, mask, match, device, gate) plus live routing flags — see [§3.2](#32-screen-state--frame-cost). The per-port current value / value decoding / last access columns above remain planned. | 🔮 Planned |
| `state port <port>` | | `<port-number>` | Read and display current value of specific I/O port. Port number in hex (0x00-0xFFFF). Shows:<br/>• **Port address** (hex/binary)<br/>• **Port decoding** (hardware address decoding logic from PortDecoder)<br/>• **Aliases** (other addresses that decode to same port)<br/>• **Raw port value** (hex/binary)<br/>• **Value decoding** (bit-by-bit with labels)<br/>• **Last IN/OUT operations** to this port<br/>• **Device/function name** from PortMapper | 🔮 Planned |
| `state port watch <port>` | | `<port-number>` | Monitor port for IN/OUT operations in real-time. Displays:<br/>• Direction (IN/OUT)<br/>• Value transferred (hex/binary/decoded)<br/>• PC address that accessed port<br/>• Timestamp (T-states)<br/>Updates continuously until stopped. | 🔮 Planned |
| `state port history <port> [N]` | | `<port-number> [count]` | Show last N access operations to specific port. Default: 20. Shows:<br/>• Timestamp (T-states)<br/>• Direction (IN/OUT)<br/>• Value (hex/binary/decoded)<br/>• PC address<br/>Useful for tracing peripheral communication patterns. | 🔮 Planned |
| `state port decode <port> <value>` | | `<port-number> <value>` | Decode arbitrary port value bit-by-bit with meaning (doesn't read from emulator):<br/>**Example: state port decode 0xFE 0x12**<br/>• Bit 0-2: Border color = 2 (red)<br/>• Bit 3: MIC output = 0<br/>• Bit 4: Beeper output = 1<br/>• Bit 5-7: Unused<br/>Provides human-readable interpretation. Useful for understanding port values in dumps/logs. | 🔮 Planned |

**PortMapper & PortDecoder Architecture**:

The **PortMapper** is a central registry that maintains port definitions, working together with **PortDecoder** which handles hardware-level address decoding logic.

**PortMapper** maintains port definitions based on:

1. **Base Model Ports**: Standard ports for each Spectrum model
   - 48K: ULA (0xFE), Kempston (0xDF if enabled)
   - 128K: +ULA, +Paging (0x7FFD), +AY (0xFFFD/0xBFFD)
   - +2A/+3: +Special (0x1FFD), +FDC (0x2FFD, 0x3FFD)
   - Pentagon: +Extended paging variants
   - Scorpion: +Model-specific ports

2. **Interface Ports**: Dynamically added when interfaces are attached
   - Beta Disk: WD1793 ports (0x1F, 0x3F, 0x5F, 0x7F, 0xFF)
   - DivIDE/DivMMC: IDE ports (0xE3, 0xE7, 0xEB, etc.)
   - Kempston Mouse: Mouse ports (0xFADF, 0xFBDF, 0xFFDF)
   - Multiface: Control ports (varies by model)

3. **Peripheral Ports**: Added when peripherals are enabled
   - TurboSound (dual AY): Additional AY ports (0xBFFD, 0xFFFD variants)
   - Covox: DAC ports (0xFB, 0xDF variants)
   - General Sound: Sound card ports (0xBB3B-0xBB3F)

4. **Clone-Specific Ports**: Unique to specific clones
   - Pentagon: Port 0x7FFD extensions, EFF7 for printer
   - Scorpion: Extended memory ports
   - TSConf: Modern graphics and DMA ports

**PortDecoder** handles hardware address decoding logic:

Different Spectrum models and interfaces decode port addresses differently - some use full 16-bit decoding, others use partial decoding where only specific bits matter. The **PortDecoder** provides this information for each port.

**Port Address Decoding Examples**:

| Port | Device | Decode Pattern | Description | Aliases |
| :--- | :--- | :--- | :--- | :--- |
| 0xFE | ULA (48K) | `xxxxxxx0` | Only bit 0 matters (must be 0) | 0x00, 0x02, 0x04, ..., 0xFE (all even ports) |
| 0x7FFD | 128K Paging | `01xxxxxxxxxxxxxx` | Bits 15-14 = 01, others don't matter | 0x7FFD, 0x7FFC, 0x7EFD, etc. |
| 0x1FFD | +2A/+3 Special | `0001xxxxxxxxxxxx` | Bits 15-13 = 000, bit 12 = 1 | 0x1FFD, 0x1FFC, 0x1EFD, etc. |
| 0xFFFD | AY Register | `11xxxxxxxxxxxx01` | Bits 15-14 = 11, bits 1-0 = 01 | 0xFFFD, 0xFEFD, 0xFDFD, etc. |
| 0xBFFD | AY Data | `10xxxxxxxxxxxx01` | Bits 15-14 = 10, bits 1-0 = 01 | 0xBFFD, 0xBEFD, 0xBDFD, etc. |
| 0x1F | Beta Disk System | `xxx11111` | Bits 7-0 = 0x1F exactly | Only 0x1F, 0x011F, 0x021F, etc. (low byte fixed) |
| 0x3F | Beta Disk Track | `xxx11111` | Bits 7-0 = 0x3F exactly | Only 0x3F, 0x013F, 0x023F, etc. |
| 0xFF | Beta Disk Command | `xxx11111` | Bits 7-0 = 0xFF exactly | Only 0xFF, 0x01FF, 0x02FF, etc. |
| 0xDF | Kempston Joystick | `xx011111` | Bits 7-0 = 0xDF, upper bits vary | 0x00DF, 0x01DF, ..., 0xFFDF |

**Decoding Logic Types**:

1. **Partial Decoding** (Most Common):
   - Only specific bits checked, others ignored
   - Multiple addresses map to same port (aliases)
   - Examples: ULA (bit 0 only), 128K paging (bits 15-14)

2. **Full Decoding**:
   - All 16 bits matter
   - Single address per port
   - Examples: Some modern interfaces (DivIDE specific ports)

3. **Low-Byte Decoding**:
   - Only bits 7-0 matter, high byte ignored
   - Examples: Beta Disk ports, Kempston

4. **Pattern Matching**:
   - Complex bit patterns
   - Examples: AY chips (specific bit combinations)

**PortDecoder Methods**:

```cpp
class PortDecoder
{
public:
    struct DecodingInfo
    {
        uint16_t portAddress;           // Primary port address
        uint16_t decodeMask;            // Bits that matter (1 = checked, 0 = ignored)
        uint16_t decodePattern;         // Expected pattern for checked bits
        std::string decodeString;       // Human-readable (e.g., "xxxxxxx0")
        std::vector<uint16_t> aliases;  // Other addresses that decode to this port
    };
    
    // Get decoding info for a port
    DecodingInfo GetPortDecoding(uint16_t port, const std::string& modelId);
    
    // Check if address maps to this port
    bool AddressMatchesPort(uint16_t address, uint16_t port, const std::string& modelId);
    
    // Get all addresses that decode to this port (up to limit)
    std::vector<uint16_t> GetPortAliases(uint16_t port, const std::string& modelId, size_t maxAliases = 10);
};
```

**Example Port List Output** (128K with Beta Disk):

```
Port    Decoding        Device          Dir     Value    Value Decoded
------  --------------  --------------  ------  -------  -----------------------------
0xFE    xxxxxxx0        ULA             IN/OUT  0x12     Border:2 MIC:0 EAR:1 Beeper:1
        (bit 0 = 0)                                      Tape IN:1
        Aliases: all even ports (0x00, 0x02, ..., 0xFE)

0x7FFD  01xxxxxx        Paging (128K)   OUT     0x10     RAM:0 Screen:0 ROM:1 Lock:0
        (bits 15-14=01)
        Aliases: 0x7FFD, 0x7FFC, 0x7EFD, ...

0x1F    xxx11111        Beta FDC Sys    IN      0x80     DRQ:1 INTRQ:0 Drive:A Disk:1
        (bits 7-0 = 0x1F)
        Aliases: 0x001F, 0x011F, 0x021F, ...

0x3F    xxx11111        Beta FDC Track  IN/OUT  0x00     Track: 0
        (bits 7-0 = 0x3F)

0x5F    xxx11111        Beta FDC Sector IN/OUT  0x01     Sector: 1
        (bits 7-0 = 0x5F)

0x7F    xxx11111        Beta FDC Data   IN/OUT  0x00     Data: 0x00
        (bits 7-0 = 0x7F)

0xFF    xxx11111        Beta FDC Cmd    OUT     0x00     Idle (no command)
        (bits 7-0 = 0xFF)

0xBFFD  10xxxxxx        AY Data         IN/OUT  0x00     Register 0 data: 0x00
        xxxx01          (Channel A Period Fine)
        (bits 15-14=10, 1-0=01)

0xFFFD  11xxxxxx        AY Register     OUT     0x00     Selected: R0
        xxxx01
        (bits 15-14=11, 1-0=01)

0xDF    xx011111        Kempston Joy    IN      0x00     Fire:0 Up:0 Down:0 Left:0
        (bits 7-0 = 0xDF)                                Right:0
```

**Enhanced `state port <port>` Output Example**:

```bash
> state port 0xFE

Port: 0xFE (ULA)
================

Address Decoding (PortDecoder):
  Pattern: xxxxxxx0 (only bit 0 checked, must be 0)
  Decode Mask: 0x0001
  Decode Pattern: 0x0000
  Full Match: Any address with bit 0 = 0
  
Port Aliases (other addresses that decode to this port):
  0x0000, 0x0002, 0x0004, 0x0006, ..., 0x00FE
  0x0100, 0x0102, 0x0104, 0x0106, ..., 0x01FE
  ... (all even addresses from 0x0000 to 0xFFFE)
  Total: 32768 possible addresses

Device: ULA (Uncommitted Logic Array)
Direction: IN/OUT
Model: 48K/128K/+2/+2A/+3 (all models)

Current Value: 0x12 (0b00010010)
================================

Bit 7:   1   (IN)  Tape input (EAR) - HIGH
Bit 6:   0   (IN)  Reserved (always 1 on read)
Bit 5:   0   (IN)  Keyboard data (depends on selected row)
Bit 4:   1   (OUT) Beeper output - ON
Bit 3:   0   (OUT) MIC output (tape save) - OFF
Bit 2-0: 010 (OUT) Border color - RED (2)

Decoded:
  Border: RED (2)
  Beeper: ON
  MIC: OFF
  Tape Input: HIGH

Last Access:
  Direction: IN
  Value: 0x12
  PC: 0x053F (ROM tape loading routine)
  T-state: 1234567
  Time: 24.691 seconds ago
```

**Implementation Notes**:

**PortMapper vs PortDecoder Roles**:
- **PortMapper**: Tracks *which ports exist* for current model/configuration (registry of available ports)
- **PortDecoder**: Knows *how hardware decodes addresses* for each port (address pattern matching logic)
- Together they provide: "Port 0xFE exists (PortMapper) and responds to pattern `xxxxxxx0` (PortDecoder)"

**Dynamic Behavior**:
- `state ports` output is **dynamic** - reflects current hardware configuration
- Port availability changes when interfaces are connected/disconnected
- Decoding is context-aware (e.g., Beta Disk ports only shown when interface active)
- PortMapper validates port addresses before access
- Custom interfaces can register their ports with PortMapper at runtime
- PortDecoder provides model-specific address decoding patterns for each port

**Address Aliases**:
- Many ports respond to multiple addresses due to partial decoding
- `state port <port>` shows aliases to help understand hardware behavior
- Useful for debugging software that uses non-standard port addresses
- Example: Writing to 0x00FE, 0x02FE, or 0xFFFE all affect the ULA border color

#### 6.3 System Variables

Inspect ZX Spectrum system variables area. These variables control BASIC, screen, I/O, and system state.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `state sysvars` | `state vars` | | Display all system variables (23552-23733 / 0x5C00-0x5CB5) with decoded values:<br/>• BASIC program pointers<br/>• Screen/cursor position<br/>• System flags<br/>• I/O channel info<br/>• Error codes<br/>Formatted table with addresses, names, raw values, and interpretations. | 🔮 Planned |
| `state sysvars <name>` | `state vars <name>` | `<variable-name>` | Display specific system variable by name:<br/>**Example: `state sysvars PROG`**<br/>Shows address, value, and meaning. Supports all standard 48K/128K variable names. | 🔮 Planned |
| `state sysvars addr <addr>` | | `<address>` | Display system variable at address with interpretation. Automatically identifies variable if in system area. | 🔮 Planned |
| `state sysvars basic` | | | Show BASIC-related system variables:<br/>• PROG - BASIC program start<br/>• VARS - Variables area<br/>• E_LINE - Edit line<br/>• STKEND - Stack end<br/>• Memory map visualization | 🔮 Planned |
| `state sysvars screen` | | | Show screen-related variables:<br/>• ATTR_T/P - Temporary/permanent attributes<br/>• P_FLAG - Print flags<br/>• DF_CC/DF_SZ - Display file counters<br/>• S_POSN - Screen position<br/>• SCR_CT - Scroll counter | 🔮 Planned |
| `state sysvars io` | | | Show I/O-related variables:<br/>• BORDCR - Border color<br/>• FRAMES - Frame counter (uptime in 1/50 sec)<br/>• LAST_K - Last key pressed<br/>• FLAGS/FLAGS2 - System flags<br/>• Tape/Disk state variables | 🔮 Planned |
| `state sysvars watch <name>` | | `<variable-name>` | Monitor system variable for changes. Updates displayed when value changes. Useful for tracking FRAMES counter, key presses, etc. | 🔮 Planned |

**Key System Variables** (48K/128K):

| Address | Name | Size | Description |
| :--- | :--- | :--- | :--- |
| 0x5C00 | KSTATE | 8 | Keyboard state (repeated key info) |
| 0x5C08 | LAST_K | 1 | Last key pressed |
| 0x5C09 | REPDEL | 1 | Repeat delay |
| 0x5C0A | REPPER | 1 | Repeat period |
| 0x5C3B | FRAMES | 3 | Frame counter (50Hz, 24-bit) |
| 0x5C48 | BORDCR | 1 | Border color |
| 0x5C4A | P_FLAG | 1 | Print flags |
| 0x5C4B | VARS | 2 | Variables area address |
| 0x5C4D | DEST | 2 | Destination for LOAD/VERIFY |
| 0x5C4F | CHANS | 2 | Channel data address |
| 0x5C51 | CURCHL | 2 | Current channel address |
| 0x5C53 | PROG | 2 | BASIC program start address |
| 0x5C55 | NXTLIN | 2 | Next line address |
| 0x5C57 | DATADD | 2 | Terminator of last DATA item |
| 0x5C59 | E_LINE | 2 | Edit line address |
| 0x5C5B | K_CUR | 2 | Cursor address |
| 0x5C5D | CH_ADD | 2 | Character address |
| 0x5C5F | X_PTR | 2 | Syntax error address |
| 0x5C61 | STKBOT | 2 | Calculator stack bottom |
| 0x5C63 | STKEND | 2 | Calculator stack end |
| 0x5C65 | BREG | 1 | Calculator B register |
| 0x5C6A | FRAMES (Duplicate) | 3 | Alternative reference |
| 0x5C7F | P_RAMT | 2 | Printer position (128K) |
| 0x5C81 | NMIADD | 2 | NMI routine address |

#### 6.4 Tape Device State

Inspect tape device status, position, and current operation. Essential for debugging tape loading issues.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `state tape` | | | Show tape device status:<br/>• Tape inserted: filename<br/>• Format: TAP, TZX, CSW<br/>• State: Stopped, Playing, Recording<br/>• Position: Block N of M, byte offset<br/>• Current block info (header/data, length)<br/>• Playback speed (if turbo) | 🔮 Planned |
| `state tape blocks` | | | List all blocks in current tape:<br/>• Block number<br/>• Type (Header/Data/Turbo/Pure Tone)<br/>• Length in bytes<br/>• Name (if header block)<br/>• Checksum status<br/>Highlights current block. | 🔮 Planned |
| `state tape block <N>` | | `<block-number>` | Show detailed info about specific block:<br/>• Block type and flags<br/>• Header details (if applicable)<br/>• Data preview (hex dump)<br/>• Timing parameters (for TZX)<br/>• Checksum verification | 🔮 Planned |
| `state tape position` | | | Show precise tape position:<br/>• Block index<br/>• Byte offset within block<br/>• Time position (for CSW)<br/>• Pilot/sync/data phase<br/>• Edge counter | 🔮 Planned |

#### 6.5 Disk Device State

Inspect disk drive status, disk geometry, data contents, and current operations. Supports Beta Disk (WD1793), +3 (µPD765A), and modern interfaces. All disk commands operate on the currently selected emulator instance.

**Multi-Drive Architecture:**
- Each emulator instance has 4 drives (A-D / 0-3)
- Commands accept drive letter (A-D) or index (0-3)
- If only one disk is mounted, auto-select for commands without explicit drive
- `disk select` sets default drive for subsequent commands

##### 6.5.1 Drive Management

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `disk` | `disk list` | | List all drives (A-D). Shows: mounted/empty, file path, write protect, FDC state | ✅ WebAPI |
| `disk select <drive>` | | `A-D` or `0-3` | Select drive for subsequent commands. Affects all disk commands without explicit drive argument. | 🔮 Planned |
| `disk <drive>` | | `A-D` or `0-3` | Show detailed info for specific drive:<br/>• Filename and format (TRD/SCL/FDI)<br/>• Geometry: tracks, sides, sectors/track<br/>• FDC state: track/sector registers, status | 🔮 Planned |

##### 6.5.2 Logical Data Access (Parsed/Structured)

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `disk sector [drv] <cyl> <side> <sec>` | | `[A-D]` `0-79` `0-1` `>=1` | Read parsed sector data:<br/>• Address Mark: cyl, head, sector, size<br/>• ID CRC and validity<br/>• Data (256 bytes, hex dump)<br/>• Data CRC and validity | ✅ WebAPI |
| `disk write <drv> <cyl> <side> <sec> <hex> [--offset N]` | | `[A-D]` `cyl` `0-1` `ID>=1` `hex bytes` | A debugger's write into the sector's data field (the WebAPI `PUT /disk/{drive}/sector/...`): the bytes go in at `--offset` (default 0) as the WD1793 WRITE SECTOR puts them, the data CRC is recalculated, the image counts as modified, a TTD tool edit. Refused with the reason: empty drive, write-protected disk, missing track / sector, ID-only sector, past the data field. Example: `disk write A 0 0 9 4D594449534B --offset 245` renames a TR-DOS disk | ✅ |
| `disk track [drv] <cyl> <side>` | | `[A-D]` `0-79` `0-1` | Track summary (16 sectors):<br/>• Per-sector: logical number, CRC status<br/>• Interleave table<br/>• Bad sector indicators | ✅ WebAPI |
| `disk sysinfo [drv]` | | `[A-D]` | Parse TR-DOS system sector (T0/S9):<br/>• Disk type (80T DS/SS, 40T DS/SS)<br/>• Label, file count, free sectors<br/>• First free track/sector<br/>• Signature validity (0x10) | ✅ WebAPI |
| `disk catalog [drv]` | `disk dir` | `[A-D]` | Show the disk's files (unreal-disk DiskFs, the first file system):<br/>• **TR-DOS**: name, type, length, track / sector<br/>• **+3DOS, iS-DOS, ATM CP/M, MB-02, MDOS, FAT** (Sprinter DSS): path, size, start | ✅ WebAPI |

##### 6.5.3 Raw Data Access (Byte-Level)

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `disk sector raw [drv] <cyl> <side> <sec>` | | `[A-D]` `0-79` `0-1` `>=1` | Raw sector bytes:<br/>• Gaps, sync bytes, address marks<br/>• Full MFM structure as written by FDC | ✅ WebAPI |
| `disk track raw [drv] <cyl> <side>` | | `[A-D]` `0-79` `0-1` | Raw track bytes (6250 bytes):<br/>• Complete MFM stream<br/>• Hex dump format | ✅ WebAPI |
| `disk image [drv]` | | `[A-D]` | Whole image binary dump:<br/>• All tracks concatenated<br/>• Base64 encoded for transport | ✅ WebAPI |

##### 6.5.4 FDC State and Debug

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `disk fdc` | `state disk fdc` | | Show FDC (WD1793) state:<br/>• Current command and FSM state<br/>• Status register (0x1F)<br/>• Track/Sector/Data registers<br/>• DRQ/INTRQ signals | 🔮 Planned |
| `disk reindex [drv] <cyl> <side>` | | `[A-D]` `0-79` `0-1` | Force sector re-indexing (debug):<br/>• Rebuilds logical sector map from raw data<br/>• Fixes Shadow Sector Hazard | 🔮 Planned |

**WebAPI Endpoints:**

All endpoints scoped to emulator instance: `/api/v1/emulator/{id}/disk/...`

| Method | Path | Description |
| :--- | :--- | :--- |
| GET | `/disk` | List all drives status |
| GET | `/disk/{drive}` | Drive info (geometry, filename, FDC state) |
| GET | `/disk/{drive}/sector/{cyl}/{side}/{sec}` | Logical sector (256b + metadata) |
| GET | `/disk/{drive}/sector/{cyl}/{side}/{sec}/raw` | Raw sector bytes (388b) |
| PUT | `/disk/{drive}/sector/{cyl}/{side}/{sec}` | Write into the data field: `{offset, hex \| data \| base64}` (CRC recalculated, image modified, TTD tool edit) |
| GET | `/disk/{drive}/track/{cyl}/{side}` | Track summary (16 sectors) |
| GET | `/disk/{drive}/track/{cyl}/{side}/raw` | Raw track (6250b, base64) |
| GET | `/disk/{drive}/image` | Whole image binary (base64) |
| GET | `/disk/{drive}/sysinfo` | TR-DOS system sector parsed |
| GET | `/disk/{drive}/catalog` | Disk catalog/directory |

#### 6.6 Screen Configuration

Inspect the active screen, the video mode and FLASH. Every machine is covered: 48K single screen,
the 128K-class shadow screen on every clone (#7FFD bit 3: 128K, +3, Pentagon, Scorpion, ATM,
Profi), and the extended modes (Pentagon 16-colour / hardware multicolor / 512×192 / overscan,
ATM 16-colour / 640×200 hires / text, Profi 512×240). The data comes from one core report
(`DeviceState::Screen` / `ScreenMode` / `ScreenFlash`), so every automation module returns the
same fields with the same names.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `state screen` | | `[verbose]` | Screen state: `model`, `video_mode`, `resolution`, `border_color`, `shadow_screen_capable`, `active_screen` (0/1), `active_ram_page` (video page 5/7 selected by #7FFD bit 3), `active_ram_pages` (every RAM page the current mode reads, e.g. `[1, 5]` in ATM hires, `[8]` in ATM text-linear), `contention` (Sinclair ULA contention active), `flash_inverted`.<br/>**verbose** adds `screen_0` / `screen_1` (or `screen` on the 48K): RAM page, pixel/attribute offsets, current Z80 mapping (`z80_access`, e.g. `0xC000-0xFFFF` or `not mapped`), `ula_display`, `contention`; and `port_0x7FFD` decoded (bank, shadow screen, ROM select, paging lock) | ✅ Implemented |
| `state screen mode` | | | Video mode report: `video_mode`, `resolution`, `color_depth`, `colors`, `bpp`, `attribute_size`, `text_columns`/`text_rows` (text modes), `memory_layout` (`pixel_data_bytes`, `attribute_bytes`, `planes`, `total_bytes`), `active_screen`, `active_ram_page`, `active_ram_pages`, and the machine's video latches: `eff7` (Pentagon / ATM3), `dffd` (Profi), `ff77` (ATM) | ✅ Implemented |
| `state screen attributes` | | `[screen]` | Per-cell ink/paper/bright/flash decoded from the classic ZX attribute memory layout (offset 0x1800 within a RAM page), read directly off the RAM page (not the Z80 bank mapping): `model`, `cols` (32), `rows` (24), `screens` (array of `{screen, ram_page, cells}`, see JSON shape below). `screen` selects which page: omitted reads both screens when the model is shadow-capable else just the one; `0` forces page 5; `1` forces page 7 (shadow-capable models only) | ✅ Implemented |
| `state screen flash` | | | FLASH: `flash_phase` (normal/inverted), `frames_until_toggle`, `flash_cycle_position` (0..31), `flash_cycle_total`, `toggle_interval_frames` (16), `toggle_interval_seconds` (from the machine's frame length) | ✅ Implemented |

**`state screen attributes` JSON shape** (canonical — every automation module returns exactly this):

```json
{
  "available": true,
  "model": "Pentagon 128K",
  "cols": 32,
  "rows": 24,
  "screens": [
    {
      "screen": 0,
      "ram_page": 5,
      "cells": [
        { "ink": 0, "paper": 7, "bright": false, "flash": false }
      ]
    }
  ]
}
```

`cells` has 768 entries, row-major (`index = row * 32 + col`). `ink`/`paper` are 0-7 (bits 0-2 /
3-5 of the attribute byte), `bright`/`flash` are booleans (bits 6/7). `screens` holds one entry
per screen read (both screens by default on shadow-capable models, else just the one).

**Access from every automation module**:

| Method | CLI | WebAPI | Python | Lua | MCP (`inspect_state`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Screen state | `state screen` | `GET /state/screen` | `screen_state()` | `screen_state()` | — |
| Screen state, verbose | `state screen verbose` | `GET /state/screen?verbose=true` | `screen_state(True)` | `screen_state(true)` | aspect `screen` |
| Video mode | `state screen mode` | `GET /state/screen/mode` | `screen_mode()` | `screen_mode()` | aspect `video` |
| FLASH | `state screen flash` | `GET /state/screen/flash` | `screen_flash()` | `screen_flash()` | aspect `screen_flash` |
| Decoded attributes | `state screen attributes` | `GET /state/screen/attributes` | `screen_attributes()` | `screen_attributes()` | aspect `screen_attributes` |

WebAPI paths are relative to `/api/v1/emulator/{id}`. Python and Lua also keep the single-value
getters `screen_get_mode()`, `screen_get_border()`, `screen_get_flash()`, `screen_get_active()`,
and `screen_video_state()` as the former name of `screen_mode()`. The WebAPI keeps its former
fields as aliases: `is_128k` (= `shadow_screen_capable`), `display_mode` (= `video_mode`), and in
`/state/screen/mode` the per-mode flags `eff7_16col`, `eff7_hwmc`, `eff7_512`, `overscan`,
`profi_hires`.

**128K Screen Switching**:

The 128K Spectrum models can switch between two screen buffers by writing to **port 0x7FFD bit 3**:

- **Bit 3 = 0**: ULA displays **Screen 0** (normal screen)
  - ULA reads from **RAM page 5**, offset 0x0000-0x1FFF
  - Pixel data: page 5 offset 0x0000-0x17FF (6144 bytes)
  - Attributes: page 5 offset 0x1800-0x1AFF (768 bytes)
  - For Z80 CPU access: typically mapped at 0x4000-0x7FFF (bank 1)

- **Bit 3 = 1**: ULA displays **Screen 1** (shadow screen)
  - ULA reads from **RAM page 7**, offset 0x0000-0x1FFF
  - Pixel data: page 7 offset 0x0000-0x17FF (6144 bytes)
  - Attributes: page 7 offset 0x1800-0x1AFF (768 bytes)
  - **Important**: ULA always renders from page 7 offset 0x0000, regardless of whether page 7 is mapped in Z80 address space or not

**Key Hardware Detail**:

The ULA has **direct access to physical RAM pages** and does NOT read through the Z80's address space mapping. This means:

- Screen 0 is always rendered from RAM page 5, offset 0x0000
- Screen 1 is always rendered from RAM page 7, offset 0x0000
- The ULA reads the active screen independently of which pages are mapped where in the Z80's 64KB address space
- The Z80 can modify screen data even if that page is not currently mapped (by temporarily paging it in)

**Z80 Access to Screen Buffers**:

To modify screen data, the Z80 must have the corresponding RAM page mapped into its address space:

| Screen | Physical Location | Z80 Access | Notes |
| :--- | :--- | :--- | :--- |
| Screen 0 | RAM page 5, offset 0x0000 | Typically at 0x4000-0x7FFF (bank 1) | Standard configuration, always accessible |
| Screen 1 | RAM page 7, offset 0x0000 | Depends on port 0x7FFD bits 0-2 | Must be paged into bank 3 (0xC000-0xFFFF) for Z80 access |

**Example**: When port 0x7FFD = 0x0F (binary 00001111):
- Bits 0-2 = 111: RAM page 7 mapped to bank 3 (0xC000-0xFFFF)
- Bit 3 = 1: ULA displays Screen 1 from page 7
- Result: Z80 can write to screen at 0xC000-0xDFFF, ULA displays from same page

**Common Usage in Demos**:

Demos frequently use screen switching for:
1. **Double Buffering**: Draw to shadow screen (page 7) while normal screen is displayed, then switch instantly
   - Page 7 must be mapped into Z80 address space (typically bank 3 at 0xC000) for CPU to draw
   - ULA displays from page 7 offset 0x0000 when port 0x7FFD bit 3 = 1
2. **Page Flipping**: Alternate between screens for smooth animation (50Hz flicker-free)
   - No tearing or flickering since switch happens during vertical blank
3. **Split-Screen Effects**: Switch screen mid-frame by writing to 0x7FFD during display
   - Can show different content in top and bottom halves
4. **Prerendering**: Prepare complex graphics on shadow screen before revealing
   - Draw to page 7 (via 0xC000-0xDFFF when paged in) while page 5 is displayed
   - Instant switch when ready by setting bit 3 of port 0x7FFD

**Important**: To modify shadow screen (page 7), it must be paged into Z80 address space. The ULA can display it regardless of where it's mapped.

**Enhanced Graphics Modes (Clone-Specific)**:

Several ZX Spectrum clones introduced enhanced graphics modes to overcome the original's limitations (256×192 resolution and "attribute clash" from 8×8 color blocks).

**Timex Sinclair 2068 / TC 2048 / TC 2068 / UK 2086** (USA/Portuguese/Polish/UK variants):
- **Hi-Res Mode**: 512×192 monochrome (for 64-column or 80-column text)
- **Hi-Color Mode**: 256×192 with 8×1 attribute blocks (reduced from 8×8, less attribute clash)
- **Dual Screen Mode**: Two 256×192 screens in memory for double-buffering
- **Control**: Extended port 0xFF controls mode selection

**SAM Coupé** (1989 "super-clone"):
- **Mode 1**: 256×192 standard Spectrum-compatible
- **Mode 2**: 256×192 with 8×1 attributes (similar to Timex Hi-Color)
- **Mode 3**: 512×192 with 4 colors per line
- **Mode 4**: 256×192 with each pixel from 16 colors (no attribute blocks)
- **Control**: VMPR register (port 0xFC) selects mode

**Pentagon** (Russian clone series):
- **Standard**: 256×192 Spectrum-compatible mode
- **GigaScreen**: Hardware modification combining two screens with interlacing for more colors (non-flickering dual-screen effect)
- **SuperHiRes**: 512×384 on modified Pentagon models (rare hardware mod)
- **Note**: Pentagon does NOT have Timex modes despite being sometimes confused with them

**ATM Turbo** (Russian high-performance clone):
- **320×200**: 16-color "chunky" pixels
- **640×200**: High-resolution mode
- **Text modes**: Enhanced text display modes
- **Extended palette**: Hardware palette control for enhanced colors

**Scorpion 256** (Russian 128K clone):
- Mostly standard 128K modes
- Advanced hardware expansions available for enhanced video
- Compatible with many Pentagon mods

**ZX Spectrum Next** (Modern FPGA-based, 2017+):
- **Timex Compatibility**: Full support for Timex Hi-Res/Hi-Color modes
- **Pentagon Compatibility**: GigaScreen and other Pentagon modes
- **Layer 2**: 256×192 with 256 colors per pixel (8-bit color)
- **640×256**: High-resolution mode
- **Sprites**: Hardware sprites (128 sprites, 16×16 pixels)
- **Tilemap**: Hardware tilemap layer
- **Control**: Extended Next registers and ports

**eLeMeNt ZX / MB03+ Interface** (Modern):
- **HGFX modes**: Multiple high-resolution graphics modes
- **720×546**: Full PAL resolution
- **512×384**: SuperHiRes mode
- **256-color modes**: True color modes with 256-color palette

**Bobo64** (Rare Czech clone):
- **256×256**: Graphics with 8×1 attributes
- **512×256**: High-resolution mode

**TSConf** (ZX Evolution):
- **Modern graphics modes**: Up to 360×288 resolution
- **Hardware acceleration**: Sprites and blitter
- **Extended palette**: True color support

**state screen mode Detection**:

The `state screen mode` command will:
1. **Auto-detect** current model from emulator configuration
2. **Read mode control ports** (0xFF for Timex, 0xFC for SAM, model-specific for others)
3. **Display active mode** with full specifications:
   - Resolution (width × height)
   - Color depth (colors per pixel/attribute block)
   - Attribute block size (8×8, 8×1, per-pixel)
   - Memory layout (page usage, address ranges)
   - Active layers (for multi-layer systems like Next)
4. **Show compatibility** with other modes if applicable

**state screen mode Output Examples**:

**Standard 128K**:
```
> state screen mode

Model: ZX Spectrum 128K
Video Mode: Standard
============================================
Resolution:      256 × 192 pixels
Color Depth:     2 colors per attribute block
Attribute Size:  8 × 8 pixels
Memory Layout:
  Pixel Data:    6144 bytes (32 lines × 192 pixels)
  Attributes:    768 bytes (32 × 24 blocks)
  Total:         6912 bytes per screen
Active Screen:   Screen 0 (RAM page 5)
Compatibility:   48K/128K/+2/+2A/+3 standard
```

**Timex Hi-Color Mode**:
```
> state screen mode

Model: Timex Sinclair 2068
Video Mode: Hi-Color (Extended Color Mode)
============================================
Resolution:      256 × 192 pixels
Color Depth:     8 colors per attribute line
Attribute Size:  8 × 1 pixels (reduced from 8×8)
Memory Layout:
  Pixel Data:    6144 bytes
  Attributes:    6144 bytes (one byte per line instead of per block)
  Total:         12288 bytes
Port 0xFF:       0x02 (Hi-Color mode enabled)
Advantages:      Significantly reduced attribute clash
Compatibility:   Timex/TC2068 family only
```

**Pentagon GigaScreen**:
```
> state screen mode

Model: Pentagon 128K
Video Mode: GigaScreen (Dual-Screen Interlace)
============================================
Resolution:      256 × 192 pixels (per frame)
Effective:       256 × 192 × enhanced colors
Color Depth:     Interlaced dual-screen for more colors
Frame Rate:      25 Hz effective (50 Hz alternating)
Memory Layout:
  Screen 0:      RAM page 5, offset 0x0000 (6912 bytes)
  Screen 1:      RAM page 7, offset 0x0000 (6912 bytes)
  Total:         13824 bytes (both screens)
Technique:       Rapid alternation between screens (port 0x7FFD bit 3)
                 Creates non-flickering multicolor effect
Advantages:      More colors without attribute clash
Compatibility:   Pentagon hardware/software specific
```

**ZX Spectrum Next Layer 2**:
```
> state screen mode

Model: ZX Spectrum Next
Video Mode: Layer 2 (256-Color Bitmap)
============================================
Resolution:      256 × 192 pixels
Color Depth:     256 colors per pixel (8-bit color)
Attribute Size:  1 × 1 (per-pixel color)
Memory Layout:
  Pixel Data:    49152 bytes (256 × 192 × 1 byte)
  Banks Used:    3 × 16KB banks (pages 8, 9, 10)
  Palette:       256-entry palette, 9-bit RGB (512 colors)
Active Layers:
  Layer 2:       ENABLED (this layer)
  ULA Layer:     Enabled (below Layer 2)
  Sprites:       Enabled (128 hardware sprites available)
  Tilemap:       Disabled
Port 0x123B:     0x03 (Layer 2 enabled, visible)
Advantages:      No attribute clash, 256 simultaneous colors
Compatibility:   ZX Spectrum Next only (2017+ models)
```

**SAM Coupé Mode 4**:
```
> state screen mode

Model: SAM Coupé
Video Mode: Mode 4 (16-Color Per-Pixel)
============================================
Resolution:      256 × 192 pixels
Color Depth:     16 colors per pixel (4-bit color)
Attribute Size:  1 × 1 (no attribute blocks)
Memory Layout:
  Pixel Data:    49152 bytes (2 pixels per byte, 4 bits each)
  Palette:       16-entry palette from 128 colors
VMPR Register:   0x?? (Mode 4 selected)
Advantages:      No attribute clash, free color choice per pixel
Compatibility:   SAM Coupé only
```

**Port 0x7FFD Screen Control**:

```
Port 0x7FFD (Memory Paging and Screen Control):
  Bit 3: Screen select
    0 = Display Screen 0 (RAM page 5)
    1 = Display Screen 1 (RAM page 7)

Example:
  OUT (0x7FFD), 0x08  ; Switch to Screen 1 (bit 3 = 1)
  OUT (0x7FFD), 0x00  ; Switch to Screen 0 (bit 3 = 0)
```

**state screen Output Examples**:

**Brief Mode (Default)**:

```
> state screen

Screen Configuration (Brief)
============================

Model:        ZX Spectrum 128K
Video Mode:   Standard (256×192, 2 colors per 8×8 block)
Active Screen: Screen 0 (RAM page 5)
Border Color: 7

Use 'state screen verbose' for detailed information
```

**Verbose Mode**:

```
> state screen verbose

Screen Configuration (Verbose)
==============================

Model: ZX Spectrum 128K
Active Screen: Screen 0 (normal)

Screen 0 (Normal - RAM Page 5):
  Physical Location: RAM page 5, offset 0x0000-0x1FFF
  Pixel Data:        Page 5 offset 0x0000-0x17FF (6144 bytes)
  Attributes:        Page 5 offset 0x1800-0x1AFF (768 bytes)
  Z80 Access:        0x4000-0x7FFF (bank 1 - always accessible)
  ULA Status:        CURRENTLY DISPLAYED
  Contention:        Active when accessed via 0x4000-0x7FFF

Screen 1 (Shadow - RAM Page 7):
  Physical Location: RAM page 7, offset 0x0000-0x1FFF
  Pixel Data:        Page 7 offset 0x0000-0x17FF (6144 bytes)
  Attributes:        Page 7 offset 0x1800-0x1AFF (768 bytes)
  Z80 Access:        Not currently mapped (page 5 at bank 3)
  ULA Status:        Not displayed
  Contention:        N/A (not mapped)

Port 0x7FFD:  0x05 (bin: 00000101)
  Bits 0-2: 5 (RAM page 5 mapped to bank 3)
  Bit 3:    0 (ULA displays Screen 0)
  Bit 4:    0 (ROM: 128K Editor)
  Bit 5:    0 (Paging enabled)

Note: ULA reads screen from physical RAM page, independent of Z80 address mapping.

Display Mode: Standard (256×192, 2 colors per 8×8)
Border Color: 7
```

#### 6.7 ULA State

Inspect ULA (Uncommitted Logic Array) state - the main chip controlling video, contention, and I/O timing.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `state ula` | | | Show ULA state:<br/>• Border color (3-bit)<br/>• MIC output (tape save)<br/>• Beeper output<br/>• Flash phase<br/>• Contention state<br/>• Current scanline<br/>• Horizontal position in line | 🔮 Planned |
| `state ula timing` | | | Show ULA timing information:<br/>• Frame T-states (48K: 69888, 128K: 70908)<br/>• Current T-state in frame<br/>• Scanline timing (224 T-states/line)<br/>• Contention pattern<br/>• Next interrupt timing | 🔮 Planned |
| `state ula contention` | | | Show memory contention details:<br/>• Contended memory range (0x4000-0x7FFF)<br/>• Current contention state (enabled/disabled)<br/>• T-states added by contention this frame<br/>• Contention pattern (6:5 snowflake) | 🔮 Planned |

**Implementation Notes**:

**Memory Contention**:
- Occurs when CPU accesses screen memory (0x4000-0x7FFF) during active display
- Pattern: 6 T-states contended, 5 T-states non-contended (repeats)
- Only affects specific T-states within each scanline
- Critical for accurate timing of demos and loaders

**ULA Port 0xFE**:
```
OUT:
  Bit 0-2: Border color (0-7)
  Bit 3:   MIC output (tape save)
  Bit 4:   Beeper output
  Bit 5-7: Not used

IN:
  Bit 0-4: Keyboard row data (active low)
  Bit 6:   Tape input (EAR)
  Bit 7:   Not used (always 1)
```

#### 6.8 Audio Device State

Inspect audio hardware state including beeper, AY-3-8912 PSG, General Sound, and Covox devices.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `state audio beeper` | | | Show beeper state:<br/>• Current output level (0/1)<br/>• Last toggle timestamp<br/>• Toggle frequency estimate<br/>• Output waveform visualization<br/>• Whether sound was played since reset via this device | 🔮 Planned |
| `state audio ay` | | | Show brief state for all AY chips available:<br/>• Number of AY chips (1 = standard, 2 = TurboSound, 3 = ZX Next)<br/>• Basic info for each AY: type, active channels, envelope state<br/>• Whether sound was played since reset via each device | 🔮 Planned |
| `state audio ay <index>` | | `<chip-index>` | Show detailed information about selected AY chip (0-based indexing):<br/>• Chip index (0=first chip, 1=second chip for TurboSound)<br/>• Chip type (AY-3-8912, YM2149, etc.)<br/>• All register values (0-15) with decoding<br/>• Channel A/B/C: frequency, volume, mixer state<br/>• Envelope shape, period, and current phase<br/>• Noise period and LFSR state<br/>• I/O ports A/B values and direction<br/>• Whether sound was played since reset via this device | 🔮 Planned |
| `state audio ay <chip> register <N>` | | `<chip-index> <register>` | Show specific AY register (0-15) of specified chip with full decoding and frequency calculations:<br/>**Example: `state audio ay 0 register 0`**<br/>• Register 0: Channel A fine period = 0x123<br/>• Frequency: 432 Hz<br/>• Note: A4 (440 Hz approximately)<br/>• Bit-by-bit decoding with meaning for each register type | 🔮 Planned |
| `state audio gs` | | | Show the GS-slot card's state (classic GS, lightweight player or NeoGS) - the same report as WebAPI `/state/audio/gs`, Lua/Python `gs_state()` and MCP `audio_gs` (`DeviceState::Gs`):<br/>• Device, implementation, firmware / flash image, RAM size, MPAG<br/>• Mailbox status, pending flags, queue counts (single-latch mailbox: the counts mirror the flags, except the lightweight card's param buffer 0..16) and latches<br/>• DAC channels (4, or 8 on NeoGS) with volumes<br/>• Card CPU: PC/SP/AF/halted (`coprocessor: false` on the lightweight card)<br/>• Lightweight player only (the inspector of [gs-debugger A10](../../../inprogress/2026-09-28-debugger-model/gui-card-debugger.md#a10-the-lw-player-on-the-same-slot), W2-W3): `interpreter` {`state` idle / params / command / upload / reply / covox, `text` ("Upload, 12,288 of 38,400 bytes"), `command` (the last command byte), `command_name` (v1.05a), `expected` / `received` (the state's byte counts), `reply_pending`, `reply_next`, `replies_queued`, `params_queued`, `queue_capacity` 16, `selector_expected`, `upload` {`active`, `kind` module / fx, `received`, `total` (from the module header once its 1084 bytes are in, 0 before)}} and `player` {`loaded`, `playing`, `state` empty / playing / stopped, `position`, `pattern`, `row`, `tick`, `speed`, `bpm`, `song_length`, `pattern_count`, `mtstat`, `channels[4]` {`channel`, `sample`, `volume`, `period`, `note`, `rate_hz`}, `modules[]` {`number`, `name`, `playing`, `marker` (P) / (S), `length`, `current`}, `samples[]` (those with data: the Unreal Speccy GS dialog's columns) {`number`, `name`, `volume`, `finetune`, `note`, `priority` (0: module samples have none), `rate_hz`, `channel` (the lowest channel sounding it, -1), `length`, `loop`, `loop_start`, `loop_length`, `effect` (the `*` marker: CURSMP)}, `fx` {`count`, `current`, `stored` false}}; the `strip` adds the interpreter's text when busy and `playing pos P row R`; `gs firmware` answers the v1.05a window variables it mirrors (`source: mirror`)<br/>• NeoGS (`neogs`): stereo mode, flash, GSCFG0 raw and decoded (`gscfg0_flags`), clock, `mpag`, `mpagex` (the last MPAGEX #10 write that took effect) and `extended_paging` (GSCFG0.EXPAG: MPAG sets window 2, MPAGEX window 3; the `strip` then reads `MPAG #03 · MPAGEX #05`), the four windows (flash/RAM page), readiness, LED, interrupts, `sctrl`, SD card, MP3 decoder (chip, DREQ, stream, frames, decode time, input fill), DMA modules and ZX-DMA (`neogs.dma.zx`: mode off / watch / divert, read latch, pending byte and address, bytes read / written / dropped, wait T-states, late starts, watch window; the main CPU's view: `window_start` / `window_end` (#0000 / #3FFF), `card_address` (the module's address), `next_byte` (what the next diverted read returns, peeked), `rom_paged` (the host's ROM at #0000) and `banner`, the debugger's one-liner: "ZX-DMA active: reads at #0000-#3FFF return card RAM @#012345; next byte #A7" while it diverts, "ZX-DMA watching: ..." while it watches, empty when off; in process `DeviceState::ZxDmaBanner(context)`); the GS port trace records each ZX-DMA byte as side `zxdma` (with `card_address`, `host_t`, `wait`, `dropped`; the rows: `gs zxdma`) | ✅ Implemented |
| `gs <action>` | | `reset`, `reset_card`, `nmi`, `send_command <b>`, `send_data <b>`, `read_status`, `read_data`, `send <command> [pre=<b>] [<param> ...] [replies=<n>] [wait=<ms>]`, `conversation [id]`, `switch_personality <z80\|lle\|lw\|lightweight\|ngs\|neogs>`, `dump_module [path]`, `sd_insert <image>`, `sd_eject`, `flash_save`, `stereo_mode [separated\|gs\|mono]` | Drive the GS-slot card like ZX software does; `switch_personality` replaces the card in the GS slot, a slot change applied by a machine restart (`slots gs`, section 14); NeoGS only: SD card slot and flash save, stereo mode of the DAC channels (as on the board / classic GS 50% cross-feed / mono) (carried out on the machine thread - "queued" while it runs; insert/eject: the media rules - while a TTD recording you started runs, an event of the recording at the next frame boundary; a black box session ends) | ✅ Implemented |<br/>`send` is the debugger's send (gs-debugger design §6.4, F6): each byte goes in when the card may take it (data with status bit 7 clear, the command with bit 0 clear), the replies are read, all named by the firmware profile; a parameter count the profile does not take is refused. Every byte is live input (TTD journal). The same as WebAPI `POST /control/audio/gs` `{action: send, value, pre, params, replies, wait_ms}`, MCP `emulator_manage` `gs_send` / `gs_conversation`, Lua `gs_send(command, {pre =, params = {}, replies =})` (never waits) / `gs_conversation([id])`, Python `gs_send(command, pre=, params=, replies=, wait_ms=)` / `gs_conversation(id)`. `state audio gs` carries `protocol` (what the host's conversation is at, from the command log `<slot>.commands` while it records: the command, parameters and replies due, an upload's bytes) and `last_send`
| `state audio covox` | | | Show the Covox / SoundDrive DAC - the same report as WebAPI `/state/audio/covox`, Lua/Python `audio_covox_state()` and MCP `audio_covox` (`DeviceState::Covox`):<br/>• Fitment: `mono` (Covox on #FB) or `quad` (SoundDrive)<br/>• `ports`: the rows this model's decoder routes to it (port, mask, match, decode, gate) - taken from its port map (ZX-Evo: #FB only); the Sinclair models (48K, 128K, +2, +2A, +3) route no Covox port and their configs fit none<br/>• `shared_with_beta128`: Beta-128 registers a DAC row also decodes (SoundDrive mode 1 #1F / #5F) and `shared_port_rule` (Beta-128 owns them while TR-DOS is paged in)<br/>• The four DAC latches (left A/B, right A/B) with mute state<br/>• Last left / right amplitude, whether the DAC was written last frame, DC removal | ✅ Implemented |
| `state execution` / `state exec` | | | Show the execution arbiter (docs/inprogress/2026-10-09-execution-arbiter) - the same report as WebAPI `/state/execution`, Lua/Python `execution_state()` and MCP `execution` (`DeviceState::Execution`):<br/>• Phase; the intent (run / pause) with who set it (origin, client), why and how long ago<br/>• Main loop attached / parked / starting (its thread waits at its start for a command another thread holds), `may_run`, `parked` (nothing executes)<br/>• The command holding the CPU (tag, origin, age, whether it drives the Z80) and the queue behind it<br/>• The run-control claim; outcome counters; `driver_violations` (0 on a correct run) | ✅ Implemented |
| `state rtc` / `rtc` / `cmos` | | | Show the CMOS clock (MC146818 / DS12887; the ZX-Evo AVR's emulation of one) - the same report as WebAPI `/state/rtc`, Lua/Python `rtc_state()` and MCP `rtc` (`DeviceState::Rtc`):<br/>• Chip, the ports the machine wires it to, cell count, NVRAM file, the guest's address latch<br/>• Time base: `host` (host local time plus the offset the guest set), `emulated` (while TTD records), `fixed` (tests)<br/>• Time as the guest reads it now; registers A-D and the alarms decoded<br/>• Every cell as hex, peeked (register C keeps its flags)<br/>Machines: ATM3 (ZX-Evo), PROFI, SCORPION / PROFSCORP with `[HDD] Scheme=SMUC`; elsewhere the reason why not | ✅ Implemented |
| `rtc read <start> [count]` | | `<start> [count]` | CMOS cells as the guest reads them, without side effects (`RtcAccess::Read`, same as WebAPI `GET /rtc/cells`). Numbers: decimal, `0x..`, `#..` or `..h` | ✅ Implemented |
| `rtc write <start> <byte> [byte..]` | | `<start> <bytes>` | Write CMOS cells like the guest (`RtcAccess::Write`, same as WebAPI `POST /rtc/cells`): time registers set the clock, C and D are read-only, the address latch is not touched; marked as a debugger edit while TTD records | ✅ Implemented |
| `state profi` | | | Show the ZX Profi board chips - the same report as WebAPI `/state/profi`, Lua/Python `profi_state()` and MCP `profi` (`DeviceState::ProfiPeripherals`):<br/>• The port map in force: `[PROFI] ExtPorts` (`cpm` / `sys` / `v003`), the DOS latch, CP/M, ROM14, hi-res, whether the long extended map answers now<br/>• The 8255: control word, direction and output latch of A, B and the two halves of C<br/>• The 8253 baud timer (v5): per counter mode, count, OUT, GATE<br/>• The 8251 USART (v5): mode and command words, baud, status flags, byte counters, and the `#B3` COM interrupt-enable latch<br/>Peeked, nothing changes. Machines: PROFI, PROFI3 (no COM port), PROFI-PLUS; elsewhere the reason why not | ✅ Implemented |
| `state isa` / `isa` | | | Show the ISA slots (the Sprinter's two ISA-8 slots) - the same report as WebAPI `/state/isa`, Lua/Python `isa_state()` and MCP `isa` (`DeviceState::Isa`): the `#9FBD` latch (A19-A14, AEN, RESET), whether window 3 shows a slot now, and per slot the configured and fitted card, why a configured card is not fitted, the card's own fields and cycle counters (a 3C509B also its ID port under `resources.id_port`). Other machines: "no ISA slots on this machine". The ZX-bus adapter (slot 1 by default, ISA phase I2) adds `zx_bus`: the General Sound / NeoGS behind it, its ports `#B3` / `#BB` / `#33` (CPU `#C0B3` / `#C0BB` / `#C033` with window 3 = `#D4`), its reset from ISA RESET DRV, its mailbox status | ✅ Implemented |
| `isa irq` | | | The ISA interrupt lines only (the same report, cut down): `irq_summary`, `pio_port_b` (mode, lines, latched inputs, read value, direction, mask, interrupt control, vector, pending, under service) and per slot `irq_line` (the card's IRQ, PB0 / PB1, who drives the line - a pin nobody drives reads high through the 3.9 kOhm pull-up - level, the card's request and cause, the PIO's bit-mode setup for that bit, and whether it reaches the CPU: IM 2 vector, table, daisy-chain order, or why not) | ✅ Implemented |
| `isa journal [n\|clear\|on\|off]` | | | The ISA access journal (`IsaAccess::Journal`, same as WebAPI `GET /state/isa/journal`): the last n accesses with frame, T, PC, slot, read / write / stall, the ISA and CPU address, the card's register name and the value, the interrupt events, and `irq_events` (the interrupt events from their own ring, which polling does not flush); `clear`, `on`, `off` | ✅ Implemented |
| `network frames [link] [file.pcap]` / `network frame <link> <hex>` | | | The Ethernet gateway's capture of the frame-level cards (`EthernetAccess`): one line per frame (index, frame, direction, port, length, summary), or the whole capture as a pcap file; `frame` queues a frame towards the card at the next frame boundary | ✅ Implemented |
| `isa io <slot> <address> [value]` / `isa mem ...` / `isa peek <slot> <address> [mem]` / `isa reset` / `isa latch <value>` | | | One ISA cycle at a 20-bit ISA address (`IsaAccess::Execute`, same as WebAPI `POST /control/isa`): read, or write the value; `peek` shows what the card answers without side effects; `reset` pulses RESET DRV to both slots; `latch` writes `#9FBD`. An empty slot reads `#FF`. A tool edit while TTD records | ✅ Implemented |
| `state audio channels` | | | Show audio mixer state for all sound sources:<br/>• Beeper: ON/OFF, level<br/>• AY chips: per-channel ON/OFF, volume<br/>• General Sound: active channels, levels<br/>• Covox: current level<br/>• Master output level, mute state, and the live core sample rate (`sample_rate_hz` in the WebAPI master block — follows the `audio_rate` pin, see section 7) | 🔮 Planned |

**AY-3-8912 Registers**:

| Register | Function | Bits |
| :--- | :--- | :--- |
| 0-1 | Channel A period (fine/coarse) | 12-bit |
| 2-3 | Channel B period | 12-bit |
| 4-5 | Channel C period | 12-bit |
| 6 | Noise period | 5-bit |
| 7 | Mixer control/enable | 8-bit |
| 8-10 | Channel A/B/C amplitude | 5-bit each |
| 11-12 | Envelope period | 16-bit |
| 13 | Envelope shape | 4-bit |
| 14-15 | I/O ports A/B | 8-bit each |

#### 6.9 Implementation Strategy

**Command Handler Architecture**:

All `state` commands will be implemented in a dedicated `StateInspector` class that aggregates data from various emulator subsystems:

```cpp
class StateInspector
{
public:
    StateInspector(EmulatorContext* context, PortMapper* portMapper, PortDecoder* portDecoder);
    
    // Memory Configuration & Paging
    std::string GetMemoryInfo();           // Complete memory state (ROM + RAM + paging)
    std::string GetRAMInfo();               // RAM banks only
    std::string GetROMInfo();               // ROM configuration and signature
    std::vector<MemoryChange> GetMemoryHistory(size_t count);  // Paging history
    
    // Port Inspection
    std::string GetAllPorts();              // All available ports from PortMapper with decoding info
    std::string GetPortValue(uint16_t port);  // Specific port with full decoding (address + value)
    std::string DecodePortValue(uint16_t port, uint8_t value);  // Decode arbitrary port value
    
    // System Variables
    std::string GetSystemVariables();
    std::string GetSystemVariable(const std::string& name);
    std::string GetSystemVariablesByCategory(const std::string& category);
    
    // Tape State
    std::string GetTapeStatus();
    std::string GetTapeBlocks();
    std::string GetTapeBlockInfo(size_t blockIndex);
    
    // Disk State
    std::string GetDiskStatus(char drive);
    std::string GetDiskGeometry(char drive);
    std::string GetDiskCatalog(char drive);
    std::string GetFDCState();
    
    // Screen State
    std::string GetScreenConfig();
    std::string GetScreenMode();
    std::string GetScreenAttrs();
    
    // ULA State
    std::string GetULAState();
    std::string GetULATiming();
    std::string GetULAContention();
    
    // Audio State
    std::string GetBeeperState();
    std::string GetAYState();                    // Brief state for all AY chips
    std::string GetAYState(uint8_t chipIndex);   // Detailed state for specific AY chip
    std::string GetAYRegister(uint8_t reg);      // Specific register decoding
    std::string GetGeneralSoundState();          // General Sound device state
    std::string GetCovoxState();                 // Covox DAC state
    
private:
    EmulatorContext* _context;
};
```

**Integration Points**:

1. **CLI Interface** (`CLIProcessor`):
   - New handler: `HandleState(const ClientSession& session, const std::vector<std::string>& args)`
   - Parses subsystem and subcommand
   - Delegates to `StateInspector` methods
   - Formats output for text display

2. **WebAPI Interface** (`AutomationWebAPI`):
   - **Base URL**: `http://localhost:8090/api/v1/emulator`
   - **Two endpoint patterns supported:**
     - `GET /api/v1/emulator/{id}/state/audio/*` - Target specific emulator by UUID or index
     - `GET /api/v1/emulator/state/audio/*` - Use active/most recent emulator (no ID required)
   - Returns JSON-formatted audio state data
   - **Emulator Addressing**: `{id}` can be either:
     - **UUID**: Full emulator UUID string (e.g., "550e8400-e29b-41d4-a716-446655440000")
     - **Index**: Zero-based numeric index (e.g., "0", "1", "2")
   - **Emulator Selection**: If specified ID/index doesn't exist, falls back to most recent emulator
   - Examples:
     - `GET http://localhost:8090/api/v1/emulator/0/state/audio/ay` - AY overview (emulator index 0)
     - `GET http://localhost:8090/api/v1/emulator/550e8400-e29b-41d4-a716-446655440000/state/audio/ay` - AY overview (by UUID)
     - `GET http://localhost:8090/api/v1/emulator/state/audio/ay` - AY overview (active emulator)
     - `GET http://localhost:8090/api/v1/emulator/0/state/audio/ay/0/register/0` - AY register 0 (emulator 0)
     - `GET http://localhost:8090/api/v1/emulator/state/audio/beeper` - Beeper state (active emulator)
     - **OpenAPI Specification**:
     - **Available at**: `GET http://localhost:8090/api/v1/openapi.json`
     - Provides machine-readable API documentation in OpenAPI 3.0 format
     - **⚠️ Manually Maintained**: This specification is NOT auto-generated. All API changes must be manually reflected in the OpenAPI JSON.
     - **CORS Support**: Fully enabled for cross-origin requests from web interfaces
     - **Usage with Swagger UI**:
       1. Pull and run Swagger UI: `docker pull swaggerapi/swagger-ui && docker run --name unreal-speccy-swagger-ui -p 8081:8080 -e SWAGGER_JSON_URL=http://localhost:8090/api/v1/openapi.json swaggerapi/swagger-ui`
       2. Open browser: `http://localhost:8081`
       3. Swagger UI automatically loads the API spec - explore and test all endpoints interactively!
     - **Usage with Postman**:
       1. Open Postman → Import → Link
       2. Enter: `http://localhost:8090/api/v1/openapi.json`
       3. Import as collection for full API testing
     - **Usage with curl**:
       ```bash
       curl http://localhost:8090/api/v1/openapi.json | jq .
       ```
     - **Benefits**:
       - Automatic API discovery
       - Interactive testing interface
       - Request/response schema validation
       - Code generation for multiple languages
       - Always up-to-date documentation
       - CORS enabled for web integration

3. **Python Bindings**:
   ```python
   # Python API examples
   state = emulator.state
   print(state.memory())          # All memory info
   print(state.memory.rom())      # ROM only
   print(state.ram())             # Shortcut for RAM
   print(state.ports())           # All available ports
   print(state.port(0xFE))        # Specific port
   print(state.sysvars.PROG)      # System variable
   print(state.tape())            # Tape status
   print(state.screen.mode())     # Video mode
   print(state.audio.ay())        # All AY chips overview
   print(state.audio.ay(0))       # Detailed AY chip 0 info
   print(state.audio.ay(0).register(0))  # AY chip 0 register 0
   print(state.audio.beeper())    # Beeper state
   ```

4. **Lua Bindings**:
   ```lua
   -- Lua API examples
   print(emu.state.memory())      -- All memory info
   print(emu.state.memory.rom())  -- ROM only
   print(emu.state.ram())         -- Shortcut for RAM
   print(emu.state.ports())       -- All available ports
   print(emu.state.port(0xFE))    -- Specific port
   print(emu.state.sysvars.PROG)  -- System variable
   print(emu.state.tape())        -- Tape status
   print(emu.state.screen.mode()) -- Video mode
   print(emu.state.audio.ay())    -- All AY chips overview
   print(emu.state.audio.ay(0))   -- Detailed AY chip 0 info
   print(emu.state.audio.ay(0).register(0)) -- AY chip 0 register 0
   print(emu.state.audio.beeper()) -- Beeper state
   ```

**Data Sources**:

Each state command reads from specific emulator components:

| State Subsystem | Primary Data Source | Additional Sources |
| :--- | :--- | :--- |
| `memory` | `Memory` class, `CONFIG` struct | Port 0x7FFD/0x1FFD monitor, paging history buffer |
| `ports` | `PortMapper` registry, `PortDecoder` | Model configuration, interface list, peripheral registry |
| `port` | `IO` class, port I/O history buffer | `PortMapper` for device info, `PortDecoder` for address decoding, device-specific value decoders |
| `sysvars` | `Memory` (0x5C00-0x5CB5) | System variable definitions table |
| `tape` | `Tape` class | Current tape image metadata, block list |
| `disk` | `BetaDisk`/`PlusDisk` classes | FDC registers, disk image, DOS detector |
| `screen` | `Screen` class, `ULA` | Port 0x7FFD bit 3, memory banking, video mode flags |
| `ula` | `ULA` class | T-state counter, scanline position, contention logic |
| `audio` | `Beeper`, `TurboSound` classes | AY register state, mixer configuration |

**Output Formatting**:

- **CLI**: Human-readable tables with aligned columns
- **WebAPI**: JSON with full type information
- **Python/Lua**: Native objects (dicts, tables) for programmatic access

**Performance Considerations**:

- State queries are read-only, no emulation side effects
- Most queries complete in <1ms (simple memory/register reads)
- History queries may take longer for large buffers
- `watch` subcommands use event-driven updates (no polling)

**Future Enhancements**:

- **Live Watch Mode**: Real-time terminal UI with auto-refresh for all state subsystems
- **State Diff**: Compare state between two points in time (e.g., before/after ROM switch)
- **State Export**: JSON/XML export for external analysis and archiving
- **State Alerts**: Trigger on specific state changes (e.g., memory paging changed, port accessed, ROM switched)

### 7. Emulator Instance Settings

Commands to configure emulator instance behavior and performance characteristics. These settings control how the emulator handles I/O operations and execution speed.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `setting list` | `settings` | | Display all emulator settings with their current values | ✅ Implemented |
| `setting <name> <value>` | `set` | `<setting-name> <value>` | Change a specific setting value | ✅ Implemented |
| `setting fast_tape <on\|off>` | | `on` or `off` | Enable/disable fast tape loading. When enabled, tape operations execute at maximum speed without audio emulation, significantly reducing loading times. | ✅ Implemented |
| `setting turbo_tape <on\|off>` | | `on` or `off` | Enable/disable turbo tape loading (feature `turbotape`). While a tape signal plays out, the emulator runs at warp speed — custom loaders included. Composes with `fast_tape`: trapped blocks load instantly, the remaining signal path runs at warp. | ✅ Implemented |
| `setting audio_rate <value>` | | `<rate>` or `auto` | Pin the core audio sample rate for this run — one of `44100`, `48000`, `88200`, `96000`, `176400`, `192000`, or `auto` to follow the resolution chain (connected device rate > `[SOUND] CoreRate` > 44100). Runtime only, never persisted to the ini. Applied at the next frame boundary; deferred while a recording is in progress. | ✅ Implemented |
| `setting fast_disk <on\|off>` | | `on` or `off` | Enable/disable fast disk loading (feature `fastdisk`, on by default). When enabled, floppy controller timing is shortened and the TR-DOS ROM read loops are trapped, so disk access is almost instant. Refused while TTD holds it off (recording, replaying history, or sitting in history). | ✅ Implemented |
| `setting turbo_fdc <on\|off>` | | `on` or `off` | Enable/disable turbo FDC mode. Accelerates WD1793 FDC operations for faster disk I/O. | 🔮 Planned |
| `setting speed <value>` | `setting max_cpu_speed` | `1`, `2`, `4`, `8`, `16` or `unlimited` (also `max`) | Host speed multiplier: the emulated machine runs N times faster than real time (`1` = normal speed; on a 3.5 MHz machine `2` behaves like 7 MHz, `16` like 56 MHz). Applied at the next frame. A number also switches turbo mode off; `unlimited` switches turbo mode on (feature `turbomode`: run as fast as the host allows). While TTD records only `1` is accepted: other numbers print `Error: Cannot set speed Nx while TTD recording is active (only 1x)`; `unlimited` (turbo) is accepted. While a history the user recorded is kept (stopped, paused, loaded) the speed is refused too, with the reason (`TTD holds a history recorded at 1x: discard it to change the speed`): frame timing is part of the recording, so the control is refused rather than the history dropped; after a recording the speed stays 1x while its history is kept (it comes back only once there is none). A black box refuses nothing (it stops before the machine runs faster). Re-selecting the current speed changes nothing. The `set.speed` action is unavailable meanwhile (the `actions.unavailable` readout names it). | ✅ Implemented |
| `setting effective_speed` | `setting effective` | none (read-only) | The CPU clock multiplier in effect: the host `speed` x the machine's own hardware turbo (TS-Conf 3.5 / 7 / 14 MHz, Scorpion, ATM). A guest raises it by itself, also while TTD records and holds the host speed at 1x. `setting list` shows it as `effective`. A value is refused: `Error: effective_speed is read-only ...`. Same number as WebAPI `effective_speed`, Lua/Python `get_speed().effective` and `emulator.stats` `cpu.multiplier`. | ✅ Implemented |
| `setting turbo_audio <on\|off>` | | `on` or `off` | Keep generating audio (at a raised pitch) while turbo mode runs. Off (the default) mutes audio in turbo mode. Applied at once if turbo is running. | ✅ Implemented |
| `setting cpu_frequency <value>` | | `<MHz>` | Set exact CPU frequency in MHz. Alternative to multiplier setting. Valid range: 3.5 - 112.0 MHz. | 🔮 Planned |
| `setting reset` | | | Reset all settings to default values | 🔮 Planned |

**Implementation Details**:

**Setting Categories**:

1. **I/O Acceleration Settings**:
   - `fast_tape`: Bypasses audio emulation and timing for tape operations (feature `fasttape`)
   - `turbo_tape`: Warps emulation speed while a tape signal path plays out, custom loaders included (feature `turbotape`)
   - `fast_disk`: Shortens floppy controller timing and traps the TR-DOS ROM read loops (feature `fastdisk`)
   - `turbo_fdc`: Removes WD1793 command delays

2. **CPU Performance Settings**:
   - `speed` (alias `max_cpu_speed`): host speed multiplier 1, 2, 4, 8, 16, or `unlimited` (turbo mode)
   - `turbo_audio`: keep audio on in turbo mode
   - `effective_speed` (alias `effective`): read-only, host speed x the machine's hardware turbo
   - Only 1x while TTD records; see "Acceleration lock" in the TTD section
   - `cpu_frequency`: Direct frequency control in MHz
   - Affects: instruction timing, video frame timing, audio sample rate

3. **Audio Settings**:
   - `audio_rate`: Runtime pin for the core audio sample rate — the rate the DSP stack and every capture/recording run at
   - Resolution chain: runtime pin > connected audio device rate > `[SOUND] CoreRate` (ini — headless only, a connected device always outranks it) > 44100
   - A pinned rate beats even the device rate, which is what fixed-rate headless recordings need; `auto` lets UI clients switch dynamically as the audio device changes
   - The sound character and the sound hardware's listening choices ([mixer channels and settings](../audio/mixer-channels-and-settings.md#4-sound-settings)): `ay_voicing`, `ay_room`, `ay_punch`, `beeper_punch`, `ay_stereo`, `ay_chip`, `fm_trim_db`, `neogs_stereo`, `covox_dc_removal`, `fir_filter`; a part the machine does not have reads `unavailable`

4. **Compatibility Settings** (Future):
   - `timing_model`: `accurate` | `fast` | `compatible`
   - `contention_model`: `full` | `simplified` | `none`
   - `interrupt_timing`: `exact` | `frame` | `scanline`

**Common Settings**:

| Setting | Type | Default | Valid Values | Description |
| :--- | :--- | :--- | :--- | :--- |
| `fast_tape` | Boolean | `on` | `on`, `off` | Fast tape loading mode (backed by the `fasttape` runtime feature) |
| `turbo_tape` | Boolean | `on` | `on`, `off` | Turbo tape loading mode (backed by the `turbotape` runtime feature) |
| `fast_disk` | Boolean | `on` | `on`, `off` | Fast disk loading (backed by the `fastdisk` runtime feature) |
| `turbo_fdc` | Boolean | `off` | `on`, `off` | Turbo FDC operations |
| `speed` (alias `max_cpu_speed`) | Integer/String | `1` | `1`, `2`, `4`, `8`, `16`, `unlimited` | Host speed multiplier; `unlimited` = turbo mode (feature `turbomode`) |
| `effective_speed` (alias `effective`) | Integer | `1` | read-only | Host speed x the hardware turbo: the CPU clock multiplier in effect |
| `turbo_audio` | Boolean | `off` | `on`, `off` | Audio stays on in turbo mode |
| `cpu_frequency` | Float | `3.5` | `3.5` - `112.0` | CPU frequency in MHz |
| `audio_rate` | Integer/String | `auto` | `44100`, `48000`, `88200`, `96000`, `176400`, `192000`, `auto` | Core audio rate pin (runtime only; `auto` follows device > `[SOUND] CoreRate` > 44100) |
| `ay_stereo` | String | `[SOUND] AYStereo` | `abc`, `acb`, `mono` | The AY socket's stereo mixing (runtime only) |
| `ay_chip` | String | the chip's | `ay8910`, `ym2149` | The AY socket's DAC curve; `ym2203` and fixed with a TurboSound FM |
| `fm_trim_db` | Number | `[SOUND] TSFM_FmLevelDb` | `-12` .. `12`, 0.5 dB steps | YM2203 FM level (TurboSound FM, ZX-MultiSound); `unavailable` without one |
| `neogs_stereo` | String | `[NGS] StereoMode` | `separated`, `gs`, `mono` | The NeoGS listening choice |
| `covox_dc_removal` | Boolean | `off` | `on`, `off` | Covox / SounDrive DC offset removal; `unavailable` without one |
| `fir_filter` | Boolean | the `soundhq` feature | `on`, `off` | Sound HQ: the AY FIR decimation and the character chains |
| `timing_model` | String | `accurate` | `accurate`, `fast`, `compatible` | Timing emulation model |

**Use Cases**:

1. **Fast Loading**: Reduce load times for development
   ```
   setting fast_tape on
   setting fast_disk on
   # Load tape/disk, then disable for accurate emulation
   setting fast_tape off
   setting fast_disk off
   ```

2. **Turbo Mode**: Maximum speed for automated testing
   ```
   setting speed unlimited
   setting turbo_audio off
   ```

3. **Accurate Emulation**: Precise timing for demos/games
   ```
   setting speed 1
   setting fast_tape off
   setting fast_disk off
   ```

4. **Custom CPU Speed**: Test at specific frequency
   ```
   setting cpu_frequency 7.0    # 7MHz (Pentagon timing)
   setting cpu_frequency 14.0   # 14MHz (ultra-fast)
   ```

5. **Fixed-Rate Audio Recording**: Headless capture at a chosen rate
   ```
   videorecord start h264 out.mp4 --audio-rate 96000   # pin + record in one step
   # or explicitly:
   setting audio_rate 96000
   videorecord start h264 out.mp4
   setting audio_rate auto      # release the pin afterwards
   ```

**Notes**:
- Setting changes take effect immediately
- Fast modes may affect timing-sensitive software (demos, loaders)
- Settings persist for the emulator instance lifetime
- Different instances can have different settings
- Settings are NOT saved between sessions (use configuration files for persistence)
- `unlimited` CPU speed runs as fast as host allows (useful for automated tests)
- `audio_rate` is a runtime pin, never written to the ini; `auto` makes the rate follow the connected audio device (UI clients switch dynamically), falling back to `[SOUND] CoreRate` only when no device is attached
- Python/Lua bindings provide programmatic setting control

**Implementation**:
- Settings managed via `EmulatorContext::config` structure
- Changes trigger appropriate subsystem updates
- CLI: `CLIProcessor::HandleSetting()`
- WebAPI: `/api/v1/emulator/{id}/settings` and `/api/v1/emulator/{id}/settings/audio_rate` endpoints
- Python: `emulator.set_setting(name, value)`; audio rate also via `emulator.set_audio_rate(rate)` / `emulator.get_audio_rate()`
- Lua: `emulator:set_setting(name, value)`; audio rate also via `set_audio_rate(rate)` / `get_audio_rate()`

---

### 8. Time-Travel Debugging (TTD)

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../debugger/time-travel-debug/README.md)

Record a per-frame checkpoint timeline of the running emulator, then seek backwards to any captured point and replay forward with full determinism. GDB/LLDB clients reach the same engine through the reverse-execution packets (`bs` / `bc`, advertised as `ReverseStep+` / `ReverseContinue+`; see [gdb-protocol.md](./gdb-protocol.md)).

**Background design:** [time-travel-debugging-tdd.md](../debugger/time-travel-debug/time-travel-debugging-tdd.md). This section describes what the CLI handlers (`core/automation/cli/src/commands/cli-processor-ttd.cpp`) actually accept and print today. The same rules apply to the WebAPI, Lua and Python surfaces, which all call the same `TTDControl` methods (the time-travel controller behind them).

**Feature flag:** `timetravel` (alias `ttd`). You do not have to switch it on yourself: `ttd start` turns on `timetravel` (and the `debugmode` flag it needs, because TTD sees memory writes through the debug write path) when they are off. `ttd stop` turns `debugmode` back off only if `ttd start` was the one that switched it on; `timetravel` stays on. `ttd status` works at any time.

All `ttd` subcommands act on the currently selected emulator instance. Frame numbers are absolute (the emulator's frame counter), and `tinframe` is the t-state offset inside that frame (default 0, except for `seek`).

**A seek to a frame without `tinframe`** lands at that frame's **end** (D13): the machine state and the picture are the frame's final ones, the same as `{frame N+1, tinframe 0}`; `arrived_at` names it `{N, <length of frame N>}`. When the history ends inside frame N (a recording paused at the present) it lands at that end. A frame step from there counts from `{N+1, 0}`. With `tinframe` (also 0) it lands exactly there and shows what the beam drew up to that point - at a frame's start, the previous frame's final picture. Ask for `tinframe 0` to land at the frame's start.

**One implementation behind every surface.** The CLI, WebAPI (and MCP through it), Lua and Python turn their input into a verb of `ttd::TTDControl` (`core/src/debugger/ttd/ttdcontrol.h`) and print its reply in their own form. Checks, refusals and their messages are therefore the same everywhere: a refusal while recording is the same sentence on the CLI (`Error: ...`), the WebAPI (409 with `message`), Lua (`false, reason` or `ok = false, error`) and Python (`RuntimeError`, or `ValueError` for a bad argument). Numbers take decimal or hex as `0x..`, `#..` or `$..`. `tools/verification/ttd-surface-contract/` checks the surfaces against each other on a running application.

#### Command Reference

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `ttd status` | `ttd info` | — | Print the session: origin, recorded machine, state, frame range, checkpoint count, page store, heap, write journal, coverage index, bookmark count. See "Status fields" below. | ✅ Implemented |
| `ttd info <path>` | `ttd file-info <path>` | `<path>` | Describe a `.ttd` file **without loading it** and without an emulator: size, frame range, checkpoints, sections and the recorded machine (model, ROM signature, General Sound card, TurboSound slot device, fitted devices). See "Reading a file before loading it" below. | ✅ Implemented |
| `ttd start` | `ttd record` | `[--journal \| -j] [--black-box [--minutes N]]` | Start recording. Captures a baseline checkpoint, then one checkpoint per frame. `--journal` also records the write journal (off by default; see "The write journal" below). `--black-box` records as the black box (the engine): the last `N` minutes (default 5, 1..1440), turbo and a host speed above 1x stay free - the recording stops before them, history kept; without it the recording holds real speed. Prints `Already recording (no-op)` if a recording is running. | ✅ Implemented |
| `ttd journal` | — | `[on \| off \| status]` *or* `build [from-frame] [to-frame]` *or* `build-cancel` | The write journal: "who wrote this address last" answered at once. `on` / `off` switch it at any moment, also while recording (each on-off span is a segment). `build` builds it by replaying frames `from`..`to` (default: the whole session), about 2-4 ms per frame; not while recording. `build-cancel` (alias `cancel`) stops a build that runs (verb `journal-build-cancel`: WebAPI `POST /ttd/journal/build/cancel`, MCP `time_travel` `journal_build_cancel`, Lua `ttd_cancel_journal_build()`, Python `emu.ttd_cancel_journal_build()`, action `ttd.journal_build_cancel`). No argument or `status`: on/off, records, and the spans it covers. | ✅ Implemented |
| `ttd stop` | — | — | Stop recording. History is kept and can be browsed (seek, step, find-last). Prints `Not recording (no-op)` when nothing records. | ✅ Implemented |
| `ttd invalidate` | `ttd clear`, `ttd reset` | `[reason]` | Drop all history (checkpoints, journals, markers, bookmarks) and return to `idle`. The live machine is not touched. | ✅ Implemented |
| `ttd limit` | `ttd history-limit` | `[frames <n>] [bytes <n>[K\|M\|G]]` *or* `off` | Bound the history in memory. With a recording folder (`recording_folder`: the black box, unreal-qt) nothing is released: segments outside the window (the newest `frames` over all branches, the active lineage's last `frames`, the segments the recording continues from) leave memory once their file is complete and stay seekable, a seek into one reads its file back into a read-back cache (4 segments, least recently used first); over `bytes` the cache goes first, then the oldest segments. Journals and bookmarks stay, the session start does not move, the files stay until the session ends. Without a folder, while recording, the oldest checkpoints (one per frame) are released once there are more than `frames` of them or their data (RAM pages + device blobs, compressed) exceeds `bytes`; the session start moves forward and the input, port, external-event and bookmark records before it go too, so a file saved afterwards replays its remaining frames exactly. Two checkpoints always stay. `0` = no limit (the default), a value not given is kept, `off` clears both; no arguments prints the limit, the history range, the bytes held, how many checkpoints were released and the disk tier (segments on disk only, the read-back cache). The limit stays for later recordings of this instance. | ✅ Implemented |
| `ttd seek` | `ttd goto` | `<frame> [tinframe]` *or* `--bookmark <label>` (`-b`) | Seek to a point in the timeline. `<frame>` alone is the frame's end on the engine (see above). Prints `Seek reached target (frame=…, tInFrame=…)`, or `Seek halted at (…)` plus the reason (external-event marker with its kind and reason, or target out of range). | ✅ Implemented |
| `ttd step-back` | `ttd back`, `ttd sb` | — | Step back one frame, keeping the position inside the frame. | ✅ Implemented |
| `ttd step-forward` | `ttd forward`, `ttd sf` | — | Step forward one frame inside recorded history (never extends the timeline). | ✅ Implemented |
| `ttd step-instruction` | `ttd si-back`, `ttd si-forward` | `[back \| forward \| fwd]` | Step one instruction. `step-instruction` alone and `si-back` step back; `step-instruction forward`/`fwd` and `si-forward` step forward. | ✅ Implemented |
| `ttd reverse-step` | `ttd rs` | `[--count N]` *or* `[--tstates T]` *or* `[--scanlines L]` | Step back N instructions (default 1), back T t-states, or back L scanlines of the machine (`t_line` each; the reply's `tstates` says how many); the t-state forms land on the nearest instruction start at or before the target. More than one: `Bad Request`. The verb's `scanlines` option on every plane: WebAPI `POST /ttd/reverse-step` `{scanlines}`, MCP `time_travel` `reverse_step` `scanlines`, Lua `ttd_reverse_step_scanlines(n)`, Python `emu.ttd_reverse_step_scanlines(n)`, actions `ttd.step_back_scanline` / `ttd.step_forward_scanline` (`count`). | ✅ Implemented |
| `ttd reverse-step-over` | `ttd rso` | - | Step back over: one instruction back, but when that instruction is the return (RET, RET cc, RETI, RETN) of a routine, back past the whole routine to the instruction at this stack level before it - the CALL / RST that entered it, or the instruction an interrupt came after; nested calls and interrupts inside are passed over (the stack level of each instruction's start decides). Every other instruction, a POP included, is one step back. When the routine's start is out of reach (older than the history, or behind a barrier) the machine stays on the return and the reply says so. The debuggers' Shift+F8. Every plane: WebAPI `POST /ttd/reverse-step-over`, MCP `time_travel` `reverse_step_over`, Lua `ttd_reverse_step_over()`, Python `emu.ttd_reverse_step_over()`, action `ttd.reverse_step_over`. There is no reverse step out. | ✅ Implemented |
| `ttd reverse-continue` | `ttd rc` | `--pc <A> [--pc <B> ...] [--phys-page <P>\|rom] [--all \| --first-per-pc] [--limit N] [--before-frame <F> [--before-tin <T>] \| --before <T>] [--from-frame <F>] [--condition <expression>]` | Run backward until the PC equals any of the given addresses. Reports the hit, a blocking marker, or "no match (reached session start)", and the part of history it searched (`Searched: frame … .. frame …`). `--phys-page` keeps only instructions run from that page (`rom`: from the ROM), so one Z80 address on two banks is two searches. `--all` lists every hit newest first (frame, T-state, PC, page; up to `--limit`, default 100, at most 10000) without moving the machine; a cut list ends with `More: --before <T>`. `--first-per-pc`: the same list with one hit per PC, its newest (when did each of these PCs last run), in one walk that ends once every PC has its hit; the PCs that did not run in the window are named. `--before-frame` / `--before-tin` or `--before` (machine T): at or before that point; `--from-frame`: not older. `--condition` (last, the rest of the line): only hits where that breakpoint condition holds at the instruction's start, with the machine as the replay has it there, as a live execution breakpoint checks it (`x@prev` refused, `HITS` reads 0); the Qt debugger's Run Back passes its breakpoints' conditions this way. As a [job](#19-jobs) (`jobs start ttd reverse-continue pcs=... [all=true ...]`, `async=true` on the other planes): the same answer when it ends, the frames of the window as progress, a cancel stops it at a frame boundary. | ✅ Implemented |
| `ttd probe-frames` | `ttd pf` | `<exec\|read\|write\|port-in\|port-out> <address> [--end <A>] [--page <N>] [--port-mask <M>] [--if "COND"]` or `--probes '[{...}, ...]'`, plus `[--from-frame F] [--to-frame T] [--limit N]` | In which frames did a game profile's probe fire (feedback item 7, [TTD analysis feedback](../../../inprogress/2026-10-28-ttd-analysis-feedback/README.md)): the probes in the profile's shape (`probe`, `address`, `end`, `page` - a RAM page, `address` then its offset -, `port_mask`, `if` - the core condition language), at most 16. Each complete recorded frame of the window is replayed from its checkpoint with the probes armed as taps of the replay's own sink, so they match as in real time (banks, port masks, the condition with its operands); the live haptics, the user's breakpoints and the deck hear nothing, and the machine is put back where it stood. A frame the coverage index proves free of every memory probe is not replayed; a frame a replay barrier cuts is skipped and counted. One line per probe: its frames (with `xN` for N hits in a frame), `frame_count` and `hit_count` over the window; a condition that does not compile shows `not armed` and the reason. `--limit` frames per probe (default 1000, at most 10000); when every list is full, `More: --from-frame F`. A running recording is paused for the query. | ✅ Implemented |
| `ttd timeline` | `ttd tl` | `[--from-frame F] [--to-frame T] [--min-phase-ms N] [--no-ports] [--buckets] [--limit N] [--bucket-size N] [--file PATH [--branch B]]` | The recording cut into phases ([TD-5](../../../inprogress/2026-10-31-ttd-timeline-summary/design.md)): per frame the facts the session already holds - coverage distinct keys, changed RAM pieces and screen frames (a frame that wrote a byte the picture reads in its video mode there, every video family), frames that started halted, IN / OUT / sector / vector counts, keys pressed and other input, IN / OUT per port-map device, sectors per media slot read from the host, frames each device memory region (card RAM, video RAM, font) and each device state blob (`device.<instance>`: registers, latches; a blob that changed in every frame of the window, a clock, is named once in `states_every_frame` instead) changed in, border / paging / frame length changes - and the phases they make: frames tagged over a window of `--min-phase-ms` (default 200) and cut at frame precision into runs of the same activity (`tape`, `disk`, `net`, `sound`, `screen`, `burst`, `halt`; `input` and `paging` mark a phase), a run shorter than that joining its closest neighbour. `--buckets` adds an overview of `--limit` buckets (default 20, at most 500), which never changes the phases. Each phase gives its frames, tags, summed facts and the busiest frame. Also the markers, bookmarks and engine events of the window, and `missing[]`: each fact the session cannot give, with the reason. Reads only the recording (no replay, the machine stays); `--no-ports` skips the per-device port counts. `--file` reads a `.ttd` file or a recording's folder on the emulator's machine without loading it: the file goes into a session of its own with no machine, built as a load builds it, so the answer is the one `ttd timeline` gives after loading the file (the HALT waits and, off the ULA models, the screen layouts are not in a file: `missing[]` says so); this session and machine are untouched and nothing parks; `--branch` (an id, a GUID or a name, default the branch the file saved as active) picks the line; the reply adds `file`, `branch` and `model`; the port map and the frame rate are this instance's when it is of the recorded model, on another `missing[]` names `ports`. WebAPI `GET /ttd/timeline`, Lua / Python `ttd_timeline`, MCP `time_travel timeline` | ✅ Implemented |
| `ttd cause` | `ttd cause-chain` | `<addr>[:page]` *or* `<reg>` `[--frame F [--tin T]] [--depth N] [--links N] [--frames N] [--flags]` | The cause chain ([design](../../../inprogress/2026-11-02-ttd-cause-chain/design.md)): where the value of a memory byte or a register at a moment (default: the current position) came from. Replays the frames it needs with the instruction and bus hooks and follows the value back as a tree, one link per name: the instruction that wrote it (time, PC, code page, text), its kind - `store`, `load`, `copy`, `computed`, `constant`, `port` (port and device), `block` (LDI / LDIR), `modify` (INC (HL), RLD...), `return` (CALL / RST), `interrupt` (the interrupted PC pushed), `refresh`, `initial` (held since the session start), `rom`, `device` (the byte read differs from the CPU's last write: something else wrote it) - and its inputs, each followed in turn up to `--depth` (default 4, at most 16) and `--links` links (default 32, at most 256). A register's producer is searched back up to `--frames` frames (default 50, at most 1000); F is listed, followed only with `--flags`. A link that cannot go on says why (`depth`, `max_links`, `max_frames`, `barrier`, `seen (link N)`). Rules per instruction class from the decoder table, nothing per program. The machine stays where it was; a live recording pauses for browsing. WebAPI `GET /ttd/cause-chain`, Lua / Python `ttd_cause_chain`, MCP `time_travel cause_chain` | ✅ Implemented |
| `ttd bt` | `ttd backtrace` | `[F[+T]] [--depth N] [--slots N]` | The call stack at a moment ([design](../../../inprogress/2026-11-07-ttd-backtrace/README.md)), default the current position: the return addresses on the stack above SP, innermost first, each with the instruction that pushed it - `call` (CALL nn / CALL cc,nn), `rst`, `interrupt` (the interrupted PC pushed by an acknowledge) - its PC and code page, when it ran, the routine it entered and the data words (PUSHes, locals) below it. Each stack word is named by its last write before the moment (the write journal, else a pruned replay) and the instruction of that write (a replay of its frame); with the usual stack discipline those are the live frames, a returned call is gone (its word written over or below SP). The walk stops at `--depth` frames (default 16, at most 64), `--slots` words (default 256, at most 4096), the top of memory, a word in ROM, a word not written in the history (`before_session`: the stack's base, or frames older than the session) or a replay barrier, and says which. The machine stays where it was; a live recording pauses for browsing. WebAPI `GET /ttd/backtrace`, Lua / Python `ttd_backtrace`, MCP `time_travel backtrace` | ✅ Implemented |
| `ttd event` | `ttd find-event` | `mem <addr>[:page] [changed\|increased\|decreased\|equals V\|becomes V\|differs V\|bit_set B\|bit_clear B] [--size 2] [--exact]` *or* `screen [PERCENT\|cleared]` *or* `exec <addr>[-<to>][:page]` *or* `port <in\|out> <port> [value V] [--mask M] [--value-mask M]` *or* `border [COLOUR]` *or* `key [KEY] [--released]`, plus `[--last] [--from F] [--to F] [--limit N] [--max-frames N]` | Find event ([design](../../../inprogress/2026-11-02-ttd-find-event/design.md)): the first (`--last`: the newest) moments in a frame window where an event happened, one line per hit - frame+tinframe, PC, code page, the instruction, the values before and after, and why. `mem`: a byte or a little-endian word (`--size 2`) at the page mapped now (or `:page`) compared at frame boundaries from the stored piece versions; each hit frame is replayed once for the write that made the condition true (no CPU write: `device`); `--exact` follows every CPU write instead (FindAccesses), so a change undone within a frame is found. `equals` also hits when the window starts with V. `screen`: at least PERCENT (default 50) of the picture's bytes (the session's screen layout; a ULA model's page 5 / 7 from 7FFD) differ from the frame before, frame precision, the share of attributes named; `cleared`: every pixel byte one value. `exec`: the coverage index gives the candidate frames, each replayed once for the first (last) instruction start in the range; a candidate that does not run it (the index matches the same offset in another page) is no hit, counted in `index_rejected`, and the search goes on until `--limit` hits or the window ends; `--max-frames` (default 1000) bounds the replays, and when it runs out `more` continues from the first candidate not replayed. Without the index, frames are replayed one by one up to `--max-frames` and `missing` says so. `port`: IN / OUT journal records by `(port & mask) == port`, `(value & value_mask) == value`. `border`: an OUT to the ULA that changes the colour (a repeat is no hit), or makes it COLOUR. `key`: the input journal's presses (releases), and when the program read the key's half-row with it down. Markers in the window are listed, and a boundary comparison does not cross one. `--limit` 1..100 (default 1); `more` with `next_from_frame` / `next_to_frame` continues. The machine stays where it was; a live recording pauses for browsing. WebAPI `GET /ttd/find-event`, Lua `ttd_find_event(kind, opts)`, Python `emu.ttd_find_event(kind, **opts)`, MCP `time_travel find_event` | ✅ Implemented |
| `ttd explain` | `ttd explain-frame` | `[F] [--sections time,routines,interrupt,paging,ports,memory,screen,input,markers] [--limit N]` | What one frame did, from one replay of it: the time split (ISR, HALT, code); the routines by inclusive time from the call structure (a taken CALL / RST / interrupt opens one, a taken RET / RETI / RETN closes every one opened at or below its SP; the code running at the frame start is a `start` context) with calls, own T, instructions, first caller and label; each interrupt (mode, IM 2 vector, entry, T, the PC it returned to, or still running at the frame end; one acknowledged in the frame before and still running at its end is listed `before_frame`: with IFF1 off at the frame start the frame before is replayed too and its open routines carried over); bank switches with PC and old / new page; the port activity per device (count, first T and PC, values, keyboard half-rows and keys down); the bytes changed per range (screen pixels, attributes, the stack, RAM page + address, `device` for a change with no CPU write) with their writers; the screen share changed and the border colours; keys held and pressed; markers in the frame. Default frame: the current one; the last frame of a session is `partial`, a marker inside one ends the replay (`barrier`). `--limit` 1..100 (default 8) per list, `more_*` counts the rest. The machine stays where it was; a live recording pauses for browsing. WebAPI `GET /ttd/explain-frame`, Lua `ttd_explain_frame([frame], opts)`, Python `emu.ttd_explain_frame(frame, **opts)`, MCP `time_travel explain_frame` | ✅ Implemented |
| `ttd in` | `ttd inputs` | `[--from F] [--to G] [--branch B] [--kinds key,joystick,...] [--limit N]` | The recorded input of a frame range on a lineage (default: the active branch's whole history): every journaled event with its device (`keyboard`, `pc-keyboard`, `kempston`, `mouse`, `next-pad-left` / `-right`, `connector-N`, `host-keys`, `panel`, `gs`, `net`, `midi`) and the controls it pressed and released (a whole-state write, a joystick byte or a pad, is compared with the state before: the bits that went up are presses), and the holds paired into spans from press to release (`held` when not released by the history's end). Spans pair over the whole lineage, so a hold begun before the range answers its real press; a release without a recorded press makes no span, as `explain-frame`'s held keys. `--kinds` takes the journal's kind names (`key`, `pc-key`, `joystick`, `mouse-buttons`, `next-pad`, `connector-state`, `host-keys`, `front-panel-switch`, `keyboard-reset`, `mouse-move`, ...); `--limit` 1..100000 (default 1000) events and spans each. Reads while a recording runs (no pause). WebAPI `GET /ttd/inputs`, Lua `ttd_inputs{...}`, Python `emu.ttd_inputs(**opts)`, MCP `time_travel inputs` | ✅ Implemented |
| `ttd act` | `ttd activity` | `[--from F] [--to G] [--columns N] [--rows R] [--page-rows P] [--space auto\|cpu\|ram] [--kinds executed,written,read]` | Memory activity as an address x time grid from the coverage index of the active lineage (TTD Studio's Memory block): frames F..G (default: the whole history) in `--columns` time buckets (1..2000, default 200), addresses in bands, and per cell the count of distinct addresses of the band its frames executed, wrote or read. `--space cpu`: the 64 KB the CPU addressed, `--rows` bands (a power of two, default 32; a key goes to the window that showed its page at the frame's start, frames without the mapping are skipped and counted); `ram`: per physical page touched in the range (RAM pages in order, then `rom`, which ROM and cache share) `--page-rows` bands of its 16 KB (default 8); `auto` (default): cpu when the frames carry the CPU's mapping (a live recording), ram otherwise (a session loaded from a file keeps none). The text names the busiest bands per kind and when they were active. Reads the index only: the machine stays where it is, and a running one (a play) is held 5 ms at a time with 1 ms to run between (a paused one for the whole grid), so a long grid never stops a play (the answer is refused with "ask again" when the history changed meanwhile; WebAPI: answered from the long-call pool, the socket topics keep flowing). WebAPI `GET /ttd/activity`, Lua `ttd_activity{...}`, Python `emu.ttd_activity(**opts)`, MCP `time_travel activity` | ✅ Implemented |
| `ttd watches` | `ttd watch` | `[list \| add NAME ADDR [--space S] [--size 1\|2] [--signed] [--format dec\|hex\|bin] [--view values\|graph] [--position P] \| update NAME [--name NEW] [--address A] [--space S] [--page P] [--size 1\|2] [--signed true\|false] [--format F] [--view V] \| remove NAME \| move NAME POS \| set JSON \| clear]` | The session's watch list ([TTD Studio](../../../inprogress/2026-12-02-ttd-studio/README.md) §7.4, G5): the memory variables followed over the history (lives, a score, a state byte), at most 16, names unique (1..64 bytes), in their order. An entry: `name`, `space` (`cpu`: a Z80 address through the paging of each moment; or a memory's name, `ram` / `rom` / a device's, with `page` for a paged one; `ram7` names both), `address` (the offset for a memory), `size` (1 a byte, 2 a little-endian word), `signed`, `format` (`dec`, `hex`, `bin`), `view` (`values`: a segment per value; `graph`: a step line). Every answer is the list with each entry's `range` (the `memory-series` range: `cpu:0x5C3A:1`, `ram7:0x1800:2`), `count`, `max`, `revision` and the text. Session metadata like the branch names, never part of the machine: each edit appends a record where the branch edits go (a recording's folder index, a loaded file's `.ttd.meta` sidecar; the `.ttd` is never rewritten), `ttd dump` writes the list into the file, a load replaces it with the file's (none: empty); an invalidate or a new recording keeps it. 404 for an unknown name, 409 for a name taken or a full list, 400 for a bad field. Topic `ttd.watches` `{available, count, revision}`. WebAPI `GET / PUT / POST /ttd/watches`, `PATCH / DELETE /ttd/watches/{name}`, `POST /ttd/watches/{name}/move`; Lua `ttd_watches{...}`, Python `emu.ttd_watches(**opts)`, MCP `time_travel watches` | ✅ Implemented |
| `ttd diff` | — | `F[+T] [G[+T]] [--sections cpu,paging,memory,screen,devices,between] [--limit N] [--no-writers]` | Diff of two moments ([design](../../../inprogress/2026-11-03-ttd-diff-moments/design.md)): each moment is taken by a silent seek (a moment inside a frame is the first instruction boundary at or after the T asked for; the reply names it), the live state is put back. `cpu`: the registers that differ (PC, SP, AF ... IY, the alternate set, I, IFF1, IM, HALT; not R or MEMPTR). `paging`: the latches (`#7FFD`, `#EFF7`, `#FE`, the AY register select, the TR-DOS flags, turbo) and the 8K slots whose page or half differs (`Memory::TtdKeyOf`: the Next's MMU, TS-Conf and every other model). `memory`: the RAM bytes that differ in ranges - screen pixels and attributes one range each, the rest per page joined over gaps of 16 bytes or less - with page, offset, the Z80 address, the bytes of a range of 8 or less, and the newest CPU write between the moments (time, PC, the instruction; `no_cpu_write` when none: a device, DMA, a tool edit). `screen`: the picture's bytes changed (pixels / attributes), the shown page switched, the border at both moments. `devices`: each registered device whose state image differs, with its bytes changed and the fields that changed inside it: named where the device describes its blob (`TTDSerializable::TTDDescribeFields`: the AY / TurboSound registers and generators, the WD1793 and its drives, the Covox, the +D card), `@offset` byte ranges elsewhere, values of fields of 8 bytes or less at both moments; free-running counters (`kStateFieldCounter` and the declared time fields: tone / noise / envelope counters, render phases, clocks, index pulses, idle countdowns) are flagged and listed after the other fields, and a device whose counters alone moved says `only counters` and comes after the devices where something else changed (`devices.counters_only` counts them). `between`: frames, T, the keys held at the first moment and pressed / released in between, markers, the first replay barrier. G before F is `backwards` (still read first -> second). `--limit` 1..200 (default 16) per list. The machine stays where it was; a live recording pauses for browsing. WebAPI `GET /ttd/diff`, Lua `ttd_diff{}`, Python `emu.ttd_diff(from_frame, **opts)`, MCP `time_travel diff` | ✅ Implemented |
| `ttd replay-check` | — | `[F [G]] [--stride N] [--limit N]` | Replay check ([design](../../../inprogress/2026-11-05-ttd-replay-check/README.md)): does the replay reproduce the recording? Each frame of F..G (default: the whole kept history) is replayed from its checkpoint to its end and the machine's whole state compared with the next checkpoint, which the live machine took: `cpu` and `chipset` fields with both values (recorded, replayed), `ram` per 16 KB page, every registered `device` and the engine's device `region`s with the bytes that differ and the first offset. Frames with a barrier inside (an unrecorded change), a cut at their end (a snapshot load) or no next checkpoint are skipped and counted. `--stride` checks every n-th frame; the check stops after `--limit` diverged frames (1..200, default 8). Nothing is recorded for it. The machine stays where it was; a live recording pauses for browsing. WebAPI `GET /ttd/replay-check`, Lua `ttd_replay_check{}`, Python `emu.ttd_replay_check(**opts)`, MCP `time_travel replay_check` | ✅ Implemented |
| `ttd seek-check` | — | `[on\|off]` | Seek check ([design](../../../inprogress/2026-11-05-ttd-replay-check/README.md) §3): on, every seek (any plane, the debugger's too) also runs the replay check of the frame it lands in, before the picture is composed; the seek's answer carries `replay_check` {`diverged`, `text`} and `ttd status` counts `seek_checks`, `seek_check_divergences` and names the last divergence. Off by default (a check costs one frame's replay). Without an argument: the setting and the counts. WebAPI `GET`/`POST /ttd/seek-check {"enabled"}`, Lua `ttd_seek_check(on)`, Python `emu.ttd_seek_check(enabled)`, MCP `time_travel seek_check_on` / `seek_check_off` | ✅ Implemented |
| `ttd resume` | — | `[frame] [tinframe] [media=ask\|empty\|keep]` | Resume recording from the current position, or from the given point. Before the end of the active branch a new branch forks there and what was recorded after that point stays on its parent (`ttd branches`). Every medium goes back to that point when it can; one that cannot (another medium in the slot, a write beyond its undo log) is decided by `media`: `empty` (default) takes it out, `keep` leaves it, `ask` resumes nothing and lists them (`needs_decision`); the decision is in the operation log (`timeline-cut`). Needs a session that is `detached` or `recording`; from `idle` (for example straight after `ttd stop`) it fails, so seek first. | ✅ Implemented |
| `ttd position` | `ttd pos` | — | Current position and session end, each as `(frame, tInFrame)`; the history's first frame, the state, whether the machine is paused, the frame rate (`fps`, the machine's unscaled clock: turbo does not change it). The bounds come from the TTD's published cursor (control surfaces [architecture §7](../../../inprogress/2026-10-18-control-surfaces/architecture.md#7-the-ttd-published-cursor-and-readouts)): the read never parks the machine, a companion may poll it at 50 Hz. | ✅ Implemented |
| `ttd markers` | `ttd barriers` | — | List external-event markers (replay barriers): index, frame, tInFrame, kind, reason. | ✅ Implemented |
| `ttd bookmark` | `ttd bookmarks`, `ttd bm` | `[list \| ls] [--tag T]`, `add <label> [frame] [tinframe] [--note TEXT] [--tags a,b] [--watch A[:N],...] [--color N] [--no-context]` (alias `mark`), `note <label> [--note TEXT \| --append TEXT] [--tags a,b] [--add-tags a,b] [--remove-tags a,b] [--rename NEW] [--color N\|none]` (alias `edit`), `export [--format markdown\|profile\|json] [--tag T] [--title TEXT] [--path FILE]`, `del <label>` (aliases `delete`, `remove`, `rm`) | Agent bookmarks: named positions with the agent's note and tags, advisory only, never replay barriers. `add` without a frame marks the current position and takes the moment's context once: PC, the code page and the instruction there, SP AF BC DE HL IX IY, IM, IFF1, `#7FFD`, and the bytes of up to 8 watched ranges (1..16 bytes each); another moment is read by one silent seek, the machine put back. `note` replaces or appends the note, changes the tags, renames. `export` writes the bookmarks (all, or one tag) up in one call: `markdown` = a WALKTHROUGH section (hex in code spans), `profile` = `#` comment lines for a game profile's header, `json`; `--path` also writes the file. Labels are non-empty, at most 63 characters, unique per session; notes at most 4096 characters; at most 8 tags of 1..31 of `[A-Za-z0-9_.-]`. Over a bound is refused, never cut. Each bookmark is on the branch holding its moment (`branch`, 0 the trunk) and may carry a color, an index 0..31 into the fixed tag palette the clients draw (TTD Studio's marks; `none` or `-1` clears it). Every add, edit and removal moves a revision the WebSocket topic `ttd.bookmarks` pushes (`count`, `revision`; the list itself is `GET /ttd/bookmarks`). Stored in the `.ttd` file (bookmarks stream version 3 with the color; versions 1 and 2 load). | ✅ Implemented |
| `ttd branches` / `ttd branch` | `ttd br` | `ttd branches [--scope all\|lineage] [--created-by P] [--tag T] [--name-prefix P] [--pinned true\|false] [--run R] [--min-length N] [--max-length N] [--created-after T] [--created-before T] [--limit N] [--offset N]` (also `ttd branch [list]`), `ttd branch info <branch>` (alias `show`), `ttd branch create [name] [--frame F] [--tinframe T] [--on <branch>] [--reason R] [--note TEXT] [--tags a,b] [--pin] [--run R] [--frames N] [--input frame:key[+key][:hold\|:down\|:up],...] [--read addr[:len],...] [--poke addr=byte,...] [--regs name=value,...] [--media ask\|empty\|keep] [--return]` (aliases `new`, `fork`), `ttd branch switch <branch> [frame] [tinframe]` (aliases `sw`, `checkout`), `ttd branch back` (aliases `prev`, `previous`), `ttd branch sibling [next\|prev]` (alias `sib`), `ttd branch update <branch> [--name N] [--note TEXT] [--tags a,b] [--add-tags a,b] [--remove-tags a,b] [--pin \| --unpin] [--color 0..31\|none]` (aliases `edit`, `note`), `ttd branch del <branch> [--force]` (aliases `delete`, `remove`, `rm`), `ttd branch prune <filter> [--apply]` | The branches of the history ([TTD branches](../../../inprogress/2026-11-08-ttd-branches/surfaces.md)): a resume in the past keeps the old future as a branch named `resume N` instead of discarding it; the first history is the `trunk` (id 0). `<branch>` is an id, a GUID or a name. `branches` lists them, one line each (`*` the active one, its length, the frame it forked at), filtered and paged (`total` counts every match), with the active branch's lineage and the branches leaving the timeline at the current moment (`forks_here`, a "Fork here:" line each: a debugger's "fork here"); a published copy, the machine never parks. `switch` puts the machine on the branch at the moment given (default: its end): it becomes the active branch, the history shown is its lineage and a later `resume` continues it; not while recording. The relative switch, `POST /ttd/branches/switch {to}` switches relative to the active branch: `previous` the branch left last (every switch on any plane and every fork leaves one; again walks the trail further back; 404 when there is none), `next_sibling` / `prev_sibling` the next / previous branch at the nearest fork of the lineage (the last fork at or before the current moment, else the first after it; the lineage's own branch and the branches leaving there, by creation, wrapping; the reply adds `fork_frame` and `siblings`; 404 with one branch there); `branches` names that previous branch (`previous`). `update` renames (names are unique), sets the note, replaces / adds / removes tags, pins or unpins, sets or clears the color (`color`: an index 0..31 into the tag palette, as a bookmark's; `none` / `-1` / JSON `null` clears it; every branch node carries `color`, the index or `null`). Each edit is kept on disk at once by appending a record next to the data, never by rewriting a `.ttd`: the live recording's `branches.tdx`, the loaded file's sidecar `<file>.meta`, the loaded folder's `branches.tdx`; a load applies them, and a missing or damaged store only leaves the metadata the file was saved with ([storage.md §4.2](../../../inprogress/2026-11-08-ttd-branches/storage.md)). `del` deletes the branch with every branch forked from it; the trunk and the active lineage cannot go, pinned ones only with `--force`. `info` gives one branch: its fork, creator, note, children, its ancestors from the trunk and its segment files. `create` forks an explicit branch at a moment of the history (default the current one) or on the branch `--on` (at `--frame` on it, default its end); it stays even while empty (reason `create` or `create: <reason>`), the creator is the plane (`cli`, `webapi`, `mcp`, ...) unless `created_by` says otherwise. With `--frames N` (at most 10000) it runs N frames there and records them into the branch, pressing the keys of `--input` (frame counted from the branch start; hold in frames, default 2, 1..1000; `down` / `up` hold or release until told; `joy.<button>` presses a joystick button, `frame:release_all` lets everything go), then reads `--read` (Z80 memory, `len` 1..256) and with `--return` goes back to the branch and moment it started from: one call per what-if probe. `--poke` / `--regs` change the new branch before the run, recorded as tool edits the branch replays (the analyzer's kept experiments use them). `prune` deletes the branches a filter selects (`--run`, `--created-by`, `--tag`, `--name-prefix`, the length and creation-time bounds; at least one), keeping the active lineage, pinned branches and the branches holding them, each with the reason; a dry run unless `--apply`, the answer names what goes, the frames, the file bytes and the memory freed. Without branches nothing changes elsewhere: `status` carries `branch {id, guid, name}`, `viewed_branch` and `branch_count` only when the session has them. Verbs `branches`, `branch-info`, `branch-create`, `branch-switch`, `branch-update`, `branch-delete`, `branch-prune`: WebAPI `GET /ttd/branches`, `POST /ttd/branches` (create), `POST /ttd/branches/prune`, `GET` / `PATCH` / `DELETE /ttd/branches/{branch}`, `POST /ttd/branches/{branch}/switch`, `POST /ttd/branches/switch` (and the same as WebSocket calls; the topic `ttd.branches` pushes each change, `ttd.position` names the branch); MCP `time_travel` `branch_list`, `branch_info`, `branch_create`, `branch_switch` (with `to` instead of `branch`: relative), `branch_update`, `branch_delete`, `branch_prune`; Lua `ttd_branches`, `ttd_branch_info`, `ttd_branch_create`, `ttd_branch_switch`, `ttd_branch_switch_to`, `ttd_branch_update`, `ttd_branch_delete`, `ttd_branch_prune`; Python `emu.ttd_branches`, `emu.ttd_branch_info`, `emu.ttd_branch_create`, `emu.ttd_branch_switch`, `emu.ttd_branch_switch_to`, `emu.ttd_branch_update`, `emu.ttd_branch_delete`, `emu.ttd_branch_prune`. Surfaces: the actions `ttd.branch_prev`, `ttd.branch_next_sibling`, `ttd.branch_prev_sibling`, `ttd.branch_switch`, `ttd.branch_menu`, `ttd.branch_pin` (toggle), `ttd.branch_delete` (held 1 s) and the readouts `ttd.branch`, `ttd.branch_list` ([actions](../../../../core/src/emulator/actions/branchactions.h)); the debugger keyboard binds Ctrl+Alt+B (previous branch) and Ctrl+Alt+Shift+B (the branch tree: GUI command `unrealqt.ttd_branches`), the pad view + east, the ShuttlePRO K14 + K12. | ✅ Implemented |
| `ttd find-last` | `ttd fl` | `[--addr <A>] [--addr-from <F>] [--addr-to <T>] [--access write\|read\|execute\|io] [--value V] [--pc-from <A>] [--pc-to <A>] [--phys-page <P>\|rom] [--space ram\|vram\|cache] [--before-frame <F>] [--before-tin <T>] [--before <T>] [--from-frame <F>] [--all] [--changes-only] [--limit N]` | Reverse search: the most recent access that matches, looking back from the current position (or from `--before-frame`/`--before-tin`, or `--before` as a machine T). `--all` lists every match newest first (up to `--limit`, default 100, at most 10000) without moving the machine; a cut list ends with `More: --before <T>`. `--changes-only` (writes only) skips a write that stored the byte already there and shows the byte it replaced (`was #..`). `--from-frame`: not older than that frame. Needs at least one of `--addr`, `--addr-from`, `--addr-to`, `--pc-from`, `--pc-to`, `--value`. `--access` defaults to `write`. `--phys-page` (0..255, or `rom`) pins the search to one physical RAM page. `--space vram` / `cache` searches the Sprinter's video RAM (256 KB) / fast RAM (64 KB): the address options are then offsets in it, inside one 16 KB page, and the answer adds `Offset:`. Numbers accept `0x` hex. Prints frame, tInFrame, PC, value, physical page (`none` for ROM / no RAM page) and access; or the blocking marker; or `No match found`; then the part of history it searched (`Searched: frame … .. frame …`). As a [job](#19-jobs) (`jobs start ttd find-last addr=... [access=... all=true ...]`, `async=true` on the other planes): the same answer when it ends, the frames of the window as progress, a cancel stops it at a frame boundary. | ✅ Implemented |
| `ttd port-events` | `ttd pe` | `<event> [arg] [option=value ...]` | "When did the program ...": searches the port journals (every IN and OUT with its time and PC) - no replay, works on a loaded file. Events: `key [KEY]`, `ear`, `ay-read [R]`, `ay-write [R]`, `ay-select [R]`, `border`, `beeper`, `in`, `out`. Options: `limit=N`, `newest=true`, `from=F[:T]`, `to=F[:T]`, `port=`, `port_mask=`, `value=`, `value_mask=`, `match=any\|equals\|any-clear\|any-set`, `trigger=every\|rising\|change`, `stream_mask=M`, `ay_register=R`, `file=<path.ttd>` (search a saved session without loading it), `context=true\|false` (each hit's registers and the word at SP, replayed). Prints each hit: frame, T-state, PC, port, value (and the AY register; what the access did in words, e.g. `- AY: select register 7 (mixer)`; for a keyboard read the half-rows and the keys seen down; with context HL, DE, BC, SP and (SP)). See "Port events" below. | ✅ Implemented |
| `ttd dump` | `ttd save` | `<path> [--lineage]` | Write the session to a `.ttd` file: the engine's session file (schema 2, Kaitai schema `core/src/debugger/ttd/ttd.ksy`). Every branch is saved; `--lineage` (verb option `lineage`, WebAPI / MCP `lineage: true`, Lua `ttd_dump(path, true)`, Python `emu.ttd_dump(path, lineage=True)`) saves only the active branch's lineage as one linear history. Prints the byte count. Written as `<path>.partial` and renamed when whole: a failed dump removes its partial file, leaves a file already under the name as it was, and names the real reason (see "Sessions on disk"). | ✅ Implemented |
| `ttd load` | `ttd open` | `<path>` | Load a `.ttd` session for playback. Replaces whatever session is held; afterwards the session is `idle`, so use `ttd seek` to position the emulator. | ✅ Implemented |
| `ttd export-clip` | `ttd clip` | `<from> <to> <dir> [--chunk N]` | Write frames `from..to` as a lossless clip into the directory `dir` (created if missing): the final picture of every frame, plane B when the `zxdlss` feature is on, and the frame meta, zstd-compressed in chunks of N frames (default 500). One call instead of a seek and a capture per frame; not while recording. Prints frames, size, bytes and whether plane B was written. See "Exporting a clip" below. | ✅ Implemented |
| `ttd memory-at` | `ttd mat` | `--space S --frame F [--tinframe T] [--offset O] [--length N]` | A memory as it was at the checkpoint at or before frame F, from the engine's store: the machine does not move, and a running machine or a recording goes on after a frame-start read ([session rules](#ttd-session-rules)). `--tinframe T` (`--tstate`): a point inside frame F - the frame's checkpoint plus its writes up to T from the write journal (built for that frame by replay when missing; the same bytes a seek to F:T shows); for `ram`, `vram` and `cache` only (their writes are journaled), other memories refuse it. `ram` / `ramN` offsets are physical (on a Pentagon in 48K mode Z80 `0xC000` is page 0, `ram` offset `0xC000` is page 3). `--space cpu`: `--offset` is a Z80 address and the bytes are what the CPU saw at F:T through its paging then (offset + length at most 65536; it replays to the point silently and restores the machine), with the bank of each 16 KB window; without `--frame`, or at the machine's own frame past the recorded history, the machine as it stands now (no recording needed). S is `ram`, `ramN` (machine RAM page N), `cpu`, or any memory the session records by name or alias (`vram`, `cache`, `neogs.ram`, `gs.ram`, `moonsound.wave`, `evo.flash`; `memory regions` lists them). Prints a hex dump headed by the checkpoint's frame and the moment it stands for. Every answer names that moment (PLAN #122 E4): `moment` is `frame_start` (the state at the start of frame F, before its first instruction; `at_tinframe` is where the checkpoint's CPU stood, a few T past the boundary, past the instruction that crossed it; the bytes are as the boundary left them, so a write that instruction made after the boundary counts in frame F and shows only in a seek to F or in frame F + 1), `inside_frame` (at `--tinframe`) or `now` (the machine as it stands), with `moment_text` saying it in words. Engine backend only. | ✅ Implemented |
| `ttd memory-diff` | `ttd mdiff` | `--space S --from F1 --to F2 [--limit N]` | The byte ranges of a memory that differ between the checkpoints at or before F1 and F2 (offset and length each, default limit 100). `ramN` compares that page only. A read of the store: a running machine and a recording go on ([session rules](#ttd-session-rules)). Engine backend only. | ✅ Implemented |
| `ttd memory-series` | `ttd mser` | `--ranges R [--from F1] [--to F2] [--step N] [--frames F,F,...] [--changes-only] [--format hex\|base64\|values] [--limit ROWS] [--max-bytes N]` | Memory over a frame range (PLAN #122 S1): up to 16 ranges at the start of every frame asked, one row per frame, in one forward walk of the checkpoints: no seek per frame, the machine does not move, a running machine and a recording go on ([session rules](#ttd-session-rules)). Each row equals `memory-at` at that frame (`moment` `frame_start`; `at_tinframe` as there; `exact` false and `at_frame` when the frame has no checkpoint of its own). R is `[space:]offset:length` items separated by commas (space `cpu` when absent: Z80 addresses through the paging stored with each checkpoint; `ram`, `ramN`, or a memory's name or alias), or a JSON array of such strings or of `{space, address \| offset, page, length}` objects; at most 65536 bytes per frame over all ranges. Frames: `--from` / `--to` (default the history's first and last) by `--step` (default 1), or an ascending `--frames` list (at most 100000). `--changes-only` keeps the first frame and then only the frames where a range differs from the frame read before (`changed`: the ranges that did). Bounds: `--limit` rows (default 1000, at most 100000) and `--max-bytes` row bytes per answer before encoding (default 1 MiB, at most 16 MiB; one row always fits); past either the answer is `truncated` with `next_from_frame`. A store piece decoded once is reused while unchanged (`pieces_decoded`). A `cpu` range at a checkpoint without a stored mapping (a session loaded from a file, the Next's 8K slots, a thinned frame) is read by restoring that checkpoint, the machine put back (`restored_frames`; a running machine is parked first and stays paused, a recording pauses for it). Refused: a frame outside the history, a malformed range, too many ranges or bytes, a memory not recorded (404 for a piece not recorded by then). Verb `memory-series`: WebAPI `POST /ttd/memory-series` (and the WebSocket call), MCP `time_travel` `memory_series` (`memory_ranges`, `data_format`, default hex), Lua `ttd_memory_series{...}`, Python `emu.ttd_memory_series(ranges, ...)`. | ✅ Implemented |
| `ttd screen-at` | `ttd sat` | `--frame F [--which shown\|normal\|shadow] [--format png\|bitmap\|attributes\|raw] [--area full\|screen] [--encoding base64\|hex] [--save FILE]` | A past frame's screen (PLAN #122 V2) without seeking: `--which shown` (default) with `--format png` is the frame's final picture as positioning there shows it (the frame replayed in a sandbox, the machine put back; `--area` crops to the screen window); `normal` / `shadow` is RAM page 5 / 7 at the frame's end (the next frame's start, as `memory-at` reads it there), as a 256 x 192 PNG or its bytes: `bitmap` 6144, `attributes` 768, `raw` 6912 (`--encoding`, default base64); `shown` with a bytes format is the screen shown at the frame's end. Every answer names the screen shown at the frame's start and end (`shown.at_start` / `at_end`: screen, page, `#7FFD`), whether it changed during the frame and where (`flips`: the T of each change, sampled at 312 points across the frame) and the border colour. `--save` writes the PNG or the bytes to a file. Refused: a frame that has not ended inside the history (the last recorded frame), a replay barrier inside the frame (409), `shadow` on a machine with one screen. A running machine is held for the replay only and goes on (a play of the history keeps its pace); a running recording pauses for it (D8) and its machine stays parked. Verb `screen-at`: WebAPI `POST /ttd/screen-at` (and the WebSocket call), MCP `time_travel` `screen_at` (`screen_format`; a PNG as an image block), Lua `ttd_screen_at{...}`, Python `emu.ttd_screen_at(frame, ...)`. | ✅ Implemented |
| `ttd coverage` | `ttd cov` | `probe --frame N` / `scan` / `rare` / `summary`, plus `[--kind executed\|written\|read] [--from-frame F] [--to-frame T] [--addr-from A] [--addr-to B] [--phys-page P\|rom] [--space ram\|vram\|cache] [--limit L] [--order oldest\|newest] [--ranges] [--bucket-size S]` | Query the coverage index. `--space vram` / `cache` asks about the Sprinter's video / fast RAM: the address options are offsets in it, inside one 16 KB page. `probe`: did frame N touch the range? `scan`: which frames in the window touched it (default limit 200, at most 10000). `--order newest` lists the newest first; `--ranges` prints runs of consecutive frames (`--limit` then counts runs); a cut list ends with `More: --from-frame F` (or `--to-frame F` for newest). Without `--phys-page` on RAM the offset matches on every page and 16 KB window, and the answer says it is not exact; `--phys-page rom` is the bucket all ROM shares. `rare [--max-frames N]` (`-n`): the range's addresses touched in at most N frames (default 1, at most 1000) as blocks with those frames, rarest first, one line each (its CPU address where the page was mapped at the block's first frame, else the page offsets); `--limit` counts blocks. `summary`: activity heatmap per bucket (default limit 100, `--bucket-size 0` = automatic). Address range defaults to the whole 64K; `--to-frame` defaults to the session end. Short forms: `-f`, `-k`, `--from`/`-a`, `--to`/`-b`, `--page`/`-p`, `-l`, `--bucket`. | ✅ Implemented |
| `ttd help` | `ttd ?`, `ttd` alone | — | Print the subcommand list. | ✅ Implemented |

There is no relative-unit `step-back --unit/--count` form; use `ttd step-back` (one frame), `ttd step-instruction` (one instruction) or `ttd reverse-step --count N` / `--scanlines L`. A dial or a key steps through the history in a unit with the action `ttd.seek_by` (`unit`: frames, seconds, batch, instructions, tstates, scanlines, bookmarks) and `ttd.unit_back` / `ttd.unit_forward` (see §16).

#### TTD on a sound card's CPU

The history is also browsed on the CPU of a sound card: the General Sound / NeoGS (`--cpu gs` or `neogs`) and the
ZX-MultiSound's GS (`--cpu ms` or `multisound`). The card counts its instructions; a count is a position in the
history, so the card is seeked, stepped and reverse-continued like the main CPU
([gs-debugger design §8](../../../inprogress/2026-09-27-gs-debugger/design.md)).

- **Every card move is a replay to a card instruction count.** The frame whose checkpoint is the latest at or
  before the count is replayed; the card is caught up to that count and kept there.
- **The main CPU** stands at its last completed instruction at or before the card's moment, with its registers
  there, plus the T-states the card's moment is into its next instruction (`t_offset`; `inside` when the moment is
  within one, e.g. inside an LDIR step). The reply's `frame` / `tinframe` are that boundary.
- **Running on** (run, resume, a frame, a main-CPU step) first lets the main CPU reach its boundary with the card
  as the boundary has it, then runs both as recorded. Any main-CPU move ends the card position.
- **Status and position** list every card CPU in `cards[]`: `cpu`, `known`, `instruction` (the count; `null` for a
  recording made before the count existed), `pc`, `card_position` (the machine stands at a card position),
  `caught_up`, and while at a card position `main {frame, tinframe, pc, t_offset, inside}`.

| Verb (`TTDControl`) | Options with `cpu` | What it does |
|---|---|---|
| `seek` | `cpu`, `instruction` (required) | The card at that instruction count |
| `step-instruction` | `cpu`, `dir` (`back` / `forward`), `count` (default 1) | N card instructions back or forward |
| `step-instruction` | `cpu`, `kind` (`over` / `out`), `dir` (`forward` only) | The card's step over / step out through the history: where a live card step from there would end (`over`: past a CALL / RST / DJNZ / block instruction to the address after it with the stack at its level again, any other instruction one step; `out`: after the next return at the stack's level). The card's own breakpoints end it first (`breakpoint`). Not ended in the history: the card goes to the history's end (`history_end`; the debuggers' next step runs live, D-3); not ended in 1000 frames: as far as they reach (`truncated`, step again). At the history's end already: `at_end` |
| `step-instruction` | `cpu`, `kind` `to`, `pc` (required), `max_frames` (default 1000), `dir` (`forward` only) | The card's run to the cursor through the history: its first instruction at `pc` after the card's position (standing at `pc`: its next time there). The card's own breakpoints end it first (`breakpoint`, `hit: false`). Not reached in the history or in `max_frames` frames: `no_hit`, nothing moved (`truncated` when the frame limit ended the search). At the history's end already: `at_end` (the debuggers run the card live) |
| `reverse-step` | `cpu`, `count` (required) | N card instructions back |
| `reverse-step-over` | `cpu` | The card's step over back: one card instruction back, or, when that instruction is a return (RET, RET cc taken, RETI, RETN) that lifted the card's stack to where it is now, back past the whole routine to the newest card instruction at this stack level before it (the CALL / RST, or the instruction an interrupt came after). Searched by replay at most 1000 frames back; out of reach the card stays on the return (`call_out_of_reach`) |
| `reverse-continue` | `cpu`, `max_frames` (default 1000) | Back to the latest earlier hit of the card's own breakpoints (`bp ... --cpu gs`); the hits are found by replay, the breakpoints' hit counts stay as they were and taps do not fire |

The reply: `cpu`, `status` (`ok`, `at_start`, `at_end`, `no_hit`, `no_card`, `no_count`, `no_history`,
`no_breakpoints`, `failed`), `reached`, `from`, `target`, `message` (when nothing moved), `card` (the readout above),
`frame`, `tinframe`, `state`, `check`; reverse-continue adds `searched_frames`, `truncated` and
`breakpoint {id, kind, address}`; step-instruction with `kind` adds `kind`, `searched_frames`, `history_end`
(`over` / `out`), `truncated` and `breakpoint` when one ended the step, with `kind to` also `cursor` and `hit` (the
card stands at the cursor); a step back (step-instruction `dir back`, reverse-step, reverse-step-over) from a card
past the history's end (it stepped on live, unrecorded) lands at the history's newest card instruction and adds
`history_end: true`; reverse-step-over adds the main CPU's reply words `stepped`,
`over_call`, `skipped` (with `over_call`), `call_out_of_reach`, `pc` and `text`. `at_start` / `at_end` / `no_hit` are answers (HTTP 200, `reached: false`, the
machine where it was); `no_card`, `no_count`, `no_history`, `no_breakpoints` are 409; a bad option is 400 (an
unknown `cpu`; `instruction`, `max_frames`, `kind` or `pc` without `cpu`; another unit with `cpu`; `kind` with
`count` or `dir back`; `kind to` without `pc`; `pc` or `max_frames` on another kind). `cpu main` is the main CPU's
verb as before.

**Moves while the machine stands inside the card's run.** A General Sound breakpoint, or a live card step (F7 / F8 /
Ctrl+F8 on a card's tab at the history's end), parks the machine's thread inside the card's catch-up, in the middle
of a main CPU instruction or of the frame end. A move in time asked there (seek, step-back / step-forward,
step-instruction, reverse-step, reverse-step-over, reverse-continue, resume, branch-switch, branch-create, load) first
leaves it: the machine runs on to the next main CPU instruction start, the cards' stops dropped on the way, and pauses
there (live, unrecorded, D-3); then the move goes on. Only when it cannot leave (the call runs on the machine's own
thread or holds its CPU, the resume is refused, or it does not get out within 2 s) is the move refused, 409, with the
reason.

| Plane | Seek | Step | Step over / out (forward) | Run to the cursor | Step over back | Reverse continue | Readout |
|---|---|---|---|---|---|---|---|
| CLI | `ttd seek --cpu gs <n>` | `ttd si-back` / `si-forward --cpu gs [--count N]`, `ttd reverse-step --cpu gs [--count N]` | `ttd si-forward --cpu gs --over` / `--out` | `ttd si-forward --cpu gs --to <pc> [--max-frames N]` | `ttd reverse-step-over --cpu gs` | `ttd reverse-continue --cpu gs [--max-frames N]` | `ttd position` (a `Card gs:` line) |
| WebAPI / WebSocket | `POST /ttd/seek {cpu, instruction}` | `POST /ttd/step-instruction {cpu, dir, count}`, `POST /ttd/reverse-step {cpu, count}` | `POST /ttd/step-instruction {cpu, kind}` | `POST /ttd/step-instruction {cpu, kind: "to", pc, max_frames}` | `POST /ttd/reverse-step-over {cpu}` | `POST /ttd/reverse-continue {cpu, max_frames}` | `GET /ttd/position`, `GET /ttd/status` (`cards`) |
| MCP `time_travel` | `card_seek` (`cpu`, `instruction`) | `card_step` (`cpu`, `count`; negative: back) | `card_step_over` / `card_step_out` (`cpu`) | `card_run_to_cursor` (`cpu`, `addr`, `max_frames`) | `card_reverse_step_over` (`cpu`), or `reverse_step_over` with `cpu` | `card_reverse_continue` (`cpu`, `max_frames`) | `card_position` (`cpu` optional) |
| Lua | `ttd_card_seek(cpu, n)` | `ttd_card_step(cpu [, n])` | `ttd_card_step_over(cpu)` / `ttd_card_step_out(cpu)` | `ttd_card_run_to_cursor(cpu, pc [, max_frames])` | `ttd_card_reverse_step_over(cpu)` | `ttd_card_reverse_continue(cpu [, max_frames])` | `ttd_card_position([cpu])` |
| Python | `emu.ttd_card_seek(cpu, instruction)` | `emu.ttd_card_step(cpu, n=1)` | `emu.ttd_card_step_over(cpu)` / `emu.ttd_card_step_out(cpu)` | `emu.ttd_card_run_to_cursor(cpu, pc, max_frames=None)` | `emu.ttd_card_reverse_step_over(cpu)` | `emu.ttd_card_reverse_continue(cpu, max_frames=None)` | `emu.ttd_card_position(cpu=None)` |

Example: `ttd si-back --cpu gs --count 5` prints `TTD: gs at instruction 1200 (from 1205)` and
`  Card gs: instruction 1200, PC #0A3C (card position; main CPU at frame 12 t 30411, PC #8009, +7 T inside its
instruction)`. `ttd reverse-step-over --cpu gs` from just after a card routine prints
`TTD: gs at instruction 1186 (from 1205), stepped back over a routine of 18 instruction(s)`; `ttd si-forward --cpu gs
--over` from that CALL prints `TTD: gs at instruction 1205 (from 1186)` and `  Searched 1 frame(s)`; `ttd si-forward
--cpu gs --to 0x4020` prints `TTD: gs at instruction 1214 (from 1200), at the cursor #4020`.

In the debuggers (Embedded and eCat) the card's tab uses these verbs: Shift+F7 / Shift+F8 / Shift+F9 are the card's
step back, step over back and run back. F7 / F8 / Ctrl+F8 in the recorded past are the card's step / step over /
step out through the history, and Run to cursor (F4) is the card's run to the cursor through the history (not
reached: a message, the live machine untouched). At the history's end (`at_end`) they run the card's live step
instead, unrecorded, as the main CPU's steps do (TTD branches D-3). The time moves after such a live card step work:
the machine leaves the card's run first (above); a card step back from there lands at the history's newest card
instruction.

**Sessions on disk (`ttd dump` / `ttd load`).**

The file is the engine's session file (schema 2): a container of records with a
CRC each, segments with their own baseline, an index at the end, and the
controller's own streams (the recording machine's facts, bookmarks, coverage).
Its Kaitai schema is `core/src/debugger/ttd/ttd.ksy`. `ttd load`
reads only this format; a file of the deleted v1 recorder (schema 1) is refused
with a reason. A recording's folder under
`~/.unreal-ng/ttd/` (or one of its `segment-NNNN.ttd` files) loads too.

**A failed dump** says why, on every plane, with the system's words. The file is
first written as `<path>.partial` and renamed to `<path>` when it is whole; a
failure removes the partial file and says so ("the partial file ... was
removed"), and a file already under the name stays as it was. The reasons, with
the WebAPI status and its `reason` field:

| Reason | `reason` | HTTP | Text |
|---|---|---|---|
| The file system refused the file (no folder, no permission, an I/O error) | `io` | 409 | `Cannot open file: <path> (<path>.partial: cannot create: Permission denied)`, or the record or step and the system's words (`writing a record of stream 'pieces' (id 1, ...) at offset N failed: Input/output error`) |
| No session, or nothing to write | `session` | 409 | `no session to save` |
| The disk or the quota is full (ENOSPC / EDQUOT, `ERROR_DISK_FULL`), and only then | `no_space` | 507 | `... failed: No space left on device` |
| A limit of the format (a record over 1 GiB of a stream that cannot be split) | `too_large` | 500 | the stream and the sizes |

A stream larger than the record limit (1 GiB) no longer fails: the write journal
and the controller's streams are split into chunks
([ttd-container-format.md](../debugger/time-travel-debug/ttd-container-format.md#chunked-streams-2026-11-16)),
so a long session (SimCity's 139 382 frames, about 1.15 GB of write journal) dumps.
The CLI prints the text, Lua's `ttd_dump` returns `false` and the text, Python's
`ttd_dump` raises `RuntimeError` with it, MCP shows the HTTP status and the body.

The file is written and read by the **emulator process**, not by the client
issuing the command. A relative path is therefore resolved against the
emulator's working directory, and with a remote emulator the file lives on that
machine. There is no default location: both verbs require an explicit path.

A session only loads into an instance of the **machine model it was recorded
on**. A checkpoint is raw RAM pages plus a chipset snapshot, so restoring a
Pentagon recording into a 48K instance would push pages the target does not have
and read chipset fields that mean something else there — and it would fail
silently, as a seek that "works" and produces a corrupt machine. `ttd load`
refuses instead, naming both model ids. Provision a matching instance first
(`POST /api/v1/emulator/create` takes `model` and `ram_size`, and
`Emulator::SetPreferredModel()` is applied during `Init()` before any
model-dependent subsystem starts).

Loading is available on every control surface: CLI (`ttd load <path>`), WebAPI
(`POST /api/v1/emulator/{id}/ttd/load` with body `{"path": "..."}`), Lua (`ttd_load(path)`), Python
(`emu.ttd_load(path)`), and the TTD Scrubber's **Load session…** button.

The path may also be a recording's folder under `~/.unreal-ng/ttd/` (the engine), or any `segment-NNNN.ttd`
file in it: the folder's segments are joined into one session and loaded. Such folders are what a black box
leaves behind when it restarts after turbo, a host speed above 1x or a machine change: the recording up to
that moment, kept while the process runs and 7 days after it ends (see `recording_folder` in `ttd status`).

**Reading a file before loading it (`ttd info <path>`).** Besides the model, the
loader refuses a session recorded against another ROM set or with another device
in the General Sound or TurboSound slot (a Pentagon now fits NeoGS; a session
recorded with the classic GS card is refused there). The file says which machine
it needs, and every surface reads that from the file's headers alone - nothing is
decompressed and no emulator instance is involved:

| Surface | Call |
|---|---|
| CLI | `ttd info <path>` (alias `ttd file-info`; `ttd info` without a path is `ttd status`) |
| WebAPI | `GET /api/v1/ttd/file-info?path=<file>` (no `{id}`) - 200 with the info, 400 when it is no readable `.ttd`, 404 when it cannot be opened |
| Lua | `ttd_file_info(path)` |
| Python | `emu.ttd_file_info(path)` |
| MCP | `time_travel` action `file_info` with `path` |
| Qt | **Load session…** reads it first: a different model is refused with the recorded machine named, a failed load shows it too |

The answer (WebAPI / Lua / Python keys): `ok` (`error` when false), `path`,
`file_bytes`, `schema_version`, `flags`, `captured_at_unix_ms`, `recorded_by`
(the recording instance's id), `session_state`, `session_start_frame`,
`session_end_frame`, `checkpoint_count`, `page_slot_count`, `sections`
(`write_journal`, `write_journal_complete`, `coverage_index`, `bookmarks`,
`input_journal`, `external_events`, `port_journals`, `top_clock_time`), `machine`
(below) and `peripherals_from_header` (false for a file written before the header
carried its device set: the reader then walks to the first checkpoint for it).

`machine` - the same object in `ttd status`:

| Key | Meaning |
|---|---|
| `model_id`, `model` | Recorded model (`MEM_MODEL` value and short name, e.g. `PENTAGON`) |
| `ram_page_bound` | Exclusive RAM page-index bound |
| `rom_signature` | ROM set fingerprint as a hex string `0x...` (a 64-bit value does not survive a JSON number); null = unknown, not checked |
| `peripheral_mask`, `peripheral_mask_words`, `peripherals` | Fitted devices. `peripherals`: every device by name (`betadisk`, `gs`, `neogs`, `tsfm`, `kempston-mouse`, `machine-serial-peer-2`, ...; a device without a legacy id by its instance name). `peripheral_mask` / `peripheral_mask_words`: the devices that have a legacy peripheral id (the frozen table of the deleted v1 recorder) as a bit set (`peripheral_mask` holds ids 0-63; `peripheral_mask_words` the whole set as 64-bit words, word w = ids 64 w .. 64 w + 63); a device added after the ids froze (D23) is only in `peripherals` |
| `not_recorded` | Devices fitted but deliberately not recorded, by name: `gs-lw` (the lightweight General Sound runs live through seeks). Empty for most sessions. CLI: the "Not recorded" line |
| `general_sound` | `none` / `z80` / `lw` / `ngs` - fit this card before loading (`POST /control/audio/gs` action `switch_personality`, same names: a slot change that restarts the machine, load into the reply's `emulatorId`; or create the machine with `"slots": {"zxbus.1": "gs"}`) |
| `turbo_sound` | `none` / `turbosound` / `tsfm` |

Provisioning a matching machine: read the info, create an instance of `machine.model`,
fit `machine.general_sound`, then `ttd load`.

**Exporting a clip (`ttd export-clip`).** A range of recorded frames written as a
lossless clip in one call: the core seeks once and renders every frame of the range,
instead of a client seeking and capturing frame by frame. The directory gets the final
picture of each frame, plane B when the `zxdlss` feature is on (the second field of a
de-flickered picture), and the frame meta, zstd-compressed in chunks of `chunk` frames.
The machine is paused for the export and stays where the export left it; refused while
recording, like every move in the timeline.

| Surface | Call |
|---|---|
| CLI | `ttd export-clip <from> <to> <dir> [--chunk N]` (alias `ttd clip`) |
| WebAPI | `POST /api/v1/emulator/{id}/ttd/export-clip` with `{"from": F, "to": T, "path": "<dir>", "chunk": N}` |
| Lua | `ttd_export_clip(from, to, dir, [chunk])` |
| Python | `emu.ttd_export_clip(from_frame, to_frame, path, chunk=None)` |
| MCP | `time_travel` action `export_clip` with `from_frame`, `to_frame`, `path`, optional `chunk` |

The answer: `ok`, `frames`, `bytes`, `planeb`, `width`, `height`, `seconds`, `path`;
`error` when `ok` is false (400 on the WebAPI, `ok = false` in Lua and Python;
Python raises `ValueError` for arguments that do not parse). A recording in progress
is a 409 / `Error:` with the same sentence as a seek.

**Halt reasons** (seek results; the WebAPI, Lua and Python return them as `halt_reason`):

| Value | Meaning |
| :--- | :--- |
| `target` | Reached the requested target point. |
| `external_event` | Stopped at an external-event marker between the restore checkpoint and the target. The marker is reported (`blocking_marker` in WebAPI/Lua/Python) rather than crossed silently. |
| `out_of_range` | Target is outside the recorded session. Also returned when a seek is refused because the session is recording. |

#### TTD Position Check

How exactly the position came back (engine decision D7). Every verb that moves the machine through
the history - `seek`, `step-back`, `step-forward`, `step-instruction`, `reverse-step`, `reverse-continue` - answers with
`check`, and `status` carries it while the session is `detached`:

| Field | Meaning |
| :--- | :--- |
| `status` | `exact`; `not_bit_exact`: the state is the recorded one, but the replay to the target ran on other settings (`configuration_differs`, the setting named in `detail`) or a medium was written since the checkpoint and cannot go back (`media_version_differs`), or a device computed again on restore (the VDAC4 ESP, re-run from its keyframe) did not reach its recorded state (`replay_diverged`), or a device picture (the FT812's) shows lines drawn before the earliest checkpoint the picture's replay can start from (`picture_incomplete`: the session's first FT812 frames); `degraded` / `damaged`: part of the state could not be restored / failed its integrity check |
| `message` | every issue in one sentence; empty when exact |
| `issues` | `{kind, severity, device, detail}` per issue (`device` empty for settings and media) |

The CLI prints nothing extra when the position is exact, otherwise `Not exact (<status>):` and one line per issue
under the seek or step line; `ttd status` shows `Position check:` while detached. MCP `time_travel` appends
`Not exact (<status>): <message>.` to its summary. The Qt TTD panel shows the status in its line while browsing and
the reasons first in its tooltip.

#### TTD Session Rules

These rules live in the core, so every surface (CLI, WebAPI/MCP, Lua, Python, GDB, Qt UI) sees the same behavior.

**States.** `ttd status` reports one of three states:

| State | Meaning |
| :--- | :--- |
| `idle` | Not recording. There may be retained history (after `stop`, `load`, or a reset); seek/step/find-last work on it. |
| `recording` | Capturing one checkpoint per frame. |
| `detached` | The machine sits at a point in history (after a seek or step) and the emulator is paused. `resume` records again from here: before the end of the active branch a new branch forks here and the old future stays on its parent. |

**Time.** A position is `frame` + `tinframe`. `tinframe` counts T-states at the machine's **top** CPU clock, so it names one instant even when a hardware turbo switches in the middle of a frame:

| Machine | Top clock | `tinframe` per 3.5 MHz T-state |
| :--- | :--- | :--- |
| 48K, 128K, +2/+2A/+3, Pentagon, Profi | 3.5 MHz (no hardware turbo) | 1 (plain T-states) |
| Scorpion ZS-256 Turbo+, ATM Turbo 2+ | 7 MHz | 2 |
| ZX-Evo (`ATM3`) | 14 MHz | 4 |

Example: on a ZX-Evo a frame is 69888 T-states at 3.5 MHz, so `tinframe` runs 0..279551 whatever clock the program selects; a write 1000 T-states into the frame at 3.5 MHz reports `tinframe` 4000. The same unit applies to every position the TTD API returns or takes (seek, find-last, markers, bookmarks, `before_tin`, reverse-step `tstates`). A `.ttd` recorded before this rule on a turbo machine is refused on load (its positions repeat after a switch down); record it again.

**Browsing while recording pauses the recording** (D8). Seek, step, find-last, step-instruction, reverse-step, reverse-step-over and reverse-continue run while the session records: the recording pauses first - everything up to that instant is kept - and the state becomes `detached` with `recording_paused: true`. The history then reaches to where it paused, inside its last frame. `resume` at that point (or `resume` with no position while still there) continues the same recording; running the machine forward from an earlier point continues it by itself when execution reaches the paused point; `stop` ends it, and the history stays. `resume` anywhere else forks a new branch there; what was recorded after that point stays on its parent branch ([TTD branches](../../../inprogress/2026-11-08-ttd-branches/architecture.md)). Journal build and clip export are still refused while recording.

**Reads of the store do not pause** (RQ-2, 2026-11-27). `memory-at` at a frame start (no `tinframe`), `memory-diff` and `memory-series` read the checkpoints and the piece store: a running machine is held for the call and runs on after it, a recording keeps recording (state `recording`, `recording_paused: false`), and the bytes are those the stopped recording holds. The same goes for a stopped recording whose machine runs on. What needs the machine still parks it and leaves it paused, and pauses a recording (D8): a point inside a frame (`tinframe`), `memory-at` `cpu` or a `memory-series` `cpu` range at a checkpoint without a stored mapping (a replay or a restore), `memory-at` `cpu` without a frame (the machine now), and, while recording, frames the read cannot take from the recorded line as it stands: a parent branch's frames, or a segment that left memory for its file (a history limit with a recording folder).

Worked example (CLI): `ttd start`, run 300 frames, `ttd seek 100` - the recording pauses at frame ~300 and the machine shows frame 100; `ttd status` prints `Recording paused: yes`; `ttd seek` to the paused point and `ttd resume` - recording goes on as if never paused.

**Inside the sound card's run.** A General Sound breakpoint or step stops the machine inside the card's catch-up: in a host port access, or at the frame end, where the frame counter has already moved and the frame's boundary work is not done yet. No checkpoint can be taken or restored there. `start` there begins the recording at the next frame boundary (`start_pending` until then, `stop` cancels it); `seek`, the steps, `reverse-*`, `resume`, `branch-switch` and `load` are refused with the reason until the machine runs or steps out of it.

**A recording protects itself.** While a session is `recording` - also while it is paused for browsing (`recording_paused`, the engine) - anything that would drop or corrupt it is refused, and the refusal says why and what to do (stop the recording first):

| Refused while recording | Why |
| :--- | :--- |
| `ttd invalidate` | Stop the recording first, then discard it. |
| Host speed 2x..16x, fast disk | See the acceleration lock below. |

**One rule: what replaces or restarts the machine ENDS the recording session.** (Owner rule 2026-10-06, engine decision D42; it settles the earlier D10a "a snapshot load is part of the recording", which no longer exists, and D39's optional "recording again". Do not reintroduce a per-operation exception: if a new operation replaces or restarts the machine, it joins this list.)

| Operation | Ends the session | History of the ended session |
|---|---|---|
| Machine reset, a disk autostart's quick reset | yes | kept, browsable (`last_stop_reason`: `reset` / `autostart`) |
| Snapshot load (every format, also the one an RZX starts from) | yes | kept, browsable (`last_stop_reason`: `snapshot-load`) |
| ROM load, model switch (also a snapshot or a machine state transfer that needs another model), General Sound card switch (`gs switch_personality`, the `gs_lightweight` feature), slot change | yes | dropped: another machine (`last_drop_reason` names the change, `last_stop_reason` is `machine-change`) |

None of them is refused while recording: the recording stops cleanly (the machine parked, the features it switched on go back off) and the operation runs. **A snapshot load that is itself refused ends nothing:** the snapshot plan decides first (another model's SZX, an SPG on a machine that is not a TS-Conf, a bank the machine lacks, a Sprinter outside a ZX mode, a file that is no snapshot) and the session ends only at the moment the plan decides to commit, before anything is written. The ended session is a stopped session like after `ttd stop`; a machine that sat in its history goes back to `idle`. **No new session starts by itself.** One starts only by setting:

- the **`ttdrestart` feature** (alias `ttdre`, off by default; `feature ttdrestart on`, every surface's feature command): after any of the operations above a new explicit recording starts at the next frame boundary, on the machine as it then is (a model switch or a slot change restarts the machine as a new instance, which starts only by its own settings);
- the **black box** (Debug > Time Travel > Always Record): always starts a new session, whatever `ttdrestart` says.

Not on this list (still refused while recording, unchanged): `ttd invalidate`, host speed and turbo (see the table above).

**A media change while recording is an event of the recording** (the engine; owner decision 2026-10-10). Tape load / eject, disk load / eject (and an autostart's insert), disk create, `media insert` / `eject` / `discard` on any slot (SD cards, CD) are accepted from every surface: the change lands at the next frame boundary (a paused machine: the next frame it runs; meanwhile the slot shows `pending`), the recording goes on, and the history keeps "the medium changed in slot X, the new one is Y", then ports and sectors only. Seeking back to before the frame a medium came in, that slot is empty for its device; from that frame on (and back live) the medium is there. The operation log entry: `done`, mode `recording`, effect `none`. `endRecording` / `end_recording` still ends the recording and changes the medium at once.

**A media change in the recorded past is refused** (TTD branches, owner decision 2026-11-08). While the machine sits
at a point of a history (`detached`) or a replay runs, tape / disk load and eject, disk create and `media insert` /
`eject` / `discard` on any slot are refused with the reason "the machine is in recorded history ...: media stay as
recorded. Go back to the branch end, or resume recording here first (that forks a branch), then change the media".
Nothing ends: the history, its branches, the position and the slots stay as they were.

**Switching `timetravel` or `debugmode` off stops the recording instead (FR-17).** It is not refused: the
recording stops cleanly first - the machine is parked, everything recorded up to that instant stays and is
browsable - and then the feature switches off. The status field `last_stop_reason` says why it stopped
(`feature-off:timetravel` or `feature-off:debugmode`; `capture-failed` when the history's store did not take a
frame, everything before it kept; `disk-full` when the disk of the recording's folder fell under 128 MB, its files
finished whole, after a warning under 1 GB or ten minutes of recording; empty / `null` otherwise, cleared by the next `ttd start`).
A later seek switches what capture needs back on, as `ttd start` does. With `timetravel` off the write
journal's memory (about 64 MB) is released: the history stays, and "who wrote this last" queries on it replay
a frame instead of reading the journal.

How each surface reports it:

| Surface | Refusal |
| :--- | :--- |
| CLI | `Error: <reason>` |
| WebAPI / MCP | HTTP **409 Conflict** with the reason in `message` (tape import/insert: `inserted: false` plus `insert_error`) |
| Lua | The guarded functions (`snapshot_load`, `feature_set`, `ttd_invalidate`, `gs_switch_personality`) return `false, reason` |
| Python | `RuntimeError(reason)` from `snapshot_load`, `feature_set`, `ttd_invalidate`, `gs_switch_personality` |
| GDB `monitor load` | `Error: <reason>` |
| Qt UI | A "TTD Recording Active" dialog with the reason |

Only a recording you started (`ttd start` without `black_box`, the TTD panel's Record, the API) is protected. A background recording - the black box (Debug > Time Travel > Always Record, `ttd start` with `black_box`) or the history DeZog starts for reverse debugging - refuses nothing (owner decision 2026-10-07): inserting a tape, a disk or another medium ends its session (`last_stop_reason` names the load), the recording up to that point stays in its folder (`recording_folder`, loadable with `ttd load <folder>`), and the next session starts at the next frame. Turbo and a host speed above 1x stop it the same way; a reset, a snapshot load and a machine change end it by the common rule (D42). If DeZog connects while a recording runs, it uses that recording: yours stays explicit and protected, and goes on when DeZog disconnects; a background one DeZog started stops when it disconnects (history kept).

**What wipes a stopped session** (history dropped, state back to `idle`):

| Trigger | Notes |
| :--- | :--- |
| Snapshot load | RAM and registers replaced wholesale. |
| Tape load | New media. |
| Disk load, disk create | New media (in `detached` they are refused, see above). |
| ROM reload | The machine's code changed under the history. |
| General Sound card type switch | The device set changed under the history (`gs-card-switch`); a seek could not put the other card type back. |
| `ttd invalidate` (or WebAPI `POST /ttd/invalidate`, Lua/Python `ttd_invalidate`) | Explicit. |
| A device TTD cannot follow | None today: the ZX-Evo / ATM3 Z-Controller SD card is recorded (the card's state, the guest's sector writes), so SD card activity no longer ends a recording. Such a device would end the recording (history dropped) at the next frame boundary, and `last_drop_reason` would say so. |

The status field `last_drop_reason` names what dropped the last history (for example `snapshot-load`, `disk-load`); it is empty (WebAPI/Python: `null`/`None`) until something drops one. `last_stop_reason` names what stopped the last recording when no stop request did (a feature switched off, see above).

**Reset keeps history.** A machine reset (and the quick reset a disk autostart does) stops a running recording and **keeps** the history, so you can still browse what led up to the reset. A machine sitting in history (`detached`) goes back to `idle` with its history.

**Markers (replay barriers).** Some events cannot be reproduced by replay, so they are written as markers; a seek or reverse search will not cross one silently. List them with `ttd markers` (`GET /ttd/markers`). Kinds:

| Kind | Written when |
| :--- | :--- |
| `tape_control` | Tape play/stop/rewind and similar transport commands. |
| `disk_write` | The WD1793 writes a sector or a track. |
| `debugger_edit` | A tool changed the machine behind the CPU's back **while a recording is active**: memory written through the CLI (`memory write`) or the WebAPI (memory writes and physical page writes), memory, page and assembler writes from Lua or Python, or memory, registers or paging changed through DeZog. Nothing is written when no recording runs. |
| `hardware_reset` | Reserved kind, never written: a reset stops the recording instead (see "Reset keeps history" above). |
| `other` | Anything else. |

**These markers are replayed, not barriers:** tape control is applied as input, a disk write is written again, and a debugger edit carries what it changed (memory, device state, CPU registers, the chipset's paging latches), so a seek, `find-last` and `reverse-continue` cross them and land on what the machine did after the edit. The history before an edit stays: DeZog no longer restarts the recording at an edit (D9). An edit while a recording is paused for browsing (D8) continues the recording when made at the paused point, and ends the recording where it paused when made earlier (the history stays; an edit in the past starting a branch comes with branches). What follows covers an event the replay cannot repeat (a barrier).

A seek (and a seek to a bookmark) that meets a marker stops with halt reason `external_event` and reports it (`blocking_marker`); `find-last` reports it as blocked (WebAPI, Lua and Python: `blocked: true` plus `marker_frame`, `marker_tinframe`, `marker_kind`, `marker_reason`); `reverse-continue` reports it (WebAPI, Lua and Python: `blocked_by_marker`). **Bookmarks are advisory and never barriers.**

**Search window.** `find-last` and `reverse-continue` walk back from their start point and end at the match, at a marker they cannot replay across, or at the session start. Every answer names that span, so a search a marker cut short no longer looks like one that covered the whole session: WebAPI, Lua and Python return `covered_from` / `covered_from_tinframe` (where the search ended) and `covered_to` / `covered_to_tinframe` (where it started); the CLI prints `Searched: frame … .. frame …`; the MCP summary says `Searched frame … .. frame ….` Every instant in the span was searched and nothing before it. Python returns these fields only in its result dicts (a hit, or a search a marker stopped); a plain "no match" is still `None` and covered the whole session. A write/port `find-last` answered from a complete journal is not limited by markers (the journal records the writes themselves). `reverse-continue` with the coverage index also stops at a marker that sits in a frame where a breakpoint PC ran - that frame cannot be replayed, and a run there would be later than any older frame's.

**Acceleration lock.** A recording runs the machine at its real clock. While recording (and on through `detached`):

- the host speed multiplier is forced to 1x, and 2x..16x is refused;
- fast disk reads as off and cannot be switched on (it also compresses the FDC's timing, which a replay cannot repeat);
- turbo mode, turbo tape and fast tape stay as they are: turbo only takes the host's pacing away, every frame is the same, and the tape trap is a recorded edit a replay applies. A tape from zero loads in turbo or at once through the ROM trap;

The previous settings come back when the session returns to `idle` (stop, invalidate, a reset out of `detached`, a file load). Fast tape, turbo tape and fast disk read as off while a stopped or loaded session is replayed (seek, step) and while the machine sits in `detached`, because they change what the guest code does; the replay applies the recorded tape traps instead. The machine's own hardware turbo (ATM, Scorpion) is guest behavior and is not touched. Details: [TDD §4.2](../debugger/time-travel-debug/time-travel-debugging-tdd.md#42-recording-session).

**Long searches as jobs** (RQ-1). `find-last` of a read, an instruction start or a write outside the write journal, and `reverse-continue`, replay the frames the coverage index cannot rule out: usually one or a few (5 to 70 ms), but about 1 ms per frame of history when nothing rules them out (a rarely touched address, a `value` or `condition` that rarely holds, many PCs: 4 to 6 s over 5,000 frames, 40 to 60 s over 50,000). With `async=true` ([§19](#19-jobs)) the search is a job: the call answers at once, the job's `progress` counts the frames walked of the window (`done`, `total`, unit `frames`) and the hits so far (`hits`), and its result is the answer the call gives without `async`, field for field. A cancel stops the walk before the next frame: the job ends `cancelled` with the hits of the frames it walked (`cancelled: true`, a list also `truncated: true`), `covered_from` where it stopped and `next_before` to go on from (pass it as `before`); the machine and the session are as a finished list search leaves them (the position as before the call, a recording paused per D8, the single forms without a move). Every form is taken: the single forms move the machine to their hit when the job ends, as the call does; a card CPU's `reverse-continue` (`cpu`) is a move bounded by `max_frames` and is not a job. A bad request (an unknown option, a `condition` that does not compile) is refused at once and no job is made. While the job runs, `status` and `position` answer as always and the other TTD verbs of the instance wait for it; the synchronous form is unchanged.

**The write journal.** It records every memory write (time, address, value, PC, page), so `find-last` for a write answers at once. It is off by default, because on busy programs it is 3 to 31 times the size of everything else a recording keeps ([write-journal-e7.md](../../../inprogress/2026-09-25-ttd-v2-migration/write-journal-e7.md)).

- **Switch it at any moment**, also while recording: `ttd journal on|off`, `POST /ttd/journal`, MCP `journal_on` / `journal_off`, Lua / Python `ttd_set_journal_enabled`. Each on-off span is a segment of the session; segments are saved in the `.ttd` file and listed in the status (`write_journal_segments`).
- **Build it later for any span** by replaying it: `ttd journal build [from] [to]`, `POST /ttd/journal/build`, MCP `journal_build`, Lua / Python `ttd_build_journal`. About 2-4 ms per frame, like RZX playback. The built writes equal those a live journal records.
- **Without it the search still answers**, the same way: outside the segments `find-last` uses the coverage index to find the newest frame that wrote the address and replays that one frame (a few ms; a "never written" answer walks the whole index).
- **Port writes** are not in the write journal: the port journals, recorded in every session, have every OUT, so `find-last --access io` answers from them.

Example (Pentagon 128 at the BASIC prompt): record without the journal, stop, then build it only for the part you debug:

```
> ttd start
TTD: Recording started
> ttd stop
TTD: Recording stopped (history retained)
> ttd journal
Write journal: off, 0 records
  Covers: nothing (write searches replay)
> ttd journal build 120 180
TTD: write journal built for 61 frame(s), 2901 writes
  Journal covers: 1 span(s), searches outside them replay (frame 120:7 .. 181:3)
```

The span runs from where frame 120's first instruction starts (T-state 7: the instruction that ended frame 119 ran past its end) to where frame 181's does.


**Port events: "when did the program ...".** A session on a classic machine records every IN result and every OUT of the main CPU with its time and the address of the instruction (the port journals, [ttd-port-read-journal.md](../debugger/time-travel-debug/ttd-port-read-journal.md)). `port-events` searches them. Nothing is replayed, so it is instant and answers the same on a loaded `.ttd` file. It also answers while a recording runs (on the engine it holds the CPU for the read; if a long run keeps the CPU busy, the error says to pause and ask again). It is refused on sessions without the journals (TSConf, ZX Next, NeoGS in the GS slot, a file without them) - the error says which.

| Event | Finds | Argument |
|---|---|---|
| `key` | the first read that shows a key down, once per press (holding the key does not repeat it) | a key name (`a`, `enter`, `space`, `caps`, `symbol`...). A named key counts only in reads of its half-row alone: a read of all rows at once shows A, Q, 1, 0, P, ENTER, SPACE and CAPS SHIFT as the same bit, so the program could not tell them apart. No name: any key in any keyboard read |
| `ear` | every change of the tape bit (EAR, port #FE bit 6) the program saw | - |
| `ay-read` | IN from #FFFD (reading an AY register) | an AY register 0..15 |
| `ay-write` | OUT to #BFFD (writing an AY register) | an AY register 0..15 |
| `ay-select` | OUT to #FFFD (selecting a register; TurboSound chip selects included) | a register: only selections of it |
| `border` | OUT #FE that changed the border color | - |
| `beeper` | OUT #FE that changed the beeper bit | - |
| `in`, `out` | every IN / OUT - narrow with `port`, `port_mask`, `value`, `value_mask` | - |

**Who read it (context).** The value alone does not say which routine asked or with what (feedback round 2, D5). Each hit therefore carries, by default:

- a read of the ULA (even port): `rows`, the half-rows its address selects (bit n = A(8+n) low: 0 = CAPS..V, 7 = SPACE..B), and `keys`, the keys it saw down by the names `key` takes - only for a read of one half-row, since a 0 bit of a several-row read could be any of their keys. Taken from the record, no replay;
- `registers` (`af`, `bc`, `de`, `hl`, `ix`, `iy`, `sp`) at the IN / OUT instruction's M1, before it ran, and `stack_top`, the word at SP: inside a key routine reached by CALL that pushed nothing, the caller's return address. These need a replay to each hit (the machine is put back verbatim, as `memory-at` does), so `context` is on by default only where that costs nothing visible: off while a recording runs (`context=true` pauses it, as the browsing verbs do) and for `file=` (refused there). A hit the replay cannot reach (a barrier before it) has `context_error` instead.

Dizzy X again, the engine's fixture (`testdata/ttd/port-journals/engine/dizzyx.ttd`) loaded into a Pentagon with the classic GS:

```
ttd port-events key space
1 hit(s), 7905 IN record(s) scanned
  frame 431 t 7826  PC #72B2  port #7FFE  value #BE  rows #80  keys space  HL #72E2  DE #727E  BC #7FFE  SP #5F1C  (SP) #0500
```

The routine reads each half-row with `IN A,(C)` (BC is the port) and HL points somewhere else for each half-row (`#72E2` at the SPACE row `#7FFE`, `#7281` at the 8 row `#EFFE`; `ttd port-events in from=430` lists them read by read) - the place to look for its table of controls. The word at SP is `#0500`, a counter the routine pushed, not a return address: `stack_top` is the caller only for a routine that pushed nothing.

The AY register a read or write went to is followed through the OUT journal: the last #FFFD write before it. AY ports use the 128K decoding (A15, A14, A1).

`trigger=rising` reports an access whose value test passes when the previous access to the same port did not (a key going down); `trigger=change` one whose masked value differs from the previous access to the same port (a signal edge). Comparing per port keeps a program that polls several half-rows or chips in turn from triggering itself.

Worked examples - real recordings, reproducible: the fixtures in `testdata/ttd/port-journals/` (recorded by `tools/verification/ttd-analyzer/scripts/record_port_journal_fixtures.py`; the outputs below are theirs).

Dizzy X, while 8, 0, 5, Q and SPACE were pressed - when did the game notice SPACE, and where in its code:

```
ttd port-events key space
1 hit(s), 7905 IN record(s) scanned
  frame 430 t 7824  PC #72B2  port #7FFE  value #FE
```

`#72B2` is the game's keyboard routine; `ttd seek 430 7824` shows the machine at that read. `ttd port-events key p` finds nothing - and `ttd port-events in limit=10` shows why: the game reads the half-rows `#BFFE`, `#EFFE`, `#7FFE`, `#FEFE`, `#F7FE`, `#FBFE` but never `#DFFE`, so P and O are not its controls.

The same session - the AY mixer (register 7) as the music player writes it:

```
ttd port-events ay-write 7 limit=3
3 hit(s) (more than the limit), 103 OUT record(s) scanned
  frame 50 t 9202  PC #D86E  port #BEFD  value #18  R7
  frame 51 t 6203  PC #D86E  port #BEFD  value #18  R7
  frame 52 t 6114  PC #D86E  port #BEFD  value #18  R7
```

A 128K loading Green Beret from tape - the tape edges the ROM loader saw (`#05F1` is `IN A,(#FE)` in the ROM's LD-SAMPLE) and the border stripes it drew (`#0601`):

```
ttd port-events ear limit=3
3 hit(s) (more than the limit), 106 IN record(s) scanned
  frame 155 t 40902  PC #05F1  port #7FFE  value #BF
  frame 204 t 63309  PC #05F1  port #7FFE  value #FF
  frame 204 t 65134  PC #05F1  port #7FFE  value #BF
ttd port-events border limit=2
2 hit(s) (more than the limit), 312 OUT record(s) scanned
  frame 155 t 40966  PC #0601  port #0DFE  value #0D
  frame 204 t 63373  PC #0601  port #0AFE  value #0A
```

**Searching a saved file.** `file=<path.ttd>` searches a session on disk without loading it: the file is read and checked like a load, but the instance keeps its own session (even a recording in progress) and the file's machine model and ROM do not matter. The same parameter is `file` in the WebAPI and MCP, `options.file` in Lua and `file=` in Python. The offline analyzer answers the same questions from the file: `tools/verification/ttd-analyzer/run.sh search session.ttd key space` (`--json` for the WebAPI response shape).

**Streams.** `rising` and `change` compare an access with the previous one of the same stream. For `key` a stream is one port address (one half-row); for `ear`, `border` and `beeper` it is the ULA's port whatever the high byte (`stream_mask=0x0001`), because the ULA decodes A0 alone - Dizzy X writes the beeper through `OUT (C)` alternating `#10FE` and `#00FE`, and those are one port. Raw queries may set `stream_mask` themselves.

Hits carry the frame and T-state of the access (the T-state counts at the machine's top clock, like every TTD position) - seek there to see the machine at that moment.

**Pausing.** The WebAPI pauses the emulator (and waits for the CPU thread to park) before seek, step, find-last and reverse operations, and leaves it paused; `resume` restarts it. From the CLI, pause the emulator yourself before browsing history.

#### Status fields

`ttd status` answers three separate questions, and it is worth knowing which
field answers which. The field names below are the WebAPI / Lua / Python keys;
the CLI prints the same values as labeled lines.

**Where did this session come from?** A loaded recording and one captured in
this process are otherwise indistinguishable from the counters, so this is
usually the first thing to check when a session is handed to you.

| Field | Meaning |
|---|---|
| `loaded_from_file` | True when the timeline came from a `.ttd` rather than live capture |
| `source_path` | Path it was loaded from; empty for live recordings |
| `captured_at_unix_ms` | Capture time recorded in the file; 0 for a live recording |

**What machine is it?**

| Field | Meaning |
|---|---|
| `model_id` | `eModel` value. A session refuses to load into a different model |
| `model_ram_pages` | Exclusive RAM page-index **bound**, not a page count — a 48K machine reports 6 because its three pages are numbered 0, 2 and 5 |
| `machine` | The recorded machine - model, ROM signature, fitted devices, General Sound card, TurboSound slot device; the same object `ttd info <path>` returns for a file (see "Reading a file before loading it"). The file's ROM signature for a loaded session, the live ROM's for a recording; null / absent while there is no session |
| `recorded_by` | Symbolic id of the instance that recorded a loaded file; null / absent for a live recording |

**What is inside it?**

| Field | Meaning |
|---|---|
| `state` | `idle` / `recording` / `detached` |
| `session_start_frame`, `current_end_frame` | Timeline extent |
| `checkpoint_count` | Frames captured |
| `write_journal_enabled` | The write journal is recorded now (while recording) or will be at the next start (off by default) |
| `write_journal_complete` | One span covers the whole session: every write search answers from the journal |
| `write_journal_segments` | The spans the journal covers, oldest first: `from_frame` / `from_tinframe` (excluded) to `to_frame` / `to_tinframe` (included). Outside them a write search replays one frame. The CLI prints `Journal covers: the whole session (...)`, `N span(s) (...)` or `nothing` |
| `write_journal_build` | A build in progress: `active`, `done`, `total` frames |
| `write_journal_records`, `write_journal_bytes` | Journal contents and in-memory cost. Normally the largest part of a session; the on-disk section is block-compressed and much smaller |
| `coverage_index_frames`, `coverage_index_bytes` | Reverse-search index. **Zero frames means reverse search and reverse breakpoints fall back to replaying frames** — correct, but orders of magnitude slower |
| `page_store_bytes`, `page_store_used_bytes`, `baseline_frames_captured` | COW page store capacity, live bytes and distinct page snapshots |
| `session_heap_bytes` | Real total heap footprint of the session |
| `history_limit_frames`, `history_limit_bytes`, `history_bytes`, `evicted_checkpoints` | The history limit in force (`ttd limit`; 0 = none), the checkpoint data held now (what `bytes` bounds), and the checkpoints the limit released (only without a recording folder) |
| `disk_tier_active`, `evicted_to_disk_segments`, `evicted_to_disk_checkpoints` | Two tiers: with a recording folder the limit moves segments to disk instead of releasing them; the segments (and their checkpoints) held on disk only now, all still seekable |
| `read_back_segments`, `read_back_bytes`, `read_back_capacity`, `read_back_loads`, `read_back_hits`, `read_back_failures` | The read-back cache: segments read back from their files for a restore and their payload bytes, its capacity (4 segments, least recently used goes first), and in this session the segments read back, the restores that moved to a segment the cache already held (no file read), the read backs that failed (the restore reported the checkpoint) |
| `bookmark_count` | Number of agent bookmarks |
| `branch`, `viewed_branch`, `branch_count` | Only when the session has branches: the active branch and the one the current moment belongs to, each `{id, guid, name}`, and how many branches there are (the trunk included) |
| `input_event_count`, `external_event_count` | Replay inputs of the session: input events (keyboard, Kempston Mouse, General Sound host stimuli) and external-event markers (replay barriers). Both are saved in the `.ttd` file |
| `input_history_complete` | False only for a session loaded from a file written before inputs and markers were saved: replay inside a frame runs without the recorded input |
| `port_journal_active` | The session holds every IN result and OUT of its history (port journals): replay feeds the CPU the recorded values and needs no media file or host device - a session replays exactly even with its tape or disk image missing or replaced - and `port-events` can search them. True on every machine: false only after a gap (a recording resumed after the machine ran unrecorded) and for a file without the journals or saved with them off. |
| `port_journal_off_reason` | Why the journal is off (the configuration, a recording resumed after the machine ran unrecorded, a file without it); empty / `null` while it is on |
| `port_read_count`, `port_write_count`, `port_journal_bytes` | IN results and OUTs recorded, and both journals' compressed size in a `.ttd` file |
| `port_replay_value_mismatches`, `port_replay_divergences` | Replayed reads whose live device answered differently (a changed or missing medium - the CPU got the recorded value), and replayed INs / OUTs at another time, from another instruction, to another port, or OUTs of another value (execution itself left the recording; expected 0). The CLI prints them as `Replay mismatches:` when non-zero |
| `ttd_available` | False when the build has no TTD engine (WebAPI, Lua, Python) |
| `recording_paused` | D8: a seek, step or reverse query while recording paused the recording; `state` is `detached`. Resuming at its end continues it, `stop` ends it. The CLI prints `Recording paused: yes` |
| `start_pending` | A start was asked while the machine stood inside the sound card's run (a General Sound breakpoint or step stopped it there): the recording begins at the next frame boundary, `state` stays `idle` until then, `stop` cancels it. The CLI prints `Recording starts: at the next frame boundary` |
| `earliest` | The earliest position the history keeps (`{frame, tinframe}`), where "jump to start" goes: older frames were released by the history limit (without a recording folder) or never recorded. `null` with no history. A seek before it fails with `out_of_range` and names it (`earliest` and a `message` in the reply; the engine, D12) |
| `black_box` | The black box is armed: `ttd start` with `black_box`, or unreal-qt's Debug > Time Travel > Always Record (Black Box) on a machine the window created. Its recordings keep the last minutes (`history_limit_frames`) in memory, the rest on disk in the recording folder (still seekable), and step aside for turbo and a host speed above 1x (stopped first, history kept, `last_stop_reason` `acceleration`; a new session once nothing accelerates); a machine change ends its session and a new one starts at the next frame |
| `recording_folder` | The engine, an instance of unreal-qt or the automation app: the folder the current session's segment files are written to as it records (`~/.unreal-ng/ttd/<date-time>-<name>/`), null when none. Every emulator instance records into a folder of its own (many instances and processes side by side). The folder lives as long as its session: a new recording on the same instance, `invalidate` and closing the instance delete it. Two cases keep it on disk: a black box restarting after an acceleration or a machine change (the recording up to that moment stays, loadable with `ttd load <folder>`), and a crash. A kept folder is removed by the startup cleanup once its process has ended and it is 7 days old. A black box keeps only its window's files there. "Save session..." writes a session file elsewhere |
| `backend` | Which implementation records on this instance: always `engine` (v1, the previous recorder, was deleted in 2026-10) |
| `unavailable_reason` | Why time travel is not available for this machine at all, e.g. a member of a ZX-Poly machine; empty / `null` when it is available. Recording and loading a `.ttd` file are refused with it (WebAPI: `/ttd/start` answers 409). The CLI prints it as `Not available:` |
| `last_drop_reason` | What dropped the last history (`snapshot-load`, `tape-load`, `disk-load`, `disk-create`, `rom-reload`, `speed-multiplier-change`, an `invalidate` reason, an SD-card note); empty / `null` when nothing has. The CLI prints it as `Last session dropped:` |

#### Worked Examples

**Diagnose a sprite corruption bug:**
```
# Start recording and reproduce the bug
ttd start
# ... let the program run for ~10 seconds ...
pause
ttd stop

# Find the most recent write to the attribute byte (search looks back from here)
ttd find-last --addr 0x5B00 --access write
# => Frame: 4823, tInFrame: 14982, PC: 0x4A21, Value: 0x07, PhysPage: 5

# Jump to that exact moment
ttd seek 4823 14982

# Step back one instruction and inspect registers
ttd step-instruction back
disasm
registers
```

**Frame-compare (raster-effect debugging):**
```
# At a glitched frame, jump to the same beam position one frame earlier
ttd step-back
# Now memory and registers show last frame's state at the same instant
# Use memory viewer to diff against this frame's state
```

**Automated regression check (Python):**
```python
emu.ttd_start()
emu.resume()
time.sleep(30)  # let demo run
emu.pause()
emu.ttd_stop()                     # browsing needs a stopped session
result = emu.ttd_find_last(addr=0x5800, access="write")
assert result is not None, "No write to attribute table detected"
emu.ttd_seek(result["frame"], result["tinframe"])
```

---

### 9. Videowall API

None. The video wall's single sync mode is a GUI matter: the video wall serves it on the GUI control plane as
`tilegrid.single_sync {on?}` ([gui-control](../gui-control/README.md)), not on the emulator's planes.

### 10. Tape Control Commands

Full tape transport, inspection and the offline audio bridge. Playback subcommands operate on the selected emulator instance; `render`/`import` are pure path-to-path conversions that never touch emulator state. The identical surface is exposed by the WebAPI (`/tape/*` endpoints), Lua (`tape_*` functions) and Python (`tape_*` methods) — see [webapi-interface.md](./webapi-interface.md), [lua-interface.md](./lua-interface.md) and [python-interface.md](./python-interface.md).

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `tape load <file>` | | `<filename>` | Load a tape into the tape slot: .tap, .tzx, .spc, .sta, .ltp, .zxt (the content decides the format), or a folder built into a tape ([media.md](../../../features/media.md#tapes)). | ✅ Implemented |
| `tape eject` | | | Eject the tape: it leaves the tape slot, playback stops. While a TTD recording runs it is an event of the recording: it lands at the next frame boundary. | ✅ Implemented |
| `tape play` | | | Play. A tape frozen inside a block resumes in place; a tape that plays is left as it is (the block in flight is not restarted); else playback starts at the consumption cursor, at the first block with a signal from there on (control entries are passed and named). The answer is the deck after the call: see [The play answer](#the-play-answer). A tape loaded while TTD records lands at the next frame boundary: a play before that is queued (`Tape playback starts when the tape is in`) and starts with it; `tape stop` drops it. Same on every plane (`Tape::PlayWithReport`). | ✅ Implemented |
| `tape pause` | | | Freeze playback mid-block; the next `tape play` resumes exactly there. Idempotent when already paused; error when not playing. | ✅ Implemented |
| `tape stop` | | | Terminal stop: playback stops and the loaded image is invalidated. | ✅ Implemented |
| `tape rewind` | | | Rewind to block 0 keeping the image and block catalog loaded. | ✅ Implemented |
| `tape seek <index>` | | `<block-index>` | Position the tape head at catalog block `<index>` (the same indices `tape blocks` shows). A tape loaded while TTD records lands at the next frame boundary: a seek before that is queued (`Seek to block N when the tape is in`) and moves the cursor when the tape lands, before a queued play; a block past the tape's end is then dropped with a warning. Same on every plane (`Tape::Seek`). | ✅ Implemented |
| `tape pos` | | | One-line playback position: state, block, elapsed seconds, consumption cursor. | ✅ Implemented |
| `tape blocks` | | | Block catalog table: index, kind, name, size, duration, fast-load eligibility. | ✅ Implemented |
| `tape info` | | | Detailed status: format, position, block count, total duration, fast/turbo tape feature state, fast-load plan summary. | ✅ Implemented |
| `tape render <image> [opts] -o <out>` | | `--blocks N\|N-M`, `--rate N`, `--amp X`, `--invert` | Render a tape image to WAV/FLAC audio with the engine's own pulse timing (`.wav` native, `.flac` via ffmpeg). | ✅ Implemented |
| `tape import <audio> [opts] -o <out>` | | `--target auto\|tzx\|tap`, `--hysteresis X` | Import WAV/FLAC/MP3 as a .tzx/.tap image (decode + pulse extraction + recognition; `.tap` saves are gated to ROM-standard content). | ✅ Implemented |

**Playback state machine**: `idle` → `playing` → (`paused` → `playing`) → `ended`. The lowercase state strings are identical across all four surfaces (`tape pos`, GET `/tape`, `tape_pos()` in Lua and Python).

#### The play answer

`tape play` answers with what the call did and with the deck as it is after the call. The report is built once in
the core (`Tape::PlayWithReport`, `TapePlayReport`) and every plane renders it: the CLI prints the two sentences on two
lines, the WebAPI answers the fields plus `message` (both sentences), the MCP tools put the message into their text
(`load_software` with `play`, `actions run media.tape`, `invoke_api`), Lua returns `ok, report` and Python returns
the dict with `tape_play(report=True)`.

| Field | Values |
| :--- | :--- |
| `result` | `started` (from the first pulse of the block), `resumed` (in place, inside the block), `already_playing` (nothing changed), `queued` (the tape is on its way), `end_of_tape` (no block with a signal from the cursor on: nothing started), `no_blocks` (no tape: the error answer) |
| `playing` | `true` when the tape plays after the call |
| `state` | `idle`, `playing`, `paused`, `ended` |
| `reason` | Only when it does not play: `end_of_tape`, `stopped` (in the deck, not started), `queued`, `no_tape`, or why it is paused: `user` (a pause request), `loader_quiet` (the loader watchdog froze it inside a block), `parked` (the loader watchdog parked it before the next block), `stop_48k` (a TZX `$2A` block on a machine in 48K mode), `paused` (not known: a state saved by an older build) |
| `mode_48k` | Whether the machine is in 48K mode, the question a TZX `$2A` block asks |
| `block_count`, `position` | `position`: `block`, `pulse`, `seconds_into_block`, `block_total_seconds`, as `tape pos` |
| `block` | The block under the head: `index`, `kind` (`header`, `data`, `custom`, `tone`, `pulse_stream`, `control`), `control` for a control entry (`pause`, `stop`, `stop_48k`, `flow`), `type` and `name` of a header, `bytes` of a byte block. Absent past the last block |
| `skipped_blocks` | Blocks without a signal the play passed to reach its block |
| `text` | Both sentences |

Example (the cursor was on a TZX `$2A` block):

```
Tape playback started, passed block 4 (no signal)
Tape: playing, block 5 of 6 (data, 36354 bytes), pulse 0, 0.0 of 198.7 s; with no loader listening it pauses again within 100 frames, and a loader that listens starts it by itself
```

Rules behind the answer:

- **The deck follows the loader.** A tape that plays while no loader listens is paused again by the loader
  watchdog (inside a block after 50 frames, in a pilot after 100, in the silence after a block after 2), and a loader
  that listens starts the tape by itself. A play request is rarely needed; when the state after it reads `paused`
  again, `reason` says who paused it (`tape info`, `GET /tape`).
- **Play never restarts a block that plays.** A second play in the middle of a load used to rewind the block to its
  pilot and break the load.
- **Play never stays on a block without a signal** (a TZX `$20` with pause 0, a `$2A`, a flow entry left in the
  stream): it starts the next block that has one, and `skipped_blocks` lists what it passed.
- **TZX `$2A`, "stop the tape if in 48K mode".** When the head passes the block on a machine in 48K mode the tape
  stops before the next block (`paused`, reason `stop_48k`); the next play, or the loader's next listening reads, go
  on with that block. In 128K mode the block is passed in no time. 48K mode is: a 48K model, or a machine whose
  `#7FFD` paging is locked (bit 5: 48 BASIC chosen in the 128K menu, a 48K snapshot), which a program cannot tell
  from a 48K. An unlocked 128K with the 48K ROM paged in (`USR 0`) is in 128K mode. A play request with the cursor
  on the `$2A` is not stopped by it. A TZX `$20` with pause 0 ("stop the tape") is passed on every machine.

**Feature cross-references** (see also §7 settings):
- `setting fast_tape on|off` (feature `fasttape`): ROM loader trap — eligible header/data pairs load instantly.
- `setting turbo_tape on|off` (feature `turbotape`): while a tape signal path plays out, the emulator runs at warp speed, custom loaders included. The two compose: trapped blocks load instantly, the remaining signal path runs at warp.

**Examples**:

```
tape load /path/to/game.tap
tape blocks
tape seek 4
tape play
tape pos
tape pause
tape play
tape rewind
tape render game.tzx --blocks 2-5 --rate 48000 -o game.wav
tape import recording.wav --target tzx -o imported.tzx
```

### 11. Mouse Input Injection

Drive the mouse of the selected emulator from a script, a remote tool or an AI agent. The input goes
to the **machine's own mouse**, whatever it is (design:
[2026-10-03-mouse-api-routing](../../../inprogress/2026-10-03-mouse-api-routing/design.md)):

| Machine | Mouse (`device` id) | What the program reads |
| :--- | :--- | :--- |
| 48K, 128K, +2, +2A, +3, Pentagon, Scorpion, Profi, ZX-Poly | Kempston interface (`kempston`) | `#FADF` buttons, `#FBDF` X, `#FFDF` Y |
| ATM Turbo 2 (`ATM710`, `ATM450`) | Kempston card on the ZX-bus (`kempston`), with wheel | the same ports |
| ZX-Evo (`ATM3`), TS-Conf (`TSL`, `TSL-VDAC2`) | PS/2 wheel mouse on the AVR (`evo-ps2`) | the AVR's registers at the same ports |
| Sprinter | the board mouse (`sprinter`): Microsoft serial mouse on SIO B + the PLD's Kempston view | DSS 1.71: 3-byte packets at 1 200 baud; DSS 1.62.9x: the ports |
| 48K, 128K, +2, +2A, +3 with the slot card `amx-mouse` | AMX mouse (`amx`, kind `amx-pio`) | one IM 2 interrupt per mickey from a Z80 PIO (`#1F` X, `#3F` Y, bit 0 the direction), buttons `#DF` (D7 left, D6 middle, D5 right, active low); status `pio` |

**How the device works, in one paragraph.** Every one of these mice is a *relative* device: it
does not know where the cursor is on screen. It holds two 8-bit counters (X and Y). Moving
the mouse adds to them, and they wrap around (255 + 1 = 0). The program running on the
machine reads the counters, compares them with its previous reading and moves its own
cursor by the difference. So `mouse move 10 -5` means "the mouse travelled 10 pixels right
and 5 pixels down", not "put the cursor at (10, -5)". Values are whole pixels of the
emulated screen and do not depend on the host window size or monitor DPI.

**Units and limits** (same in every interface):

| Value | Meaning | Allowed per call |
| :--- | :--- | :--- |
| `dx` | + = right | −127 … 127 (not both `dx` and `dy` zero); `mouse glide`: −4096 … 4096 |
| `dy` | + = **up** (no flip: screen Y grows down, the counter grows up) | −127 … 127 |
| `steps` (wheel) | + = away from you | −7 … 7, not 0 |
| `button` | `left`, `right`, `middle` (or `l`, `r`, `m`), any case | — |
| `frames` (click) | how long the button is held, in emulated frames | 1 … 65535, default 2 |
| `x`, `y` (`mouse set`) | raw counter value | 0 … 255 |

Out-of-range values are **rejected, not clamped**. Why: the program only sees the counter
change between two of its reads, as a signed byte. Worked example: X = 31, a move of +200
gives X = 231; the program computes 231 − 31 = 200, reads that as −56 and moves the cursor
**left**. The error message tells you to split a long move into several moves with
`run_frames` between them.

**Long moves: `mouse glide`.** `glide <dx> <dy>` moves up to ±4096 per axis in steps the
program can follow: the first step (at most 127) now, then one step per frame, each once the
program has read the last one (at most 10 frames' wait; at once when no program reads the mouse).
Commands sent while a glide is in progress queue behind it and are applied in order, one per
frame, so a `click` after a glide lands where the glide ended. `mouse clear` drops the queue.
Worked example (a program reading the mouse every frame): `glide 300 0` -> X + 127 now, + 127 at
the end of the next frame, + 46 at the end of the frame after.

**Timing.** Each command changes the device before it returns (a direct call on the
caller's thread, not a queued message). The machine reacts only when its program next reads
the ports. For reproducible results: `pause`, inject, then `run_frames N`. `click` presses
now and releases at the end of the N-th emulated frame; on a paused machine the program
sees the button held for exactly N frames.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `mouse move` | | `<dx> <dy>` | Add `dx`/`dy` to the X/Y counters (8-bit wrap). | ✅ Implemented |
| `mouse glide` | | `<dx> <dy>` | Long move (±4096) in steps of at most 127, one per frame, paced by the program's reads; later commands queue behind it. | ✅ Implemented |
| `mouse press` | | `<button>` | Press and hold a button. | ✅ Implemented |
| `mouse release` | | `<button>` | Release a button. | ✅ Implemented |
| `mouse click` | | `<button> [frames]` | Press, hold `frames` (default 2), release on its own at a frame end. A new click replaces a pending one. | ✅ Implemented |
| `mouse buttons` | | `<none\|b1,b2…>` | Set the exact set of pressed buttons (`none` = all up). Cancels a pending click. | ✅ Implemented |
| `mouse wheel` | | `<steps>` | Scroll by whole notches (4-bit counter, wraps at 16). | ✅ Implemented |
| `mouse clear` | `mouse release_all` | — | Release all buttons, cancel a pending click and the input queued behind a glide. | ✅ Implemented |
| `mouse status` | `mouse info` | `[device]` | The Kempston interface's counters, buttons, wheel, fitting, the bytes the three ports return, pending click, TTD journal support and **port routing** (decoded or shadowed with the reason: mouse not fitted, TR-DOS ports accessible, a registered peripheral claims the port family, or model-specific gating — Scorpion DOS trigger / Shadow Monitor); then **the machine's mouse**: its id, kind, fitted / in use, counters, registers, and per kind the serial line (line and receiver baud, in tune, the packet in flight, packets sent, bytes received, framing errors, the receive FIFO) or the PS/2 state (connected, resolution); the glide queue. `device` names another device of the machine (an unknown id is an error listing the ids). | ✅ Implemented |
| `mouse devices` | | — | The machine's mouse devices, each as in `status`. | ✅ Implemented |
| `mouse set` | | `<x> <y>` | Debug: write the raw X/Y counters (0–255). Allowed while TTD records (journalled). | ✅ Implemented |
| `mouse help` | | — | Subcommand help. | ✅ Implemented |

**No mouse fitted: refused.** On a machine with no mouse a program could read (`[INPUT]
Mouse=NONE` or feature `kempstonmouse` off on a Kempston or ZX-Evo / TS-Conf machine) every
input command fails: `no mouse fitted on this machine: a program cannot read mouse input
(...)` (WebAPI 409 with `"reason":"no_mouse"`). `mouse status` still answers and says so. The
Sprinter's mouse is part of the board: it is never refused. (Until 2026-10-03 the command
succeeded with the warning `mouse not present`.)

**Warning (the command still succeeds):** *no wheel fitted* (`[INPUT] Wheel=NONE`, the shipped
default, or the Sprinter's two-button serial mouse): `mouse wheel` is accepted, but the program
cannot see it. Warning: `no wheel fitted ([INPUT] Wheel=NONE, or a mouse without one): the guest
does not see the wheel`.

**Worked example** (Pentagon after reset: X = 31, Y = 85, nothing pressed, shipped config `Wheel=NONE`):

```bash
pause
mouse move 10 -5        # Moved: dx=+10 dy=-5 -> X=41 Y=80
mouse press left        # #FADF = 0xFE   (bit 0 = 0: left is down)
mouse wheel 2           # #FADF = 0xFE   + warning: no wheel fitted
mouse release left      # #FADF = 0xFF
mouse click right 3     # #FADF = 0xFD, released after 3 frames
run_frames 4
mouse status            # Pending click: none, #FADF = 0xFF
```

The button register `#FADF` is built as: bits 0–2 = buttons (0 = pressed), bit 3 = always 1,
bits 4–7 = wheel counter when a wheel is fitted, otherwise 1. With `Wheel=KEMPSTON` the same
script reads `0x0E`, `0x2E`, `0x2F`, `0x2D`.

**Rejected on purpose: absolute "move the cursor to (x, y)".** The program keeps its own
cursor position (and may clip or scale it), so the emulator cannot know where the cursor is.
To reach a screen point, work in a closed loop: find the cursor (screenshot or a known RAM
variable), `mouse move` by the difference, `run_frames 1`, check again. Where the program
clamps its pointer at the screen edge and moves it one pixel per count (Flex Navigator in the
Sprinter's 640-pixel mode), **home** first: `mouse glide -1000 1000` puts the pointer in the
top-left corner, then `mouse glide <x> <-y>` reaches the point (x, y) of the picture.

**TTD (time-travel debugging):**
- While TTD **records**, every mouse change is written to the TTD input journal before it
  is applied: moves, button changes (including the automatic click release), wheel steps and
  `mouse set`. Replaying the recording reproduces the same counters at the same instant.
- While TTD **replays**, live mouse commands are refused with an error
  (`TTD replay in progress; live mouse input refused`). Unlike keyboard commands, they do not
  fail silently.

**Interface mapping:** WebAPI `/api/v1/emulator/{id}/mouse/*` ([webapi-interface.md](./webapi-interface.md#10-mouse-input-injection)),
Python `emu.mouse_*()`, Lua `mouse_*()`, MCP tool `mouse_input`. Design and decisions:
[Kempston Mouse automation interfaces](../../../inprogress/2026-09-12-kempston-mouse/automation-interfaces.md).

### 12. RZX Playback and Recording

Play RZX input recordings (game completions from the RZX Archive and the like): the recording's start snapshot loads, then every `IN` returns the recorded value and the interrupts come at the recorded instruction counts, so the program follows exactly the path it took when it was recorded. At the end (or at a desync in strict mode, or on `rzx stop`) the machine continues live from the reached state. Record one with `rzx record`: the machine's state now becomes the start snapshot (SZX) and every `IN` value and interrupt interval from there on goes into the file, so a run with a rare input-dependent bug replays exactly, anywhere. The same surface exists in the WebAPI (`/rzx/*`), MCP (`rzx_playback`, and `load_software` with an `.rzx` path), Lua (`rzx_play`, `rzx_record`, `rzx_stop`, `rzx_status`), Python (`unreal.rzx_play`, `rzx_record`, `rzx_stop`, `rzx_status`) and the host actions (`rzx.play`, `rzx.record`, `rzx.stop`, `rzx.seek`; readout `media.rzx`). Design: [docs/inprogress/2026-09-29-rzx-replay](../../../inprogress/2026-09-29-rzx-replay/design.md).

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `rzx play <file> [options]` | | `--tolerant`, `--ei-short-frame`, `--ld-air-quirk`, `--ignore-later-snapshots`, `--no-switch` | Play a recording. A recording made on another model switches the selected machine to that model first (a new emulator instance, media kept) unless `--no-switch` is given. `--tolerant` counts desyncs instead of stopping at the first one; the other flags are playback conventions some files need (see below). | ✅ Implemented |
| `rzx seek <frame>` | | `<frame>` | Move to the boundary after `<frame>` frames (0 = the start). Back: the nearest keyframe is restored and played on from (keyframes are taken every 250 frames, about 5 s, and thinned to a 32 MB budget: every second one goes and the spacing doubles); forward: plays on at full speed. Works after the end or a desync (the playback resumes). A seek back is a snapshot load to TTD: a running session ends, its history stays (logged in `ops` as `rzx-restore`). | ✅ Implemented |
| `rzx record <file>` | | `<file>` | Record from the machine's state now into `<file>` (its folder must exist): an SZX start snapshot and one RZX frame per interrupt interval with its `IN` values (frames with the same values as the one before are stored as repeats). Written by `rzx stop`, a reset, a snapshot load, a model or ROM change, a state transfer, or the emulator's end. Refused while an RZX plays, TTD records or replays, or on a machine RZX does not cover. | ✅ Implemented |
| `rzx stop` | | | A recording: stop and write it (the line names the frames and the file). A playback: stop playing; the machine continues live; frees the keyframes (no seeking afterwards). | ✅ Implemented |
| `rzx status` | | | File, state (`playing` / `finished` / `desynced` / `stopped`), frame and progress, desyncs with the first one's frame, expected and actual counts and PC, interrupt drift against the machine's own raster, options; `Record:` with the recording's file, frames, interrupts, repeats and `IN` values. | ✅ Implemented |

`snapshot load <file.rzx>` and `open <file.rzx>` also play a recording, on the selected machine without switching the model.

`snapshot load <file.spg>` (a TS-Conf program) switches the selected machine to TS-Conf (`TSL`) first unless `--no-switch` is given, and prints the new instance id. An `.szx` saved on another model, or a `.z80` / `.sna` the machine cannot hold (a 128K file on a 48K: the machine its header names; a Pentagon 512 file on a Pentagon 128), switches only with `--switch` (or `[SNAPSHOT] SwitchModel=1` in the configuration) and is refused otherwise with the machine it needs. Every plane takes the same choice: WebAPI `snapshot/load` `switch_model` (body or query), MCP `load_software` `switch_model`, Lua `snapshot_load(path, {switch_model = true})`, Python `unreal.snapshot_load(path, switch_model=True)`; not given, an SPG switches and the others are refused. A script bound to one machine (a Lua script bound to an instance, Python `Emulator`) never switches. The Qt window does the same ([webapi-interface.md → Snapshots](./webapi-interface.md#snapshots-implemented-separately)).

**Terms**:
- *Frame* (RZX): the stretch between two interrupts, measured in opcode fetches (R-register increments); not the 50 Hz video frame.
- *Desync*: the program left the recorded path - more `IN`s than recorded in a frame, fewer, or more fetches than recorded.
- *Drift*: T-states between the interrupt the recording forces and the one the emulated machine would raise itself; it only shifts the picture, never the program.

**Conventions** (defaults as SkoolKit `rzxplay.py`):
- `--ei-short-frame`: a frame of 1-2 fetches right after `EI` means "the interrupt was blocked by EI". Default: the interrupt is taken at every frame end while interrupts are enabled.
- `--ld-air-quirk`: the NMOS `LD A,I` / `LD A,R` parity-flag quirk on the frame interrupt. Default off: the recording emulators did not apply it.
- `--ignore-later-snapshots`: skip snapshot blocks after the first. Default: a snapshot block between input blocks (multiload, rollback point) replaces the machine where the block before it ends, and the playback goes on (`rzx status` counts them); a snapshot for another machine stops the playback with the reason.

While a recording plays: fast tape, turbo tape and fast disk read as off, the disk autostart is disarmed, live keyboard / mouse input and the command typer are refused. Turbo mode, pausing, breakpoints, stepping and analyzers work. Machines whose interrupt is not the ULA frame interrupt (TSConf, Sprinter) are refused.

**Recording.** The recorder sits on the same hooks as the player: the `IN` hook stores each value the devices answer, and a frame ends where the player will end it - before the step that accepts a maskable interrupt (the acknowledge is no fetch), or, with interrupts disabled, at the first instruction boundary inside the INT pulse (once per pulse; never right after a `DD` / `FD` prefix). So a `DI` stretch longer than a video frame still gives one RZX frame per video frame, and an `EI` later in the same pulse adds a short frame ending in the interrupt. Live input (keyboard, joystick, mouse, the command typer) reaches the machine as always - that is what gets recorded. Fast tape, turbo tape and fast disk read as off and the disk autostart is disarmed for the recording (a playback would not repeat them). Limits: an NMI (RZX has no NMI) or a frame over 65535 fetches (a CPU clock far above 3.5 MHz) ends the recording at the last frame boundary, written; tool edits of memory or registers while recording are not in the file; one input block (no rollback points). The last frame is closed where the recording stops, so a playback reaches the stopped state at the boundary before the playback's last frame end (where, with interrupts enabled, it takes one more interrupt). Off, the recorder costs nothing: the `IN` path tests one pointer for the player and the recorder together, and the per-step work runs only behind its own step-work bit.

**Time travel during a playback.** Start TTD recording (`ttd start`) after `rzx play`: every TTD checkpoint keeps the playback's position (frame, fetch count, `IN` position, counters), so `ttd seek`, reverse steps and find-last work inside the playback, and running on from a seek plays the recording on from there. A seek back to before an `rzx stop` (or the end) plays the recording again; a seek after it runs live. Seek after `ttd stop`, as always. A playback cannot start while TTD records (it loads a snapshot), and `rzx seek` is refused then; after it, `rzx seek` drops a stopped TTD history (it replaces the machine from its keyframe). The recording itself is not in the TTD session: a saved session restores the playback only on a machine with the same recording loaded.

**Examples**:

```
rzx play games/ericfloaters.rzx
rzx status
rzx play games/greenberet.rzx --tolerant      # a 128K recording: the 48K becomes a 128K first
rzx seek 5000                                 # back or forward to frame 5000 (1:40 of play)
rzx stop
rzx record runs/bug.rzx                       # record from now: play until the bug shows
rzx stop                                      # RZX recording: 1520 frames written to .../runs/bug.rzx (stopped)
rzx play runs/bug.rzx                         # the same run, every IN and interrupt as recorded
```

### 13. Joystick Input Injection

Drive the Kempston joystick of the selected emulator from a script, a remote tool or an AI agent
(design: [tdd-kempston-joystick.md](../../../inprogress/2026-09-15-atm-baseconf-highres-ports/tdd-kempston-joystick.md)).

**How the device works, in one paragraph.** The Kempston joystick is one byte, active high:
a held button is a 1 bit. The program running on the machine reads it with `IN #1F` and
tests the bits. Worked example: up and fire held reads `0x18` (up = bit 3 = 8, fire = bit 4 =
16). Unlike the mouse it is not relative: the byte is the state, so `joystick set 0x18`
means "exactly up and fire are held now". Machines that decode the port: ZX-Evo (ATM3, `IN #1F`
outside shadow mode, where `#1F` is the floppy controller), Scorpion (`#FF1F`), TS-Conf (`#1F`), Pentagon (`#1F`
outside a TR-DOS session), Profi (`#1F` in the normal port set), Sprinter (`#1F` outside TR-DOS, `#FF` in it) and the
Next (its left DB9 connector). The 48K, 128K, +2, +2A, +3 and the ATM Turbo 2+ (no Kempston on the board) accept
the input with a warning, because the program cannot see it ([.recipe/input/joystick.md](../../../../.recipe/input/joystick.md)).

**Buttons and limits** (same in every interface):

| Value | Meaning | Allowed |
| :--- | :--- | :--- |
| button | `right` 0x01, `left` 0x02, `down` 0x04, `up` 0x08, `fire` 0x10, `b5` 0x20, `b6` 0x40, `b7` 0x80; any case | several at once: `up+fire`, `up,fire`, or a list |
| `state` (`set`) | the whole device byte, D5..D7 included | 0 ... 255 |
| `frames` (`tap`) | how long the buttons are held, in emulated frames | 1 ... 65535, default 2 |

Out-of-range values are rejected, not clamped, with the same wording everywhere
(`state=300 out of range 0..255`, `frames=0 out of range 1..65535`, `unknown joystick button
'jump' (up, down, left, right, fire, b5, b6, b7)`; on a ZX Next the list adds `a, c, start, x, y, z, mode and right.<button>`: the pads' extra buttons and the right connector).

**Timing.** The machine's own thread owns the input while the emulator loop lives, so the change
is queued and applied at that thread's next instruction: at once on a running machine, and on the
next executed instruction (`run_frames`, `step`, `resume`) on a paused one. The line the command
prints (and the `state` of the WebAPI / Lua / Python reply) is the state at the time of the reply,
so on a paused machine it still shows the state before the change; `run_frames 1` and `joystick
status` show the result. The program reacts when it next reads the port, and for reproducible
results you `pause`, inject, then `run_frames N`. `tap` presses and releases at the end of the
N-th emulated frame. (The Kempston mouse queues the same way.)

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `joystick press` | | `<buttons>` | Press and hold buttons; the others stay as they are. | ✅ Implemented |
| `joystick release` | | `<buttons>` | Release buttons (cancels a pending tap on them). | ✅ Implemented |
| `joystick set` | | `<state\|buttons\|none>` | Exactly these buttons are held: a byte (`0x18`, `24`), a list, or `none`. Cancels a pending tap. | ✅ Implemented |
| `joystick tap` | | `<buttons> [frames]` | Press, hold `frames` (default 2), release on its own. A new tap replaces a pending one. | ✅ Implemented |
| `joystick clear` | `joystick release_all` | — | Release everything, cancel a pending tap. | ✅ Implemented |
| `joystick status` | `joystick info` | — | State byte, held buttons, the `IN #1F` value, whether this machine decodes the port (and, when not, how to fit the `kempston` card), host key bindings, pending tap. The `Ports:` line (fields `port_decoded`, `port_source` `board` / `card`, `kempston_mouse_feature`, `kempston_mouse_fitted`, `ports_text` on WebAPI / MCP / Lua / Python) says whether `#1F` reads the stick right now, through the board or a plugged `kempston` card, and whether the Kempston mouse is on its ports `#FADF` / `#FBDF` / `#FFDF` (feature `kempstonmouse` off frees them). | ✅ Implemented |
| `joystick list` | | — | The button names and their bits. | ✅ Implemented |
| `joystick help` | | — | Subcommand help. | ✅ Implemented |

**Warnings (the command still succeeds):**
- *Not fitted* (`[INPUT] Joystick=NONE`, or feature `kempstonjoystick` off): `joystick not
  present: the guest reads 0x00 on the joystick port`.
- *No Kempston interface on the machine* (48K, 128K, +2, +2A, +3, ATM Turbo 2 / 2+ without the slot card
  `kempston`): `no Kempston joystick interface on this machine: the guest cannot see the buttons; fit the `kempston`
  card: slots plug edge.1 kempston (...)` - the plug command for this machine
  ([slots.md](../../../features/slots.md#the-kempston-joystick-interface)); `joystick status` adds it as `Fit:`.

**Errors:** no joystick device: `Joystick device not available`; TTD replay in progress
(the journal owns the input): `TTD replay in progress (recorded input drives the machine); live
joystick input refused`.

**Host keys.** The keypad keys (`kp_8` up, `kp_2` down, `kp_4` left, `kp_6` right, `kp_0`
fire by default; `[INPUT] JoystickKeys=`) drive the same byte through the core, so there is
nothing to call for them. They do not go through these commands.

**Worked example** (ATM3, nothing held):

```bash
pause
joystick press up+fire  # Joystick pressed: up,fire -> state=0x18 buttons=up,fire (IN #1F=0x18)
joystick release up     # Joystick released: up -> state=0x10 buttons=fire (IN #1F=0x10)
joystick set 0xE5       # exactly bits 0, 2, 5, 6, 7
joystick tap fire 5     # fire for 5 frames, then released by the machine's frame loop
run_frames 6
joystick set none
```

Every surface offers the same verbs: CLI (this section), WebAPI `GET /emulator/{id}/joystick`
and `POST .../joystick/press|release|set|tap` ([webapi-interface.md](./webapi-interface.md)),
MCP `joystick_input`, Lua `joystick_*` ([lua-interface.md](./lua-interface.md)), Python
`emu.joystick_*` ([python-interface.md](./python-interface.md)); the Qt status bar shows a
joystick LED while a button is held.

### 14. ZX-bus Slots

The cards on the machine's buses (General Sound, NeoGS, TurboSound FM, MoonSound, Covox / SounDrive, the network
cards, the ZX-MultiSound): which bus and slot a card sits in, which cards fit together and what a change does to the
others. Design: [ZX-bus slots](../../../inprogress/2026-10-03-zx-bus-slots/architecture.md) §9; the user guide is
[docs/features/slots.md](../../../features/slots.md), the recipe [.recipe/machines/slots.md](../../../../.recipe/machines/slots.md).

**How a change works.** Every change is planned first against the machine's slot set: the plan says which cards the
new one would remove (two cards that do the same job, e.g. two General Sound cards), which built-in devices it hides
(the Pentagon's own AY under a TurboSound card), whether the card really fits the bus (`real`, behind an `adapter`,
or `unrealistic`) and which media a removed card takes along. A change that removes a card (or fits one
unrealistically) is refused with that plan unless the request says `--replace` (owner decision Q1); `--dry-run` shows
the plan and changes nothing. Applied, the machine **restarts** with the new slot set (owner decision Q6): a new
emulator instance (a new id; the selection follows it), the machine state is lost, disks, tapes and cards' media follow
into the slots with the same id. A removed card's medium with unsaved writes (`sd.ngs`) needs `--media save` or
`--media discard`. No change while a TTD recording runs.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `slots` | `slots list` | `[--json]` | The board, its buses (kind, arbitration, physical slots; a bus the board has no connector for is marked as bolted on), every slot with its card, options, adapter, fit and state (a disabled card with the reason), the built-in devices (active, switched off, shadowed by a slot, replaced in their socket) and the plan log | ✅ Implemented |
| `slots catalog` | | `[slot] [--json]` | Every card with its options (name, values, default) and how it would fit this machine now: the slot the planner suggests (with `slot`: a plug into that slot, the card there now `inSlot`), the fit, `fits` / `needs-replace` (with the cards it would remove) / `refused`, the slots it is fitted in | ✅ Implemented |
| `slots matrix` | | `[table]` | The compatibility tables (functions, cards, card-x-card, machines, card-x-machine) as markdown | ✅ Implemented |
| `slots plug` | | `<slot> <card> [opt=val ...] [--replace] [--dry-run] [--media save\|discard] [--adapter <id>]` | Put a card into a slot: `zxbus.2`, `zxbus.next` (the next free one), `ay-socket`, or `auto` (where the planner puts it). Options as `name=value`, a set option as a comma list (`dip=ym,saa`) | ✅ Implemented |
| `slots remove` | | `<slot> [--replace] [--dry-run] [--media save\|discard]` | Take the card out of a slot | ✅ Implemented |
| `slots set` | | `<slot> opt=val ... [--replace] [--dry-run]` | Change the card's options (merged over the current ones) | ✅ Implemented |
| `slots gs` | `gs switch_personality` | `<gs\|gs-lw\|neogs>` (also `z80`, `lw`, `ngs`) `[--replace] [--dry-run]` | The General Sound personality: the card in the GS slot replaced by the other one (owner decision Q10), applied by the restart like every change. Only the `gs_lightweight` feature still swaps the card in place | ✅ Implemented |

The reply of a change: the status (`applied`, `dry-run`, `refused`, `recording`, `failed`), the plan line by line
(`removes zxbus.1 = gs [ram=512k rom=1.05] (D1): shares gs` - the options are the ones that put the card back, the
rule in brackets), the restart
(`restarted: emulator <old> -> <new> (running)`) and where the media went. `--json` prints the same object the WebAPI
returns.

**Worked example** (the shipped Pentagon: TSFM in the AY socket, NeoGS, MoonSound, SounDrive):

```
slots plug zxbus.next multisound --dry-run
# refused: needs replaceIfIncompatible: removes `zxbus.1` `neogs`: shares `gs`; ...
#   removes zxbus.1 = neogs [ram=2m] (D1): shares `gs`
#   removes zxbus.3 = soundrive [mode=both] (D1): shares `soundrive`
#   removes ay-socket = tsfm (D3): pointless pair: `zxbus.4` would shadow it ...
slots plug zxbus.next multisound gsRam=2m --replace
# applied ... restarted: emulator 8618a033-... -> ed55c5ad-... (running)
slots set zxbus.4 ctrlMask=classic
slots remove zxbus.4
```

A model switch (`model <name>`) carries the cards: each stays in its slot where the new machine has that bus, moves
behind an adapter where it needs one, and the cards the new machine cannot take are listed with the reason. A new
machine can be given its slot set at creation: WebAPI / MCP `create` with `"slots": {"zxbus.1": "multisound"}`.

The legacy INI keys (`[SOUND] GSType`, `TurboSound`, `MoonSound`, `CovoxFB`, `SD`, `[NETWORK] Card`) still work: they
are translated into slots when the machine is created (a deprecation line in the log). New configs use `[SLOTS]`:

```ini
[SLOTS]
ay-socket = tsfm
zxbus.1 = neogs
zxbus.1.ram = 4m
```

Every surface offers the same verbs and replies (one core layer, `SlotControl`): WebAPI `GET /emulator/{id}/slots`,
`/slots/catalog`, `/slots/matrix`, `POST /slots/{slot}/plug|remove|options` ([webapi-interface.md](./webapi-interface.md),
OpenAPI tag `Slots`), MCP `inspect_state` aspect `slots` and `emulator_manage` actions `slots_plug` / `slots_remove` /
`slots_set` / `slots_catalog` / `slots_matrix`, Lua `slots_state()` / `slots_plug()` ... ([lua-interface.md](./lua-interface.md)),
Python `unreal.slots_state()` / `unreal.slots_plug()` ... ([python-interface.md](./python-interface.md)), and the Qt
window Machine > Slots.

The network settings change the ZX-bus network cards the same way (owner decision Q11): `network set card=zxnetusb
[--replace] [--dry-run] [--media save|discard] [--json]` plans the removes and plugs as one slot change, restarts the
machine and applies the other keys of the request to it; settings without a card change apply in place (`accepted`).
WebAPI `POST /network/config` (with `replaceIfIncompatible` / `dryRun` / `mediaDisposition`), MCP `emulator_manage`
`network_configure` (`settings`), Lua / Python `network_configure`, and the Qt Network window's card boxes do the same.

### 14a. Device Histories

The history of each device's own state machine (the WD1793 commands, the AY register writes, the GS port and
activity events), named by the device's registry id (`beta128`,
`zxbus.1`): off (zero cost), a ring (the standby mode), a capture with any limit, and a stream to a JSON Lines file.
Module doc: [device-history.md](../debugger/device-history.md) (REST, WebSocket, MCP, Python, Lua).

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `history` | | | Every device history: device, what it records, mode, limit, written, kept, dropped, the stream | ✅ Implemented |
| `history <device>` | | `[N] [since=S]` | The device's stats and its newest N records (all by default), oldest first. `since=S`: a cursor, the first N records numbered after S instead, each with its `seq`, and `next_since` (the next read's S), `missed` (records after S no longer kept), `restarted` (S was past the newest: cleared since); a poller pages forward with no gap ([device-history.md](../debugger/device-history.md#reading-after-a-cursor)) | ✅ Implemented |
| `history <device> mode` | | `<off\|ring\|capture> [limit=N] [stream=<file>] [stream_limit=N] [filter=<term>]...` | Configure: ring size or capture cap (0: none); `stream=` a file every record goes to as well, empty to stop it; `filter=` which records are recorded at all, a term `field=value[,value\|a-b]` per word (`filter=side=host filter=out=true`, on the other planes one text `"side=host out=true"`; `filter=` every record; [device history](../debugger/device-history.md)). Starts afresh | ✅ Implemented |
| `history <device> clear` | | | Drop the records and counts | ✅ Implemented |
| `history <device> pause` | `resume` | | Hold the history: nothing recorded, the records kept; `resume` goes on | ✅ Implemented |

### 15. Game Controllers

Two sides through one control layer each, with the same verbs, options and replies on every surface. The **machine
side** (`ControllerControl`, per emulator) holds the joystick connectors and the retro devices in them (Kempston,
Sinclair 1 / 2, Cursor, keys, Fuller, the Next's pads). The **host side** (`HostInputControl`, per process: the Qt
client's game controllers) holds the host devices, their profiles and bindings, and their haptics. Design:
[controller manager surfaces](../../../inprogress/2026-10-17-controller-manager/surfaces.md) §2-§8; haptics:
[haptics.md](../../../inprogress/2026-10-17-controller-manager/haptics.md) §10.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `controllers [list]` | `[--json]` | The machine's connectors: id, alias, kind, the retro device each holds, what is held | ✅ Implemented |
| `controllers get` | `<connector>` | One connector and the controls it holds now | ✅ Implemented |
| `controllers plug` | `<connector\|auto> <device> [opt=val ...] [async]` | Plug a retro device (`kempston-joystick`, `sinclair-joystick port=2`, `keys-joystick keys=up:q,...`, `md6-pad`); `auto` takes the first free connector that fits. Waits for the frame boundary unless `async` | ✅ Implemented |
| `controllers unplug` | `<connector>` | Free a connector | ✅ Implemented |
| `controllers options` | `<connector> opt=val ...` | Change the options of the device a connector holds | ✅ Implemented |
| `controllers targets` | `<device>` | The connectors that take a retro device, in order, with the default | ✅ Implemented |
| `controllers auto` | `[apply]` | The device access evidence (as `monitor devices.access`) and the decision: `device`, `connector` (the machine's connector for the reads' input role: `kempston` on a Pentagon, `next.left` on a Next; null when it has none), `input`, `label`, `reason`, `hint`, and for reads no device answers the card that would (`card`, `card_slot`; each board channel lists its `candidates`); `apply` opens a window of the watch again | ✅ Implemented |
| `controllers devices` | | The connected host devices: id, name, family, layout, backend; with the Qt client also `role` (`role_set`: chosen, else the family's default), `layers` (up, bottom to top: `play`, `debug`, a context layer such as `@ttd`), `context` (of the instance it acts on), `outputs` (`haptic`, `steps`), `feel` (its top layer's `steps`, `clicks`, `marks`, `min_interval_ms`), `battery` (`known`, `text`; when known `level`, `coarse`, `charging`, `wired`), `light` (`available`, else the `reason`) and `notice` (what is missing and how to fix it, such as the udev rule; absent when nothing is) | ✅ Implemented |
| `controllers context` | | Machine, the loaded program's `file_sha256`, `signatures` (§18) and `file_set`, the game profiles they match (`game_matches` [{`id`, `how`}], strongest first), where the haptics come from (`haptics_reason`), the manual game profile, the applied profiles, warnings | ✅ Implemented |
| `controllers match` | `[path] [signatures=a,b] [file_sha256=..] [file_set=..] [machine=..]` | The game profiles a program's signatures choose (D7: signature, file SHA-256, then the TR-DOS file set's fuzzy rule): `matches` [{`id`, `how`}], `profile` (the one chosen, empty: `next` is `port-reads`, the heuristic decides), `haptics_reason`. A `path` is a host file whose signatures the Qt client computes; without options, the loaded program | ✅ Implemented |
| `controllers profiles` | `[set=game\|play\|debug\|scheme] [machine=..]` | Every profile with kind, scope, specificity and whether it applies | ✅ Implemented |
| `controllers profile` | `<id>` | One profile as YAML | ✅ Implemented |
| `controllers save` / `delete` / `apply` | `<file>` / `<id>` / `<id\|none>` | Save a profile file into the user's profiles; delete a user profile; choose the game profile by hand | ✅ Implemented |
| `controllers bindings` | `[device=..] [layer=play\|debug]` | The effective bindings, each with the profile it came from | ✅ Implemented |
| `controllers bind` / `unbind` | `<control> field=val .. [family=..\|device=..\|profile=..] [layer=..]` | Change one binding in a user profile, saved and applied at once | ✅ Implemented |
| `controllers scheme` | `<scheme/kempston\|scheme/qaop-space\|none> [family=..\|device=..\|profile=..]` | How the pad works: the scheme the user profile extends | ✅ Implemented |
| `controllers haptics` | `[device]` | Per host device: whether the emulator drives its motors (`available`, else the `reason`), its `actuators` (`low`, `high`, `left-trigger`, `right-trigger`) and the test `effects` (`id`, `label`, `ms`) | ✅ Implemented |
| `controllers rumble` | `<device> [effect]` | Play a test effect on a host device: `identify` (default), `low`, `high`, `clicks`, `left-trigger`, `right-trigger`, `swell` (a Surface Dial: `identify`, `click`, `clicks`, `buzz`) - the ones `haptics` lists for it | ✅ Implemented |
| `controllers output` | `<device> <tick\|double\|buzz>` \| `<device> steps=N clicks=on\|off` \| `<device> marks=second,edge` | A control surface's outputs (the Surface Dial): play a haptic pattern; set its steps per turn (1..3600) and whether each step clicks (`off`: a free wheel) until its context or layers change; or play a seek's marks (strongest first) as its top layer's feel plays them, with the marks' rate limit (`played`, `mark`, `pattern`, else `reason`) | ✅ Implemented |
| `controllers haptics_trial` | `[<file>\|clear]` (REST / MCP / Python: `text`, `clear`) | The session trial of game haptics: a play profile's `events:` / `haptics:` (YAML or JSON, as in a game profile file), checked as that profile would be, laid over the loaded game's haptics and armed at once (`game.events` shows its events); memory only, never written; `clear` or another program drops it; no argument answers `active`, `sources`, `trial`, `haptics_profile`, `haptics_reason` ([haptics.md §11](../../../inprogress/2026-10-17-controller-manager/haptics.md#11-surfaces)) | ✅ Implemented |
| `controllers light` | `<device> <#RRGGBB\|r,g,b\|off>` | Set a pad's light colour (a DualSense / DualShock 4 light bar) where the OS lets the emulator set it: macOS a DualSense over USB, else GameController's light once the pad is matched; Windows a DualSense over USB; Linux the LED class with the udev rule. `unavailable` with the reason elsewhere | ✅ Implemented |
| `controllers role` | `<device> <player\|debugger-remote\|disabled>` | What a host device is for: a player (the play layer, a connector), a debugger remote (its debug bindings only, never a connector) or nothing. Kept by device id across a replug | ✅ Implemented |
| `controllers pin` | `<device> <follow-focus\|all\|pinned:<emulator id>>` | Which instance a host device drives: the one whose window has the focus (default), every instance (a demo on the video wall), or one. `devices` shows it as `pin` | ✅ Implemented |
| `controllers identify` | `<device>` | Rumble the device for 300 ms and blink its light white (then back to its colour) where it has them, to tell two identical pads apart (`rumble`, `light`, `ms`; `unavailable` with both reasons when it has neither) | ✅ Implemented |
| `controllers player` | `<device> [connector\|auto\|none]` | The connector a player pad's `auto:` targets drive: read it, choose one (it wins over the machine's order and a profile's pin for the session), `auto` back to the automatic choice, `none` no connector. The dialog's drag and drop, Swap joystick ports and Reset bindings to default | ✅ Implemented |
| `controllers probe` | `[device]` | The input backends: `running`, else the `reason`; the devices each found with their database `match` (`step`, `score`) and `notice`; `user_devices` (the `devices.user.json` path); with a device its endpoints: backend, name, role (`input`, `outputs`), the controls its driver decodes, rumble, light, battery | ✅ Implemented |
| `controllers reports` | `<device>` | The device's newest raw HID input reports in hex (up to 16, oldest first). The read arms the backend's tap; it disarms itself 3 s after the last read. macOS IOHID (and the fake backend); elsewhere `unavailable` with the reason | ✅ Implemented |
| `controllers database` | `[<vid:pid>\|<SDL GUID>\|<device>\|<family>] [bus=usb\|bt] [name=..] [version=..]` | The device database (built-in plus devices.user.json): the families count, the ids devices.user.json holds (`user`, `user_file`), and with a key the `query` (`vid`, `pid`, `bus`, `version`, `name`, `sdl_guid`) and the `match`: `family`, `name`, `layout`, `images`, `glyphs`, `controls`, `map`, `player`, `role`, the `step` (`exact`, `vid-pid`, `name`, `unknown`) and `score`, and whether the entry is the user's | ✅ Implemented |
| `controllers database_save` / `database_delete` | `<file>` / `<id>` | Add or replace an entry of devices.user.json (one family as JSON; a built-in id changes only the fields it names, such as `images`), validated and written at once; remove one. The picture changes at once, a name or match when the device connects again. The dialog's Picture… saves through it | ✅ Implemented |
| `controllers database_import` | `<file> [save=false]` | Import a `gamecontrollerdb.txt` line or a RetroArch autoconfig file: the map (canonical -> raw control), the entries with no control here (`skipped`), the `gamecontrollerdb` line; unless `save=false` the user family `user-<vid><pid>` (`entry`) in `devices.user.json`, merged over a user entry of that id, which a connected device of that VID / PID takes at once. The dialog's Import mapping… | ✅ Implemented |
| `controllers learn` | `<device> [start\|status\|skip\|back\|finish\|cancel] [controls=..] [name=..] [save=false]`, `<device> sample <control> [value]` | The learn wizard of an unknown device, as data: `start` takes the device (its controls answer the prompts and reach nothing else), each step answers the prompt (`control`, `prompt`, `index` / `count`, `waiting_for_release`, `map`); a press on the device answers it, `sample` feeds a raw control as a script; `finish` saves the map as a user family (as `database_import`) with its `gamecontrollerdb` line; `cancel` saves nothing | ✅ Implemented |
| `controllers aliases` | | The device aliases, old id -> new id (`from`, `to`, `connected`, `name` when connected): a pad first seen through GameController alone (`gc:...`) and later matched to its HID device goes on under the HID id, and the profiles and player pins naming the old id apply to the new one; kept in `aliases.yaml` next to the user profiles ([architecture.md §5](../../../inprogress/2026-10-17-controller-manager/architecture.md)) | ✅ Implemented |
| `controllers unalias` | `<old id>` | Forget an alias: the profiles naming the old id stop applying to the new one; saved and applied at once. `unknown-alias` (404) when there is none | ✅ Implemented |

**Device database.** `<user config>/unreal-ng/controllers/devices.user.json` is read at start over the compiled-in
database; the three verbs read and edit it on every plane (WebAPI `GET /api/v1/controllers/database`,
`POST .../database_save {text}`, `POST .../database_delete {id}`; MCP `controllers` with the same actions; Python
`controllers_database(vidpid=, guid=, device=, bus=, name=, version=, family=)`,
`controllers_database_save(text)`, `controllers_database_delete(id)`, `controllers_database_import(text, save=True)`). `database_import` is
`POST .../database_import {text, save}` (also `POST .../database/import`); `player`, `probe` and `reports` are `POST .../player {device, connector}`,
`GET .../probe?device=..` and `GET .../reports?device=..`, Python `controllers_player(device, connector=None)`,
`controllers_probe(device=..)`, `controllers_reports(device)`. Design:
[device-database.md §4](../../../inprogress/2026-10-17-controller-manager/device-database.md#4-user-overrides).

```
controllers database 045e:0b22 bus=bt
# Device database (27 families):
#   xbox-elite-2: Xbox Elite Wireless Controller Series 2
#     layout xbox, images xbox-elite-2, exact match, score 100
#   devices.user.json: no entries
controllers database_save my-elite.json      # {"id": "xbox-elite-2", "images": "xbox-elite-2"}
controllers database_import sn30.txt         # one gamecontrollerdb.txt line: user-2dc86101
controllers player usb:2dc8:6101:1 sinclair-1
controllers reports usb:2dc8:6101:1
```

**Haptics.** The test effects are debug feedback: they play while the game's haptics are held back (paused machine,
TTD replay, turbo), and they are the effects of the dialog's **Test haptics** (Tools > Controllers). A device the
emulator cannot drive answers `rumble` with `unavailable` and the reason, the same text as the dialog's tooltip:
keyboards and mice have no motors; a DualSense rumbles over USB only for now; on macOS an Xbox pad rumbles over
Bluetooth only (over USB neither its driver nor GameController moves a motor, haptics.md §9); on Linux the event
device needs write access (a udev rule). An unknown effect is `bad-request` with the effects the device has.

**Battery and light.** `devices` shows each device's battery as the OS reports it, and `unknown` when it does not:
GameController gives no level for an Xbox Elite 2 (macOS), GameInput has no battery API (Windows; XInput pads report
wired or four coarse steps), a Linux pad has one where its driver registers a power supply. The values are the
backends' copies, refreshed on their own threads, so a read never waits for a device. Design:
[surfaces.md §2](../../../inprogress/2026-10-17-controller-manager/surfaces.md#battery-light-and-notice-built).

```
controllers devices
# Host devices:
#   bt:054c:0ce6:1f2e3d4c  DualSense Wireless Controller (dualsense)
#     role player (default); layers play
#     battery charging, 40 %; light settable
#   bt:045e:0b22:c6928f45  Xbox Elite Wireless Controller Series 2 (xbox-elite-2)
#     role player (default); layers play
#     battery unknown; light none
controllers light bt:054c:0ce6:1f2e3d4c #ff8000
# OK: light #ff8000 on DualSense Wireless Controller
```

```
controllers haptics
# Haptics (device, the effects rumble plays or why not):
#   bt:045e:0b22:c6928f45  Xbox Elite Wireless Controller Series 2
#     effects: identify, low, high, clicks, left-trigger, right-trigger, swell
controllers rumble bt:045e:0b22:c6928f45 clicks
# OK: Three clicks on Xbox Elite Wireless Controller Series 2
```

**Control surfaces** (control surfaces design [profiles.md](../../../inprogress/2026-10-18-control-surfaces/profiles.md),
[controls-and-feedback.md](../../../inprogress/2026-10-18-control-surfaces/controls-and-feedback.md)). A debug profile
has context layers besides `debug`: `@ttd` is up while the instance's context (§16, `ctx.set`) is `ttd`,
`@debug.*` while it starts with `debug.`; the longest match wins, above `debug`. Its `haptics` section is per layer
(`{steps, clicks, marks, min_interval_ms}`), and an action binding's `curve` object (`{unit, min, max, rate_lo,
rate_hi}`) reaches the action as its params. A Surface Dial starts in role `debugger-remote` (its family's
default role) and runs the shipped `builtin/debug/surface-dial`: in `ttd` it scrubs with `ttd.seek_by` and feels the
marks the seek crosses. The Qt client sets the context from the debugger's panes (`debug.disasm`,
`debug.registers`, `debug.memory`, `debug.stack`) and the TTD panel (`ttd`), and the Dial follows it.

```
controllers devices
# Host devices:
#   bt:045e:091b:3c1e2f4a  Surface Dial (surface-dial)
#     role debugger-remote (default); layers debug, @ttd; context ttd
#     feel {"steps":36,"clicks":true,"marks":{"bookmark":"double","edge":"buzz",...},"min_interval_ms":40}
controllers output bt:045e:091b:3c1e2f4a marks=ten_seconds,second
# OK: ten_seconds -> double on Surface Dial
```

**Roles, pins and unknown devices.** `role` and `pin` are the device card's choices (ui-ux.md §3), kept by device
id while the process runs. A device the database does not know reports raw controls (`button.<n>`, the sticks and
hat the HID descriptor names, `axis.<n>` for the rest); `learn` or `database_import` gives it a control map, saved
in `<user config>/unreal-ng/controllers/devices.user.json` and read at the next start, and from then on each raw
control also reports as its canonical control (`button.2` as `south`), so the play and debug profiles of a pad work
on it. Design: [device-database.md §3-§4](../../../inprogress/2026-10-17-controller-manager/device-database.md#4-user-overrides),
[ui-ux.md §3.5](../../../inprogress/2026-10-17-controller-manager/ui-ux.md#35-learn-wizard-unknown-devices).

```
controllers learn usb:1234:5678:0100:a1 start controls=dpad.up,dpad.down,south,east
# OK: USB Gamepad: learning; its controls reach nothing else until finish or cancel. Press Up
#   (press Up on the pad, then)
controllers learn usb:1234:5678:0100:a1
# OK: 2/4: Press Down
controllers learn usb:1234:5678:0100:a1 skip
controllers learn usb:1234:5678:0100:a1 sample button.2
controllers learn usb:1234:5678:0100:a1 finish
# OK: USB Gamepad: 2 controls mapped, saved as user-12345678 (the reply's gamecontrollerdb holds its SDL line)
controllers database 1234:5678
# OK: 1234:5678 is USB Gamepad (user-12345678, vid-pid, score 80)
```

Every surface offers the same verbs:

| Surface | Machine side | Host side | Haptics |
| :--- | :--- | :--- | :--- |
| CLI | `controllers <verb> ...` | `controllers <verb> ...` (`aliases`, `unalias <old id>` too) | `controllers haptics [device]`, `controllers rumble <device> [effect]`, `controllers output <device> ...`, `controllers light <device> <color>` |
| WebAPI | `GET /emulator/{id}/controllers[/{connector}]`, `POST .../controllers/{connector}/{verb}` | `GET` / `POST /api/v1/controllers/{verb}` (the wrong method answers 405; `GET .../aliases`, `POST .../unalias {id}`) | `GET /api/v1/controllers/haptics?device=`, `POST /api/v1/controllers/rumble {device, effect}`, `POST /api/v1/controllers/output {device, pattern \| steps, clicks \| marks}`, `POST /api/v1/controllers/light {device, color}` |
| WebSocket | | `{"op":"call","method":"GET","path":"/api/v1/controllers/devices"}` on `/api/v1/ws` (every route is a call) | `{"op":"call","method":"POST","path":"/api/v1/controllers/output","body":{...}}`, the same for `/light` |
| MCP | `controllers` actions `list` ... `input` (with `target`) | `controllers` actions `devices` ... `scheme`, `aliases`, `unalias` (`id`) (no target) | `controllers` actions `haptics` (`device`), `rumble` (`device`, `effect`), `output` (`device`, `pattern`, `steps`, `clicks`, `marks`), `light` (`device`, `color`) |
| Python | `controllers_list()`, `controllers_plug()`, ... `controllers_input()` | `controllers_host(verb, **options)` and `controllers_profiles()`, `controllers_bind()`, ..., `controllers_aliases()`, `controllers_unalias(id)` | `controllers_haptics(device="")`, `controllers_rumble(device, effect="identify")`, `controllers_output(device, pattern=, steps=, clicks=, marks=)`, `controllers_light(device, color)` |
| Lua | `controllers(verb, connector, device, opts)` | `controllers_host(verb, opts)` (`aliases`, `unalias` through it, no helpers of their own) | `controllers_haptics([device])`, `controllers_rumble(device, [effect])`, `controllers_output(device, pattern \| {steps=, clicks=, marks=})`, `controllers_light(device, color)` |

Devices, the database and the learn wizard:

| Surface | Role, pin, identify | Probe, database, import | Learn |
| :--- | :--- | :--- | :--- |
| CLI | `controllers role <device> <role>`, `pin <device> <pin>`, `identify <device>` | `controllers probe`, `database <key>`, `database_import <file>` | `controllers learn <device> <step> ...` |
| WebAPI | `POST /api/v1/controllers/role {device, role}` (`pin`, `identify` alike), or `POST /api/v1/controllers/host/{device}/{role\|pin\|identify\|learn}` | `GET /api/v1/controllers/probe`, `GET /api/v1/controllers/database?vidpid=\|guid=\|device=`, `POST /api/v1/controllers/database/import {text, save}` | `POST /api/v1/controllers/learn {device, step, ...}` |
| WebSocket | `{"op":"call","method":"POST","path":"/api/v1/controllers/role","body":{...}}` | `{"op":"call","method":"GET","path":"/api/v1/controllers/probe"}` | the same `call` of `/api/v1/controllers/learn` |
| MCP | `controllers` actions `role` (`device`, `role`), `pin` (`device`, `pin`), `identify` (`device`) | `probe`, `database` (`vidpid`, `guid`, `device`, `name`, `version`), `database_import` (`text`, `save`) | none: the wizard needs a person pressing the controls |
| Python | `controllers_role(device, role)`, `controllers_pin(device, pin)`, `controllers_identify(device)` | `controllers_probe()`, `controllers_database(vidpid=, guid=, device=)`, `controllers_database_import(text, save=True)` | `controllers_learn(device, step="status", **options)` |
| Lua | `controllers_host("role", {device=, role=})` (no named wrappers: Lua is P3) | `controllers_host("probe")`, ... | `controllers_host("learn", {...})` |

Each returns the reply every surface returns: `ok`, `error` (`bad-request`, `unknown-device`, `unknown-profile`, `unknown-alias`,
`unavailable`, `read-only`), `message` and the verb's fields; `--json` in the CLI prints it as is. The host side needs
the Qt client (it owns the game controllers): a headless process answers `unavailable`.

### 16. Host Actions

The host actions by id (control surfaces design
[actions.md](../../../inprogress/2026-10-18-control-surfaces/actions.md)): run control (`run.pause_toggle`,
`run.step_in`, `run.turbo_hold`, ...), time travel (`ttd.step_back_frame`, `ttd.jog_frames`, ...), the machine
(`mach.reset`, `mach.nmi`, `mach.turbo_toggle`, `mach.start`, `mach.cold_reset`), and the actions a Stream Deck
scenario runs instead of REST steps (`input.key`, `input.type`, `input.joystick`, `basic.run`, `feature.toggle`,
`set.speed`, `set.toggle`, `set.value`, `audio.mute_toggle`, `audio.source_mute`, `audio.source_solo`,
`audio.source_volume`, `audio.volume_by` (a source or a channel `ay1.a`), `media.open`, `media.tape`, `media.eject`,
`snapshot.quick`, `video.overscan_toggle`, `dbg.mode_toggle`, `ttd.seek`, ...: the full list with their params in
[actions.md §1.1](../../../inprogress/2026-10-18-control-surfaces/actions.md#11-scenario-actions-sd6)) and the scrub
(`ttd.scrub_*`). The GUI's own verbs (the debugger and its panes, the windows, the screenshot to the clipboard, the
on-screen keyboard, the Controllers window) are not actions: they are commands of the
[GUI control plane](../gui-control/README.md). Each takes the companion
scope of the REST route it replaces. The core `ActionRegistry` (`core/src/emulator/actions/`) holds them; a pad,
the Surface Dial, a Stream Deck and every plane below run the same ids, on one actions worker per instance, in order.
The gate of the caller's origin applies: an automation client that changes the machine gets the implicit run-control
session, a companion is checked against its scopes, the GUI and host devices are refused while another surface holds
control.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `action [list]` | `[--json]` | Every action: id, label, group, kind (`press`, `delta`, `level`, `text`), `held`, the companion scope it needs now, `needs_pause`, the `params` it reads (one line, `?` = optional), and whether it can run now for this caller or why not (`not_now` "the machine is running: pause it first", `Not Implemented` for the stubs, `Run-control held`, `companion_forbidden`, `held_by_other`) | ✅ Implemented |
| `action run` | `<id> [value] [param=val ...] [--json]` | Run one on the selected instance and wait for it. Value by kind: press `press` (default) / `release`; delta signed steps; level 0..1; text. Parameters as `name=value` words: `run.to_scanline line=N`, `run.frames count=N`, `input.key key=caps+1`, `media.open path=game.tap`, `feature.toggle name=turbomode`, `ttd.seek_by unit= min= max= rate_lo= rate_hi= rate=`. The reply: `ok`, `error`, `message`, `result` (a step: `pc`, `sp`, `state`, `stop`) | ✅ Implemented |
| `action context` | `[--json]` | The instance's surface context: the one in force, whether somebody set it and who (`by`), the default it returns to | ✅ Implemented |

The control-surface actions of phase S2 ([actions.md §2-§4](../../../inprogress/2026-10-18-control-surfaces/actions.md#2-ttdseek_by)):

| Action | Kind | What |
| :--- | :--- | :--- |
| `ttd.seek_by` | delta | A dial's seek: `delta` steps at `rate` steps/s through the acceleration curve (`params`: `unit` `frames` (1 -> 100 per step) or `seconds` (0.02 -> 2), `min`, `max`, `rate_lo` 4, `rate_hi` 40; `rate` as a parameter where the plane has no rate field), clamped to the history (never past its end), one seek to the target frame's start. The result: the seek's body (`reached`, `arrived_at`, `halt_reason`, `state`) plus `from`, `frame` (the target), `frames`, `fps` and `marks` [{`kind`, `frame`}], strongest first: `edge` (clamped), `barrier` (stopped at a replay barrier), `bookmark`, `ten_seconds`, `second` (counted from the history's first frame). Without a history: `not_now` "no time travel history: press TTD REC to record" |
| `run.step_by` | delta | Forward: step in, at most 16 times, a breakpoint ends it (`stopped_by: breakpoint`); back: instruction steps back through the history, at most 16 (without a history `not_now` "no time travel history: press TTD REC to record"). Needs a pause. The result: the last step's body plus `steps` (instructions executed), `direction` |
| `ctx.set` | text | Set the instance's surface context (`play`, `ttd`, `ttd.timecode`, `debug.disasm`: lowercase letters, digits, `.`, `_`, `-`); the last setter wins; `""` returns to the default (`ttd` when the instance has a history, else `play`). A change posts `NC_SURFACE_CONTEXT`. Needs no scope. The result: `context`, `previous`, `set`, `by`, `default` |

The picture and window actions (Stream Deck use case C9, `core/src/emulator/actions/pictureactions.cpp`): each one
a change of the [GUI window display settings](#gui-window-display-settings) or the
[overscan viewport](#overscan-viewport), with the same validation. Headless the window ones are listed and unavailable
(`not_now` "no window"); their toggles read the copy the window published, never the GUI thread. None needs a
companion scope (their routes change nothing).

| Action | Kind | Params | What | Toggle readout |
| :--- | :--- | :--- | :--- | :--- |
| `video.gpu_toggle` | press | `on?` | GPU acceleration on / off (flips without `on`) | `toggle.video.gpu_toggle` |
| `video.crt_toggle` | press | `on?` | CRT effects on / off | `toggle.video.crt_toggle` |
| `video.crt_profile` | press | `profile?` (a name, `next`, `prev`; next) | The CRT profile; cycling skips the shaders without the GPU | |
| `video.crt_param_by` | delta | `name` | One parameter of the active profile moved by the dial's steps (its own step, clamped); the result has `value` | |
| `video.crt_params_reset` | press | `name?` | The active profile's parameters (or one) back to their initial values | |
| `video.blending` | press | `on?`, `frames?`, `weights?`, `decay?` | Temporal blending on / off; with only `frames` / `weights` / `decay` the switch stays | `toggle.video.blending` |
| `video.blending_decay_by` | delta | | The exponential decay by steps of 0.1 (0.1..0.9; switches the weights to exponential) | |
| `video.temporal_toggle` | press | `on?` | The temporal effects as the Temporal Effects dialog has them: on runs the chosen effect, off stops whichever runs and keeps the choice | `toggle.video.temporal_toggle` |
| `video.temporal_effect` | press | `effect?` (`blend`, `dlss`, `next`; next) | The effect: frame blending or the ZX DLSS de-flicker, one at a time; while on it switches at once (readout `video.temporal`) | |
| `video.viewport` | press | `viewport?` (a name, `next`, `prev`; next) | The overscan frame's crop | |
| `view.fullscreen` | press | `on?` | Full screen on / off | `toggle.view.fullscreen` |
| `view.scale` | press | `scale?` (1..4, `next`, `prev`; next) | Fit the window to the picture at that zoom | |
| `view.picture` | press | `view?` (`full`, `screen`, `content`, `next`, `prev`; next) | The whole frame with its border, the screen alone or the program's content | |
| `view.toolbar`, `view.status_bar` | press | `on?` | Show / hide the bar | `toggle.view.toolbar`, `toggle.view.status_bar` |
| `view.next_layers` | press | `on?` | The ZX Next layers window | `toggle.view.next_layers` |
| `view.next_layers_mode` | press | `mode?` (layers, composed, winner, `next`, `prev`) | Its mode | |
| `view.next_layer` | press | `name` (ula, layer2, tilemap, sprites), `on?` | One layer's tick | `toggle.view.next_layer.<name>` |
| `hud.toggle` | press | `on?` | The HUD | `toggle.hud.toggle` |
| `hud.theme` | press | `theme?` (a name, `next`, `prev`) | The HUD's theme | |
| `hud.notice` | press | `name` (a `hud_notices` id), `on?` | One notice category | `toggle.hud.notice.<id>` |
| `osd.keyboard_picture` | press | `picture?` (an id, `next`, `prev`) | The keyboard picture for the machine shown | |
| `osd.keyboard_style` | press | `style?` (`photo`, `schematic`, `hybrid`, `next`, `prev`) | How the on-screen keyboard is drawn | |

Readouts: `video.window` (the published WindowDisplay report, `available`), `video.crt_params` (`profile`, `kind`,
`values` {name: value}), `video.viewport` (the VideoViewport report).

| Surface | List | Run |
| :--- | :--- | :--- |
| CLI | `action list` | `action run ttd.jog_frames -10` |
| WebAPI | `GET /api/v1/controllers/actions[?instance=]` | `POST /api/v1/controllers/actions/{id}` `{instance?, value?, params?}` |
| WebSocket | `{"op":"call","method":"GET","path":"/api/v1/controllers/actions"}` | `{"op":"call","method":"POST","path":"/api/v1/controllers/actions/{id}","body":{...}}`; or `join` + `{"op":"action","id":…,"value":…,"rid":…}` on the `surface` topic ([websocket-interface.md §3.1](websocket-interface.md#31-the-surface-topic)) |
| MCP | `actions` action `list` (`target`) | `actions` action `run` (`id`, `value`, `params`, `target`) |
| Python | `emu.actions()` | `emu.action(id, value=None, **params)` |
| Lua | `actions()` | `action(id, [value], [params])` |

Run, step and time-travel units (Stream Deck use cases D1, D2, D3, D5, D6; `core/src/emulator/actions/steppingactions.cpp`,
2026-10-21). Each calls the core verb of its route and takes that route's scope:

| Action | Kind | Params | What |
| :--- | :--- | :--- | :--- |
| `run.pace_set` | press | `preset?`, `interval_ms?` | Choose the pace (§2.1); off full speed on a running machine it pauses and paces |
| `run.pace_next`, `run.pace_prev` | press | | A finer / coarser preset |
| `run.pace_by` | delta | | A dial walks the ladder |
| `run.pace_shuttle_faster`, `run.pace_shuttle_slower` | level | | A spring-loaded ring (the ShuttlePRO's) moves the pace from where it is: a preset per position further from the centre (level n / 7), coarser up to full speed / finer; the return changes nothing |
| `run.pace_toggle` | press (toggle) | | Run at the pace / stop; at full speed pause / continue (the dial's push); `toggle.run.pace_toggle` |
| `run.pace_stop`, `run.pace_step` | press | | Stop the pace; one step at it |
| `run.to_pixel` | press | | To the first paper pixel (needs a pause) |
| `run.until_pc` | press | `pc`, `max_tstates?`, `breakpoints?` | Until PC = `pc` (needs a pause); `hit`, `stop` |
| `run.to_cursor` | press | `addr`, `max_tstates?` | To the address; a breakpoint on the way stops it (needs a pause). The GUI passes its disassembly cursor (`disassembly.run_to_cursor` on the [GUI control plane](../gui-control/README.md)); without `addr` it is `Bad Request` |
| `run.step_line`, `run.to_line` | press | `max_tstates?`; `line` | Source level (a loaded listing; `Conflict` "No listing loaded") |
| `run.step_by` | delta | `unit?` (instructions, frames, scanlines, tstates), `count?` | Forward runs `count` units a step, back steps back through the history in the unit |
| `ttd.step_back_scanline`, `ttd.step_forward_scanline` | press | `count?` 1..1000 | A scanline (N) back (`reverse-step scanlines`) or forward (a seek to the T-state) |
| `ttd.bookmark_prev`, `ttd.bookmark_next` | press | | The previous / next bookmark from the position; `Conflict` "no earlier bookmark" / "no later bookmark" |
| `ttd.bookmarks` | press | | The bookmark list |
| `ttd.find_last_write`, `ttd.find_last` | press | `addr` (find_last: or a range; the GUI passes its memory cursor: `memory.find_last_write`, `memory.find_last`), `access?` (find_last: write, read, execute, io), `seek?` (true), and the find-last filters | The last access before now, then the seek there (`seeked`, `arrived_at`) |
| `ttd.seek_start`, `ttd.seek_end` | press | | The history's first frame / its end |
| `ttd.unit_back`, `ttd.unit_forward` | press | `unit?`, `count?` | One step of the scrub unit |
| `ttd.scrub_unit` | text | `count?` | The unit a dial scrubs in: `frames`, `seconds`, `batch` (10 frames), `instructions`, `tstates` (100), `scanlines`, `bookmarks`, or `next` / `prev`; the `ttd.position` topic and readout show it (`unit`, `unit_count`) |
| `ttd.journal_build`, `ttd.journal_build_cancel` | press | `from_frame?`, `to_frame?` | Build the write journal / cancel a build |
| `ttd.export_clip` | press | `path`, `from?` (the start), `to?` (the end), `chunk?` | A range of the history as a lossless clip |
| `dbg.follow_pc`, `dbg.labels_toggle`, `dbg.scroll_mode_toggle`, `dbg.goto` | press (Qt) | `addr` (goto) | The disassembly: back to PC, labels on / off (`toggle.dbg.labels_toggle`), byte / command scroll, an address |
| `dbg.metadata_toggle`, `dbg.metadata_regions_toggle`, `dbg.metadata_colours_toggle`, `dbg.metadata_notes_toggle` | press (Qt) | | The debugger's use of the memory markup (Debug > Metadata): all of it, the disassembly's data rows and instruction starts, the memory view's colours, the notes in the comments and tooltips; global, kept in the settings like the labels (`toggle.<id>`) |

`ttd.seek_by` takes the same `unit` (else the instance's scrub unit): frames and seconds keep the acceleration
curve, `batch` moves `count` frames a step, the others answer through the verbs above, with `unit` in the result.

The context (read; set with `ctx.set`) and a dial's seek on every surface:

| Surface | Context | Seek by |
| :--- | :--- | :--- |
| CLI | `action context` | `action run ttd.seek_by -3 rate=18 unit=frames` |
| WebAPI | `GET /api/v1/surfaces/context[?instance=]` | `POST /api/v1/controllers/actions/ttd.seek_by` `{"value":{"delta":-3,"rate":18},"params":{"unit":"seconds"}}` |
| WebSocket | `{"op":"call","method":"GET","path":"/api/v1/surfaces/context"}`; push: topic `surfaces.context`, or `ctx` on the `surface` topic | the same POST as a `call`, or `{"op":"action","id":"ttd.seek_by","value":{"d":-3,"rate":18,"unit":"seconds"},"rid":1}` on the `surface` topic; the cursor: topic `ttd.position` or the `ttd.position` readout ([websocket-interface.md §3](websocket-interface.md#3-topics)) |
| MCP | `actions` action `context` | `actions` action `run`, `id` `ttd.seek_by`, `value` `{delta, rate}`, `params` |
| Python | `emu.context()` | `emu.action("ttd.seek_by", -3, rate=18, unit="seconds")` |
| Lua | `context()` | `action("ttd.seek_by", {delta = -3, rate = 18}, {unit = "seconds"})` |

The TTD cursor (the position, the history's bounds, the state, paused, `fps`) is the `ttd position` verb on every
surface (CLI `ttd position`, `GET /api/v1/emulator/{id}/ttd/position` and its `call`, MCP `time_travel` `position`,
`ttd_position()` in Lua and Python).

Errors, the same on every surface: `Not Found` (no such action or instance), `Bad Request` (a value of the wrong
kind), `not_now`, `Run-control held`, `held_by_other`, `revoked_by_user`, `companion_forbidden`, `held_by_session`,
`Not Implemented`; the WebAPI answers 404, 400, 409, 403, 501.

The catalogue rows also carry `description` (one sentence, for a palette's tooltip) and `toggle` (the action has an
on / off state, shown by the readout `toggle.<id>`); the list has `rev`, the catalogue's revision (bumped when an action
is registered or dropped; `NC_ACTION_CATALOGUE`).

#### 16.1 Surface targets, readouts, activity

Which instance each control surface drives (Stream Deck integration
[targeting.md](../../../inprogress/2026-10-19-streamdeck-integration/targeting.md)): the core's `TargetState` holds
the **views** (a window with one active instance: unreal-qt's main window, the video wall), their focus order, and the
**surface sessions** (a Stream Deck, one per serial; a REST surface) with their **pins**. The **followed instance** is
the active instance of the front view that has one; headless, the selected instance, else the sole one. A WebAPI
request without an instance id acts on the followed instance (T-1). The verbs are `actions::surfaces::Call`
(`core/src/emulator/actions/surfacesapi.h`), the same on every plane:

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `surface views` | | The views in focus order (`id`, `name`, `owner`, `active`, `index`) and the followed instance as a target object | ✅ Implemented |
| `surface target` | `[session]` | A target object: `instance`, `index`, `model`, `ram_kb`, `view` {`id`, `name`} or null, `mode` (`follow`, `view`, `instance`), `pin`, `source` (`view`, `selected`, `sole`, `none`); the followed instance's, or a session's | ✅ Implemented |
| `surface sessions` | | Every surface session: `id`, `name`, `kind`, `serial`, `pin`, `target`, `notice` (why a pin fell back) | ✅ Implemented |
| `surface pin` | `<session> <target>` | Pin a session: `follow` (unpin), `view:<id>` (that window's active instance), `instance:<id|index>`. `Not Found`: no such session, view or instance; `not_now`: a view pin on a headless host | ✅ Implemented |
| `surface readouts` | `[names] [instance=]` | The readouts now (names or prefixes: `ttd.position`, `run.state` (`speed`: the host setting 1..16), `machine`, `media.tape`, `media.disk` (each drive with `dirty`: unsaved changes), `audio.mute`, `debug.mode`, `toggle.*`, and the monitoring names of [§17](#17-monitoring): `host.*`, `emulator.stats`, `debug.breakpoints`, ...); default all, of the followed instance. Unknown names are listed in `unknown` | ✅ Implemented |
| `surface activity` | `[since] [instance=] [limit=]` | The activity feed: each action the registry ran (`seq`, `id`, `value`, `origin`, `surface`, `ok`, `error`, `t_ms`, `merged`), deltas of one surface within 100 ms merged; `last` (the next `since`), `dropped` | ✅ Implemented |
| `surface view_add` / `view_update` / `view_remove` | `<name> [active=]` / `<view> [active=] [activate=true]` / `<view>` | A view of the automation plane (a window of another process, tests); `activate` moves any view to the front as a focus would; the active instance of a client's window is its own (`Conflict`) | ✅ Implemented |
| `surface session_open` / `session` / `session_close` | `<name> [kind=] [target=]` / `<id>` / `<id>` | A surface session of the automation plane (a REST surface with a target of its own); a deck's session comes with the surface topic's `join` (S4) | ✅ Implemented |

| Surface | Views / target | Pin | Readouts / activity |
| :--- | :--- | :--- | :--- |
| CLI | `surface views`, `surface target [s1]` | `surface pin s1 view:v1` | `surface readouts run.state,media.*`, `surface activity 12` |
| WebAPI | `GET /api/v1/surfaces/views`, `GET /api/v1/surfaces/target[?session=]`, `GET /api/v1/surfaces/sessions[/{id}]` | `PUT /api/v1/surfaces/sessions/{id}/pin` `{"target":"view:v1"}` | `GET /api/v1/surfaces/readouts?names=`, `GET /api/v1/surfaces/activity?since=` |
| WebSocket | each route as a `call` | the same `call`; the push: `target` on the `surface` topic (S4, on `NC_SURFACE_TARGET`) | `call`s; the pushes `readout`, `activity` on the `surface` topic (S4) |
| MCP | `actions` action `views`, `target` (`session`), `sessions` | `actions` action `pin` (`session`, `pin`) | `actions` action `readouts` (`names`, `target`), `activity` (`since`, `limit`) |
| Python | `emu.surfaces("views")`, `emu.surfaces("target", session="s1")` | `emu.surfaces("pin", session="s1", target="view:v1")` | `emu.surfaces("readouts", names=["run.state"])`, `emu.surfaces("activity", since=12)` |
| Lua | `surfaces("views")` | `surfaces("pin", {session = "s1", target = "view:v1"})` | `surfaces("readouts", {names = {"run.state"}})`, `surfaces("activity", {since = 12})` |

In the GUI (T-2): the status bar's surface icon (lit while a surface drives the window; a click lists every surface
with "Pin here" / "Unpin") and the surfaces table of Tools > Controllers (each surface, what it drives, its pin).

#### 16.2 The Stream Deck daemon

unreal-qt supervises the Stream Deck companion `unreal-streamdeck` (Stream Deck integration
[daemon.md §7](../../../inprogress/2026-10-19-streamdeck-integration/daemon.md#7-supervision-by-unreal-qt)): it starts
it when a deck is attached (or always, or never), restarts it after a crash, adopts one that already runs and gives its
lease back at quit. The verbs are `companion::streamdeck::Call` (`core/src/emulator/companions/streamdeckapi.h`), the
same on every plane; a host without unreal-qt (headless, the video wall) answers `503 supervisor_unavailable` to all
but `status` and `udev`.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `streamdeck status` | | The supervisor and the daemon: `state` (`detached`, `off`, `waiting`, `starting`, `running`, `adopted`, `foreign`, `backoff`, `failed`, `stopped`, `missing`: no daemon binary), `mode`, `activity`, `api_port`, `viewers_port`, `binary`, `own`, `pid`, `deck_attached`, `restarts`, `failures`, `restart_in_ms` / `retry_in_ms`, `last_exit`, `error`, `log`, `brightness`, `pack`; `daemon` (its `/api/v1/health`: `version`, `decks`, `viewers`, `parents`, `host`, `surface`, `pairing`), `decks` (its `/api/v1/decks`) | ✅ Implemented |
| `streamdeck start` / `stop` / `restart` | | Start it (or adopt the one running), also in mode `off`; stop it (`POST /api/v1/quit`, terminated after 2 s; not started again until `start`); both | ✅ Implemented |
| `streamdeck settings` | `[mode=off\|deck\|always] [activity=off\|flash\|line] [api_port=] [viewers_port=] [binary=]` | Read, or change and read. Kept in unreal-qt's settings; new ports or a new binary restart a daemon of ours. `activity` is Q-3 (default `flash`) | ✅ Implemented |
| `streamdeck pairing` | | The daemon's pairing: `state` (`idle`, `requesting`, `pending` with `code`, `paired`, `denied`, `expired`, `refused` with `error`, `unreachable`), `paired`, `companion_id` | ✅ Implemented |
| `streamdeck pair` / `pair_cancel` | | The daemon asks unreal-ng for a pairing (one companion for every deck); a daemon on the same host is approved at once (a loopback request without a browser `Origin`), one over the network by the user at the GUI (the prompt, or Tools > Stream Deck...), never a plane. `not_running` (409) without a daemon | ✅ Implemented |
| `streamdeck revoke` | `[id]` | Revoke the daemon's companion (default its own, from its companion file): its token stops at once, the deck says `COMPANION REVOKED - TOUCH TO PAIR` | ✅ Implemented |
| `streamdeck brightness` | `[deck] [value]` | A deck's brightness 0-100 (`deck` its serial, default `first`): read, or set and keep for that serial (set again when the daemon restarts) | ✅ Implemented |
| `streamdeck packs` | | The daemon's icon packs (its `GET /api/v1/packs`): `packs` (`name`, `title`, `style`, `source`, `fallback`, `background`), `default` (drawn when neither the deck nor its scenario names one) | ✅ Implemented |
| `streamdeck pack` | `[deck] [pack]` | A deck's icon pack (`deck` its serial, default `first`): read (`deck`: `serial`, `pack` drawn, `setting`, `scenario_pack`), or set to a pack of `packs` or `scenario` (its scenario's `settings.pack` again) and keep for that serial (unreal-qt's settings `StreamDeck/pack`; set again when the daemon restarts). A pack set at the daemon (Stream Deck Studio's toolbar, `sdctl pack`) is kept the same way | ✅ Implemented |
| `streamdeck udev` | | The Linux udev rule (`70-unreal-streamdeck.rules`) and how to install it: an AppImage cannot | ✅ Implemented |

| Surface | Status / settings | Start / stop | Pairing / decks |
| :--- | :--- | :--- | :--- |
| CLI | `streamdeck`, `streamdeck settings mode=always` | `streamdeck stop` | `streamdeck pair`, `streamdeck brightness 40`, `streamdeck packs`, `streamdeck pack A1B2C3 os4` |
| WebAPI | `GET /api/v1/streamdeck`, `GET` / `PUT /api/v1/streamdeck/settings` | `POST /api/v1/streamdeck/start` \| `stop` \| `restart` | `GET` / `POST` / `DELETE /api/v1/streamdeck/pair`, `POST /api/v1/streamdeck/revoke`, `GET` / `PUT /api/v1/streamdeck/decks/{deck}/brightness`, `GET /api/v1/streamdeck/packs`, `GET` / `PUT /api/v1/streamdeck/decks/{deck}/pack`, `GET /api/v1/streamdeck/udev` |
| WebSocket | each route as a `call`; the topic `streamdeck.status` pushes the changes (state, pid, decks, viewers, pairing, `pack` per deck) | the same `call`s | the same `call`s |
| MCP | `streamdeck` action `status`, `settings` (`mode`, `activity`, ...) | `streamdeck` action `start`, `stop`, `restart` | `streamdeck` action `pairing`, `pair`, `pair_cancel`, `revoke`, `brightness` (`deck`, `value`), `packs`, `pack` (`deck`, `pack`), `udev` |
| Python | `emu.streamdeck("status")`, `emu.streamdeck("settings", mode="always")` | `emu.streamdeck("stop")` | `emu.streamdeck("pair")`, `emu.streamdeck("brightness", value=40)`, `emu.streamdeck("pack", deck="A1B2C3", pack="os4")` |
| Lua | `streamdeck("status")`, `streamdeck("settings", {mode = "always"})` | `streamdeck("stop")` | `streamdeck("pair")`, `streamdeck("brightness", {value = 40})`, `streamdeck("pack", {pack = "os4"})` |

In the GUI: Tools > Stream Deck... (the same status, Start / Stop / Restart, when to start it, the activity look, the
pairing with Pair / Approve / Revoke, each deck's icon pack (the daemon's packs, or "Its scenario's") and brightness,
"Surfaces..." to the surfaces table, Open / Show Studio with whether Stream Deck Studio runs and what its deck shows
([studio.md](../../../companions/streamdeck/studio.md#2-running-it-with-the-daemon)), the udev rule on Linux). The daemon's own automation (`127.0.0.1:37053`, REST + MCP) is in
[docs/companions/streamdeck/daemon.md](../../../companions/streamdeck/daemon.md#automation).

#### 16.3 Machine, media, input and recording actions

The catalogue actions of the machine area (Stream Deck use cases C1.5, C3.3, C4.3, C4.5, C5, C6.4, C6.5, C7, U1.3,
U1.5; `core/src/emulator/actions/hostactions_machine.cpp`, the full table with params, scopes and executors in
[actions.md §1.1](../../../inprogress/2026-10-18-control-surfaces/actions.md#11-scenario-actions-sd6)): every plane
runs them as `action run <id>` (CLI), `POST /api/v1/controllers/actions/{id}` (REST and its WebSocket `call`, or
`action` on the `surface` topic), MCP `actions` `run`, Lua `action(id, value, params)`, Python `emu.action(id, ...)`.
Their readouts (`readouts.h`, `machinereadouts.h`) are pushed by the `surface` topic, and as WebSocket state topics of
the same name: `media.recent`, `media.rzx`, `cap.record`, `machine.switches`, `input.connectors`.

| Action | Params | What | Readout |
| :--- | :--- | :--- | :--- |
| `mach.start` | `model` (a short name, a variant `TSL-VDAC2` / `PROFI-PLUS` / `48K-BETA128` and their aliases, a ZX-Poly configuration), ... | Start a machine (in place by default); the names `machines::Resolve` takes are the ones `EmulatorManager` creates (before 2026-10-21 variants and ZX-Poly configurations were refused here and by `POST /emulator/{id}/model`) | `machine` |
| `mach.switch` | `name` (`turbo`, `cpm`), `on?` (flips) | The Profi's front panel (v3 / v5 TURBO, v5 CP/M) | `toggle.mach.switch.<name>`, `machine.switches` |
| `mach.previous` | `replace?`, `stranded?`, `ram_power_on?` | Start the model used before this one (the machine history of the process) | `machine.previous` |
| `media.insert`, `media.swap`, `media.export`, `media.discard`, `media.rescan`, `media.create` | `drive`, the verb's | The media verbs a key needs; `media.swap` with `with` exchanges two drives' disks; `media.export` writes another format (disk: trd, scl, udi, fdi, dsk, td0, mgt, img, mb2, d80, pro, hfe, scp; tape: tap, tzx); `media.create` `format` `trdos` (formatted), `plus3`, `unformatted` (`raw`), `size` for IDE / SD (`64M`) | `media.disk` (with `changed`), `media.tape` |
| `media.open_recent` | `index?`, `kind?` | Open one of the files opened lately ([media.md → Recent files](../../../features/media.md#recent-files)) | `media.recent` |
| `rzx.play`, `rzx.record`, `rzx.stop`, `rzx.seek` | play: `path`, `tolerant?`, `switch_model?`; record: `path`; seek: `frame` or `by` | RZX playback and recording (§12); `rzx.stop` writes a recording or ends a playback | `media.rzx` (`recording`, `record_frames`) |
| `input.joystick_type` | `kind` (kempston, sinclair1, sinclair2, cursor, fuller, keys, md6, none), `connector?` | The joystick on a connector (§15) | `input.connectors` |
| `input.mouse_button`, `input.mouse_release` | `button`, `hold?`, `frames?` | Kempston mouse buttons (§11); the mouse itself is `feature.toggle name=kempstonmouse` | |
| `cap.record_toggle`, `cap.record_pause` | `preset?`, `format?`, `container?`, `audio?`, `mode?`, `profile?`, `path?`, ... | Video recording (§5.8) over `capture::RecordingControl`; a start without a path writes `<user data>/recordings/` | `toggle.cap.record_toggle`, `cap.record` |
| `cap.record_start`, `cap.record_stop` | start: as `cap.record_toggle` | The Stream Deck's REC and STOP keys: `cap.record_start` starts a recording (`conflict` while one runs; state `toggle.cap.record_start` while one runs), `cap.record_stop` stops it and is unavailable (`not_now`) while nothing records, so a deck dims its key. The `cap.record` readout's `video` / `audio_only` say which kind runs (the VIDEO and AUDIO pages light their own REC key) | `toggle.cap.record_start`, `cap.record` |
| `cap.clip_last` | `seconds?` (10), `format?` (gif), `path?`, `scale?` | The last seconds of a running TTD recording as a video file: the recording pauses for browsing at its end, the clip is written, the recording goes on from that point, the run state as it was. Without a recording: `not_now` | |
| `ttd.export_clip` | `from`, `to`, `path?`, `codec?`, `scale?` | A TTD range as a clip: a `.gif` / `.mp4` / `.mkv` / `.webm` / `.mov` / `.avi` path writes a video (`ttd export-clip` takes such a path on every plane too), a folder the lossless clip | |
| `cap.audio_capture` | `source?`, `seconds?` (5), `path?` | One sound source (or the mix) for N emulated seconds into a WAV (needs a running machine; waits for the capture) | |

The plane verbs that came with them:

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `switch` | `[turbo\|cpm [on\|off]]` | The front-panel switches: list, read, flip. WebAPI `GET` / `POST /api/v1/emulator/{id}/switches` `{name, on}`, MCP `emulator_manage` `switches` / `switch` (`switch`, `on`), Lua `emu:get_switch(name)` / `emu:set_switch(name, on)`, Python `emu.get_switch(name)` / `emu.set_switch(name, on)`, WebSocket topic `machine.switches` | ✅ Implemented |
| `recent` | `[kind] [--json]`, `clear [kind]` | The files opened lately per kind (`snapshot`, `tape`, `disk`, `rzx`, `image`, `cd`), newest first. WebAPI `GET` / `DELETE /api/v1/recent[?kind=]`, MCP `media` `recent` / `recent_clear`, Lua `recent_files([kind])` / `recent_clear([kind])`, Python `recent_files(kind)` / `recent_clear(kind)`, WebSocket topic `media.recent`, Qt File > Recent Files | ✅ Implemented |
| `videorecord presets` | | The recording presets (§5.8). WebAPI `GET /api/v1/recording/presets`, MCP `capture_media` `record_presets`, Lua / Python `recording_presets()` | ✅ Implemented |
| `media create` | `--format trdos` | A formatted TR-DOS blank (also `disk create <drive> [cyl] [sides] trdos`, `POST /disk/{drive}/create {"format": "trdos"}`, Lua / Python `disk_create`) | ✅ Implemented |

#### 16.4 The GUI control plane's methods

What the program's windows and views do (scroll a memory view, zoom the screen, focus a tile) is the GUI control
plane's ([gui-control](../gui-control/README.md), design
[§4.10](../../../inprogress/2026-11-07-gui-control-plane/README.md#410-one-port-the-gui-methods-in-the-cores-api)).
A program with a core and the plane (unreal-qt, the video wall) registers its methods with the core
(`core/automation/common/guimethods.h`); the core hands each call over and passes the plane's answer back, so the
same commands, targets and refusals as `unreal-gui` reach every GUI program on the machine through this program's
ports. No session or companion scope. Without a plane (headless) every call answers `no_gui`.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `gui list` | `[--json]` | Every GUI program on the machine: its windows and views, their interfaces, commands, state and machine, the focus records. WebAPI `GET /api/v1/gui`, MCP `gui_list`, Lua / Python `gui_list()` | ✅ Implemented |
| `gui catalogue` | `[--json]` | The interfaces, their commands and parameters (`name=kind`, `?` optional). WebAPI `GET /api/v1/gui/catalogue`, Lua / Python `gui_catalogue()`; MCP: one tool per interface | ✅ Implemented |
| `gui state` | `<target>` | A node's state, interfaces and machine (`main/screen`, `debugger/memory`, `memory`, `memory@<instance>`). WebAPI `GET /api/v1/gui/state?target=`, MCP `gui_state`, Lua / Python `gui_state(target)` | ✅ Implemented |
| `gui <method>` | `[name=value ..] [target=<node>] [--json]` | Run a command: `gui memory.goto addr=0x6000`, `gui screen.zoom factor=2 target=main/screen`. A whole number is an int, `true` / `false` a bool, the rest text. Waits up to 15 s; prints the body, or `Error: <error>: <message>`. WebAPI `POST /api/v1/gui/{method}` (body: the parameters and `target`), MCP `gui_<interface>` (`action`: the command), Lua `gui_call(method, [params], [target])`, Python `gui_call(method, target="", **params)` | ✅ Implemented |

### 17. Monitoring

What a monitoring page shows (Stream Deck use case C10), read-only: what the host process uses, how fast each
instance runs, who is connected, and per instance a summary of its breakpoints, media, recording, labels, TTD,
profilers and controllers. The verbs are `monitoring::Call` (`core/src/emulator/monitoring/monitoringapi.h`), the
same on every plane. Each name is at once a verb, a WebSocket state topic of the same name (latest value, coalesced at
the subscriber's `max_hz`, [websocket-interface.md §3](websocket-interface.md#3-topics)) and a surface readout: the
topic pushes what the verb returns, without `ok` / `instance`. Reads take published state only: never a pause, never
a wait for an emulation thread; a list that is counted (breakpoints, media slots, symbol sets, connectors) is cached
by its manager's revision.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `monitor [all]` | `[instance=]` | Everything: `host`, `clients`, `video`, `devices` (`controllers.devices`), `instances` [{`instance`, `index`, `model`, and each instance name below}] (every instance, or the one named) | ✅ Implemented |
| `monitor host.stats` | | The process (never per instance): `cpu_percent` (over the last 0.5 s, 100 = one core busy), `cpu_percent_host` (of all `cores`), `rss_bytes`, `peak_rss_bytes`, `virtual_bytes`, `threads`, `cpu_time_s`, `uptime_s`, `interval_s`. macOS task_info / proc_pidinfo, Linux /proc/self/status, Windows GetProcessTimes / GetProcessMemoryInfo; sampled at most twice a second | ✅ Implemented |
| `monitor host.clients` | | Per plane (`rest` HTTP requests, `ws` `/api/v1/ws` sockets and their `call`s, `events` `/api/v1/companions/events`, `debug_ws` `/api/v1/websocket`, `mcp` POST `/mcp`, `cli` connections and commands): `connections` (open now), `opened`, `requests`, `dropped` (closed by the server for reading too slowly: a `ws` slow consumer); `companions` (paired), `instances`. An MCP tool's own WebAPI calls are not counted as REST | ✅ Implemented |
| `monitor video.present` | | The GUI window's way to the screen, the parts that change with the setup and never per frame (the counters stay in `video window`): `available` (false headless), `emulator`, `presenter` (metal / dxgi / gl-timed / vulkan / gl / software), `renderer` (gl / vulkan: what the GPU screen draws with, `""` the software screen), `present_policy`, `fixed_display`, `vrr`, `vrr_support` {`state`, `reason`}, `sync` {`mode` off / vrr / display_rate / interpolate (View > Video Synchronization's step in effect), `reason`}, `refresh_hz` {`min`, `max`}, `smooth` {`setting`, `mode` in effect, `device`, `game`}, `display` {`setting` keep / match, `state` keep / matched / unchanged, `reason`, `hz`, `original_hz`, `machine_hz`}, `delay` {`clamped` (the picture leads its sound: `video window` present.timing), `max_ms`}. The window publishes it when it changes, checked once a second (frame presenter design, section 6.4) | ✅ Implemented |
| `monitor controllers.devices` | | The host input devices (the process): `available` (false without a host input owner: no Qt client), `revision` (one more per change), `devices` [the `controllers devices` entries: `id`, `name`, `family`, `layout`, `backend`, `role`, `pin`, `layers`, `context`, `outputs`, `battery` {`known`, `text`, ...}, `light` {`available`, `reason`}, `notice`]. Published by the owner's poll when it changed, so a read never waits for the GUI thread ([surfaces, the topic](../../../inprogress/2026-10-17-controller-manager/surfaces.md#the-controllersdevices-topic-built)); in `monitor all` as `devices` | ✅ Implemented |
| `monitor emulator.stats` | `[instance=]` | The measured pace (MainLoop, a 0.5 s window, no lock on the emulation thread): `state`, `measuring` (false while paused or stopped), `fps`, `nominal_fps`, `speed_percent` (emulated time over wall time: fps / nominal × the host multiplier; 2x shows 200, turbo its rate), `frame_time_us` {`avg`, `max`} (the host time a frame's emulation took), `frame_budget_percent` (avg over the frame period), `halted_percent` (T-states in HALT), `interrupts_per_frame` (INTs the CPU accepted), `frame`, `t_states` (cumulative; while it runs taken at the window's end, so the value changes twice a second), `turbo`, `cpu` {`mhz`, `base_mhz`, `multiplier` (host × the machine's own turbo), `host_multiplier`, `hw_turbo_ratio`} | ✅ Implemented |
| `monitor debug.breakpoints` | `[instance=]` | The user breakpoints: `total`, `active`, `inactive`, `owned` (analyzers', DeZog's, hidden traps: not counted), `by_kind` {`memory`, `exec`, `read`, `write`, `port`, `port_in`, `port_out`, `keyboard`, `nextreg`, `beam`, `copper`, `magic`}, `groups` [{`name`, `total`, `active`}], `last_hit` {`id`, `type`, `address`, `access`, `group`, `note`} or null | ✅ Implemented |
| `monitor breakpoint_groups` | `[instance=]` | `groups` [{`name`, `total`, `active`, `ids`}] (also `GET /api/v1/emulator/{id}/breakpoints/groups`, `bp_groups()`; the CLI's `bpgroup list` names them too). Not a topic: `debug.breakpoints` pushes the groups' counts | ✅ Implemented |
| `monitor media.slots` | `[instance=]` | Every media slot: `slots` [{`id`, `kind`, `present`, `pending`, `name`, `format`, `dirty`, `changed_units`, `protect`}], `loaded`, `dirty` (any slot has unsaved changes) | ✅ Implemented |
| `monitor recording.state` | `[instance=]` | `available`, `enabled`, `recording`, `paused`, `mode`, `file`, `frames`, `duration_s`, `emulated_s`, `file_bytes`, `fps` | ✅ Implemented |
| `monitor debug.labels` | `[instance=]` | `total` labels, `sets` [{`id`, `title`, `enabled`, `symbols`}] (recounted on `NC_LABEL_CHANGED`, at most every 2 s) | ✅ Implemented |
| `monitor ttd.status` | `[instance=]` | From the published cursor: `state`, `recording`, `history`, `frame`, `first`, `end`, `frames`; from the published session summary (refreshed every 2 s at most, never the live session): `checkpoints`, `memory_bytes`, `history_bytes`, `page_store_bytes`, `bookmarks`, `write_journal_records`, `input_events`, `evicted_checkpoints`, `evicted_to_disk_segments`, `evicted_to_disk_checkpoints`, `read_back_segments`, `read_back_bytes`, `read_back_loads`, `read_back_hits` | ✅ Implemented |
| `monitor debug.analyzers` | `[instance=]` | Session states: `opcode`, `memory`, `calltrace` (`stopped`, `capturing`, `paused`), `coverage` {`available`, `recording`, `instructions`}, `cpuprofile` (`running` / `off` / `unavailable`), `pchist` (`armed` / `off`) | ✅ Implemented |
| `monitor debug.cpuprofile` | `[instance=]` | The CPU time profile's totals ([CPU time profile](../../analysis/cpu-profile.md)): `available`, `active`, `frames`, `tstates`, `instructions`, `acknowledges`, `routines`, `pages`, `depth`, `discontinuities`, `frames_kept` (relaxed reads: no hold, no copy) | ✅ Implemented |
| `monitor debug.timeline` | `[instance=]` | The twin timeline's published state (at most 10 Hz): `available` (a card CPU fitted), `armed` (a client holds a lease), `state`, `revision`, `cpu`, `frame`, `density` [the newest 10 frames: {`frame`, `main` {`commands`, `data_writes`, `data_reads`, `status_polls`, `accesses`}, `card` {`steps`, `idle_steps`, `busy_steps`, `interrupts`, `nmis`, `commands_taken`, `profiled`, `cycles`?}}]; the paused detail is `GET /debug/timeline` | ✅ Implemented |
| `monitor debug.buffers` | `[instance=]` | How full each trace buffer is (read at most once a second): `opcode`, `calltrace`, `calltrace_hot`, `porttrace`, `gsporttrace`, `pchist`, `aylog`, `coverage` (addresses run of 65536) each {`used`, `capacity`, `slot_bytes`, `used_bytes`, `capacity_bytes`, `percent`}, a buffer not allocated absent; `ttd` {`history_bytes`, `limit_bytes`, `limit_frames`, `memory_bytes`, `checkpoints`, `write_journal_records`, `write_journal_bytes`, `evicted_to_disk_segments`, `read_back_segments`, `read_back_bytes`} | ✅ Implemented |
| `monitor controllers.state` | `[instance=]` | `connectors` [{`id`, `kind`, `device`, `plugged`, `fixed`}], `plugged` | ✅ Implemented |
| `monitor game.events` | `[instance=]` | The game's events: the play profile's `events:` (and `haptics.sources`) as the haptic feed found them in live frames, with or without a haptic device ([breakpoint taps §7](../../../inprogress/2026-10-26-breakpoint-taps/README.md#7-game-events-the-profile-names-events-consumers-subscribe)): `available`, `profile`, `frame`, `seq`, `events` {`<name>`: {`kind` (`event` / `level`), `fires`, `last_frame`, `level`, `value` (the watched byte or word, else null)}}, `recent` [{`seq`, `frame`, `name`}] (the last 64 fired; a poller keeps the last `seq` it saw) | ✅ Implemented |
| `monitor devices.access` | `[instance=]` | The [device access watch](../../../inprogress/2026-11-02-device-access-watch/README.md): `available`, `active`, `continuous` (the feature `deviceaccess`), `frames_observed`, `window`, `dropped_channels`, `channels` [{`device` (the slot registry id), `channel` (`row.ef`, `reg.0e`, `1f`), `dir`, `port`, `input` (the claim's input role), `frames`, `reads_per_frame`, `tested_bits`, `sites` [{`pc`, `count`, `tested_bits`}], `other_sites`}]. Started by a media load (30 s), `controllers auto apply` or the feature; in `monitor all` only `channel_count` | ✅ Implemented |

`instance=` takes an id or an index; without it an instance's name reads the followed instance (T-1). Errors:
`Not Found` (404: no such name, no such instance).

| Surface | Everything | One name | Push |
| :--- | :--- | :--- | :--- |
| CLI | `monitor` | `monitor emulator.stats 1`, `monitor host.stats --json` | - |
| WebAPI | `GET /api/v1/monitor[?instance=]` | `GET /api/v1/monitor/{name}[?instance=]`, `GET /api/v1/emulator/{id}/breakpoints/groups` | - |
| WebSocket | `{"op":"call","method":"GET","path":"/api/v1/monitor"}` | the same `call` per name | topics `host.stats`, `host.clients`, `video.present`, `controllers.devices` (the process: no `instance`), `emulator.stats`, `debug.breakpoints`, `media.slots`, `recording.state`, `debug.labels`, `ttd.status`, `debug.analyzers`, `debug.cpuprofile`, `controllers.state`, `game.events`, `devices.access` (per instance); the same names as surface readouts |
| MCP | `inspect_state` aspect `monitor` | the aspect's JSON (the `all` body of the instance); `breakpoints` aspect carries `groups` | - |
| Python | `emu.monitor()` | `emu.monitor("emulator.stats")`, `emu.bp_groups()` | - |
| Lua | `monitor()` | `monitor("emulator.stats", {instance = 1})`, `bp_groups()` | - |

`run.state`'s `speed` (topic, readout, `GET /api/v1/surfaces/readouts`) is the host setting (1..16) everywhere; the
composed clock multiplier with the machine's own turbo is `emulator.stats` `cpu.multiplier`.

### 18. Media Signatures

Signatures that recognise a title after a re-pack (TAP ↔ TZX, TRD ↔ SCL ↔ FDI ↔ UDI ↔ TD0), a rename or a save:
`core/swsignature` (`unrealng::swsignature`, option `ENABLE_SWSIGNATURE`), through `SignatureControl` on every plane.
Design: [Steam Deck input-and-profiles.md §4](../../../inprogress/2026-10-08-steamdeck-client/input-and-profiles.md#4-signatures);
the game profiles they choose: §15 `controllers match`
([mapping-and-profiles.md §6.1](../../../inprogress/2026-10-17-controller-manager/mapping-and-profiles.md#61-order-dt-2-d7));
measured by [POC 034](../../../../tools/poc/034-media-signatures/README.md).

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `signature` | `<file> [--details] [--external]` | `signature`: `name`, `kind` (`tape`, `disk`, `snapshot`, `unknown`), `format`, `size`, `sha256`, `content` (`tape:sha256:` over the data payloads, `trdset:sha256:` over the TR-DOS entry hashes, `mem:sha256:` over the RAM pages; empty when the medium has none), `keys` (`file:sha256:<hex>` and the content signature: what a game profile's `match.signatures` holds), `file_set` (`n:` entry and `c:` / `d:` content tokens for `match.file_set`), `machine_hint` and `memory_pages` (snapshots), `warnings`; `--details` adds `blocks` / `files`, `--external` `sha1` and `md5` | ✅ Implemented |
| `signature media` | `[--details]` | The same for each medium in the machine's tape and floppy slots, from its source file: `media` [{`slot`, `source`, `dirty`, `signature` \| `error`}] | ✅ Implemented |
| `signature compare` | `<known> <candidate>` | `match`: `level` (`exact`, `content`, `fuzzy`: the catalog rule - every TR-DOS entry of the known title kept, at most one file with other data, at most max(2, n) entries added; Jaccard ≥ 0.8 and no code file missing for a set without entry tokens, `memory`: ≥ 90 % of ≥ 16 common RAM pages equal, `none`), `matches`, `score`, `reason` | ✅ Implemented |

Errors: `bad-request` (no path), `not-found` (404: no such file), `unavailable` (503: built without the library, or
`media` without a machine).

| Surface | File | Loaded media | Compare |
| :--- | :--- | :--- | :--- |
| CLI | `signature <file> [--details] [--external] [--json]` | `signature media` | `signature compare <known> <candidate>` |
| WebAPI | `GET /api/v1/signature?path=&details=&external=` | `GET /api/v1/emulator/{id}/signature?details=` | `GET /api/v1/signature/compare?path=&with=` |
| WebSocket | `{"op":"call","method":"GET","path":"/api/v1/signature?path=..."}` (every route is a call) | the same `call` | the same `call` |
| MCP | `signature_info` action `file` (`path`, `details`, `external`) | action `media` (`target`) | action `compare` (`path`, `with`) |
| Python | `emu.signature(path, details=True)` | `emu.signature_media()` | `emu.signature_compare(path, candidate)` |
| Lua | not provided (Lua is P3) | | |

No topic: a signature changes only when a medium is inserted, which `media.slots` pushes already.

```
signature eyeache2.scl
# eyeache2.scl  disk scl, 41216 bytes
#   sha256   5d0c...
#   content  trdset:sha256:9b41...
#   file set c:0b8e... c:5a77... d:e019...
controllers match eyeache2.trd
# OK: user/game-9b41... (signature trdset:sha256:9b41...)
```

### 19. Jobs

The long verbs (an analysis build, a TTD dump or load, `probe-frames`, `memory-series`, a `find-last` or `reverse-continue` over a long window, ...) run as jobs with
`async=true`: the call answers the job's id at once (HTTP 202), the work runs on a registry worker, and any plane
reads it, long-polls for its end or cancels it (PLAN #122 S2). Without `async` the verbs answer as before. Module doc:
[jobs.md](./jobs.md) (states, lanes, retention, the long-poll, topics).

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `jobs [list]` | `[all\|this\|<instance>] [state=active\|finished\|all] [limit=N]` | The jobs, oldest first: id, kind, summary, state, progress, times (default: the selected instance's, the newest 50) | ✅ Implemented |
| `jobs status` | `<job> [result=false]` | One job: state, progress; when it ended its status, error, text and result | ✅ Implemented |
| `jobs wait` | `<job> [wait_ms] [result=false]` | Block up to `wait_ms` (default 30000, at most 60000) for its end, then as `status` with `ended` | ✅ Implemented |
| `jobs cancel` | `<job>` | A queued job ends cancelled; a running one is asked to stop (`probe-frames`, `memory-series`, `journal-build`, `find-last`, `reverse-continue`, `analysis build`); 409 when it cannot stop or ended | ✅ Implemented |
| `jobs start` | `<ttd\|analysis> <verb> [name=value ...]` | Run a long verb as a job: TTD `dump`, `load`, `probe-frames`, `memory-series`, `find-event`, `replay-check`, `export-clip`, `journal-build`, `branch-create`, `find-last`, `reverse-continue`; analysis `build`, `trace`, `experiment`, `cover` | ✅ Implemented |
| `<verb> async=true` | | The same through the verb itself (TTD routes, `analysis build\|trace\|experiment\|cover async=true`) | ✅ Implemented |

| Surface | Start | Wait | List, status, cancel |
| :--- | :--- | :--- | :--- |
| CLI | `jobs start ttd dump path=/tmp/a.ttd`, `analysis build async=true` | `jobs wait 12 60000` | `jobs`, `jobs status 12`, `jobs cancel 12` |
| WebAPI | `POST /api/v1/emulator/{id}/ttd/dump {"path", "async": true}`, `POST /api/v1/emulator/{id}/jobs {"domain", "verb", ...}` | `GET /api/v1/jobs/{job}?wait_ms=30000` (long-poll, no thread held) | `GET /api/v1/jobs`, `GET /api/v1/emulator/{id}/jobs`, `GET /api/v1/jobs/{job}`, `DELETE /api/v1/jobs/{job}` or `POST /api/v1/jobs/{job}/cancel` |
| WebSocket | the same routes as `call`s | the `call` of the long-poll (its `result` comes at the end) | `call`s; topics `jobs.progress`, `jobs.done` |
| MCP | `time_travel` / `analysis` with `async: true`; `jobs` action `start` | `jobs` action `wait` (`job`, `wait_ms`) | `jobs` actions `list`, `status`, `cancel` |
| Python | `emu.jobs('start', domain='ttd', verb='dump', path=...)`, `emu.analysis('build', **{'async': True})` | `emu.jobs('wait', job=12, wait_ms=60000)` | `emu.jobs('list')`, `emu.jobs('status', job=12)`, `emu.jobs('cancel', job=12)` |
| Lua | `emu.jobs('start', {domain='ttd', verb='dump', path=...})`, `emu.analysis('build', {async=true})` | `emu.jobs('wait', {job=12, wait_ms=60000})` | `emu.jobs('list')`, `emu.jobs('status', 12)`, `emu.jobs('cancel', 12)` |

Errors: `bad-request` (400: unknown action or option, `async` on a short verb, `wait_ms` over 60000), `not-found`
(404: no such job, or forgotten: 64 finished jobs are kept for 30 min), `conflict` (409: it ended already, cannot
stop, the queue is full), `unavailable` (503: the registry stops).

```
jobs start ttd dump path=/tmp/a.ttd
# Job 12 (ttd.dump: dump path=/tmp/a.ttd) queued on 0f3a.... Its end: GET /api/v1/jobs/12?wait_ms=30000 ...
jobs wait 12
# job 12 ttd.dump on 0f3a... (dump path=/tmp/a.ttd): done in 41 ms
# Session written to /tmp/a.ttd ...
```

## Future Capabilities

The following commands and interfaces are planned for future implementation. This section documents the roadmap for expanding the ECI to support more advanced debugging, analysis, and automation workflows.

### 1. Advanced Debugger Protocol Support

Standard debugging protocols to enable integration with professional development tools and IDEs.

#### 1.1 GDB Remote Serial Protocol (RSP)

**Status**: 🔮 Planned  
**Priority**: High  
**Target**: Q2 2026

**Description**: Implement GDB Remote Serial Protocol to allow standard GDB/LLDB clients and IDEs to attach to the emulator as if debugging a real Z80 target.

**Capabilities**:
- Full GDB protocol implementation (packets: `g`, `G`, `m`, `M`, `c`, `s`, `z`, `Z`, etc.)
- Z80 register mapping to GDB register format
- Memory read/write via GDB memory access packets
- Breakpoint/watchpoint management via GDB Z-packets
- Step/continue/interrupt control
- Thread/process simulation (single-threaded Z80 as process 1)

**Benefits**:
- Use GDB/LLDB command-line debuggers
- VS Code integration via GDB protocol
- CLion/IntelliJ IDEA Z80 debugging
- Scriptable via GDB Python API
- Leverage existing GDB ecosystem

**Implementation**:
- New transport: `AutomationGDB` listening on TCP port (default: 1234)
- Packet parser for GDB RSP protocol
- Z80 register serialization to GDB format
- Integration with existing `BreakpointManager`

**Example Usage**:
```bash
# Connect GDB to emulator
z80-elf-gdb
(gdb) target remote localhost:1234
(gdb) break *0x8000
(gdb) continue
(gdb) info registers
(gdb) x/16xb 0x4000
```

#### 1.2 Universal Debug Bridge (UDB)

**Status**: 🔮 Planned  
**Priority**: Medium  
**Target**: Q3 2026

**Description**: Custom high-performance binary protocol inspired by Android Debug Bridge (ADB) but tailored for retro computer emulation. Extends beyond GDB capabilities with streaming, profiling, and analysis features.

**Capabilities Beyond GDB**:
- **Streaming**: Continuous memory/register streaming for live visualization
- **Performance Profiling**: CPU hotspot analysis, instruction frequency counters
- **Trace Recording**: Record full execution trace to disk (100K+ instructions/sec)
- **Replay Debugging**: Load and replay execution traces for time-travel debugging
- **Scripting**: Embedded Lua/Python for breakpoint conditions and actions
- **Batch Operations**: Bulk memory read/write, atomic multi-command execution

**Protocol Features**:
- Binary protocol (no text parsing overhead)
- Multiplexed channels (commands + streaming data)
- Built-in compression for large data transfers
- Authentication and encryption (TLS optional)
- Version negotiation for forward compatibility

**Use Cases**:
- Deep reverse engineering of unknown software
- Performance analysis and optimization
- Automated testing with complex scenarios
- Cheat/trainer development
- Educational tools with live visualization

**Example Commands** (hypothetical):
```
udb profile start          # Begin CPU profiling
udb trace record out.trace # Record execution trace
udb stream memory 0x4000 0x1800  # Stream screen memory
udb breakpoint condition 0x8000 "a == 5"  # Conditional BP
udb script run analyze.py  # Run analysis script
```

### 2. Snapshot & State Management

Commands for saving, loading, and manipulating complete emulator state.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `snapshot save <file>` | `<filename>` | Save complete emulator state to file. Includes CPU registers, memory contents, peripheral states, and execution history. Supports standard formats (.z80, .sna, .szx) plus native extended format. | 🔮 Planned |
| `snapshot load <file>` | `<filename> [--switch\|--no-switch] [--commit <name>]` | Load a snapshot (.sna, .z80, .szx, .spg, .nex, .rzx; format from the extension and the header). A file for another machine: an SPG switches the model unless `--no-switch`; an SZX of another model or a Z80 / SNA the machine cannot hold (a 128K file on a 48K) only with `--switch`, refused otherwise with the machine it needs ([rule](#12-rzx-playback-and-recording) below the RZX table). Restoring breakpoints from a native format stays planned. | ✅ Implemented |
| `snapshot transfer` | `<id> [--check] [--no-keep-frame]` or `--model <name> [--ram <KB>] [--id <symbolic>] [--start\|--no-start]`; `--json` | Move this machine's running state into another instance, in memory, without a file (`MachineStateTransfer`): an existing one (`--check` only reports what would move, nothing changes) or a new one of a model (it gets the source's sound cards; started when the source runs). Same model and RAM = a full clone; another model = what it can express. The report lists every item `copied` / `dropped` / `refused` / `note`, the mode `clone` / `cross-model` and a summary; a refused transfer (the target cannot hold the state) changes nothing. The target's machine state coordinator is asked first. One verb on every plane (`StateTransferControl`): CLI `snapshot transfer`, Lua `transfer_state{}`, Python `unreal.transfer_state()`, MCP `emulator_manage` `transfer_state`, REST `POST /emulator/{id}/snapshot/transfer`, WebSocket `call` of that route, Qt Machine > Transfer State To ([automation.md](../../../features/automation.md#machine-state-transfer)). | ✅ Implemented (all planes) |
| `snapshot slot save <N>` | `<slot-number>` | Quick-save to numbered slot (1-10). Slots stored in emulator session directory. | 🔮 Planned |
| `snapshot slot load <N>` | `<slot-number>` | Quick-load from numbered slot. | 🔮 Planned |
| `snapshot slot list` | | List all saved slots with timestamps and annotations. | 🔮 Planned |
| `snapshot auto <on\|off>` | `on\|off [interval]` | Enable periodic auto-save (default: every 60 seconds). | 🔮 Planned |
| `history rewind <N>` | `<instructions>` | Reverse execution by N instructions (requires history buffer enabled). | 🔮 Planned |
| `history forward <N>` | `<instructions>` | Forward execution by N instructions (during rewind mode). | 🔮 Planned |
| `history save <file>` | `<filename>` | Export execution history to file for later replay. | 🔮 Planned |

**Implementation Notes**:
- **History Buffer**: Ring buffer storing last 1M instructions with CPU state deltas
- **Delta Compression**: Only store changed registers/memory for efficiency
- **Rewind Mechanism**: Reconstruct state by applying deltas in reverse
- **Performance**: ~5-10% overhead when history enabled

### 3. Input Injection & Automation

Programmatic control of emulator input devices for automation and testing.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `key press <key>` | `<key-name>` | Press and hold a key. Key names: `a-z`, `0-9`, `space`, `enter`, `caps`, `symbol`, etc. (`key list`). Keys held together are joined with `+` (`w+o`) on every plane: CLI `key`, Lua / Python `key_press`, WebAPI and MCP `key`. | ✅ Implemented |
| `key release <key>` | `<key-name>` | Release a held key or chord (`w+o`). | ✅ Implemented |
| `key set <keys>` \| `key set none` | `<key1+key2>` or `<key1> <key2> ...`, or `none` | The complete held-key state in one call: exactly these keys are held, every other injected key is released (the keys of `key press`, of a chord and of a tap in progress; a pending tap / type sequence is dropped). A key that is already held stays down with no release in between. `none` (an empty list on the other planes) releases every injected key; the host's own keys are not touched (`key clear` resets the whole matrix). Every name is checked first: an unknown name is refused and nothing changes. Planes: CLI `key set`, WebAPI `POST /keyboard/set` `{"keys": ["w", "o"]}` (or `"w+o"`), MCP `type_input` `set` with `keys`, Lua `key_set({"w", "o"})`, Python `emu.key_set(["w", "o"])` (Lua / Python answer `true` / `false`). | ✅ Implemented |
| `key tap <key> [frames] [count] [gap_frames]` | `<key-name> [n] [n] [n]` | Press, hold for `frames` (default 2) and release a key or a chord (`caps+5`); `count` taps in a row, `gap_frames` after each release. | ✅ Implemented |
| `type <text>` | `<string>` | Automatically type a string of text. Handles shift/symbol modifiers automatically. Rate-limited to realistic typing speed. | 🔮 Planned |
| `key combo <key1> <key2> ...` | `<key-name> ...` | Tap several keys together, the keys as separate words (the same as `key tap key1+key2`). | ✅ Implemented |
| `key schedule <F:KEY[*H]> ...` | `<F:KEY[+KEY][*H]> ...` | Timed keys the frames that run next play (`run_frames`, `run_until`, `resume`): each item presses the key(s) F frames from the start of the schedule and holds them H frames (default 2), e.g. `10:p*20 40:o*30 80:caps+1`. One run then plays a whole input sequence instead of a press, a run and a release per key. Keys queued before go first; a press may wait a few frames for the ROM's key rules (a repeated key 5 frames released, two KSTATE slots). Gates wait for the machine instead of a frame number, checked at every frame end; the items after a gate count their frames from the frame end where it opened: `if(COND)` a frame-end condition ([the condition language](../../../features/conditional-breakpoints.md): `W(x)`, `PW(page, offset)`, registers, labels), `bp(ID)#N` N more hits of breakpoint ID (default 1; a counting one, `bp ADDR --count`, is "the PC got there the N-th time"), e.g. `if(PW(5,#100)==3) 0:space*4 30:enter` or `bp(3)#5 2:space`. A gate never met waits until the schedule is dropped (`release_all`, the end of `run_until`); a condition that fails at run time drops the rest. Items are checked first: a bad one is named and nothing is queued. Planes: CLI `key schedule`, WebAPI `POST /keyboard/schedule` `{"keys": "10:p*20, 40:o*30"}` (or an array of items), MCP `type_input` `schedule` with `keys`, Lua `key_schedule("10:p*20 40:o*30")`, Python `emu.key_schedule("10:p*20 40:o*30")` (Lua / Python answer `""` when queued, else what is wrong). `key release_all`, a reset asked for on any plane or in the GUI (not a machine's own, such as the ATM3's reset key combo) and a snapshot load drop a queued schedule (the `release_all` answer says so: CLI text, WebAPI `sequence_dropped`, MCP text, Lua / Python `true`); `run_until` takes the items as `keys` and plays them in the same call. | ✅ Implemented |
| `joystick <action>` | `up\|down\|left\|right\|fire` | Simulate joystick input (Kempston, Sinclair, Cursor). | 🔮 Planned |

**Mouse:** implemented — see [§11 Mouse Input Injection](#11-mouse-input-injection). (The old
planned row `mouse move <x> <y>` implied an absolute cursor position; the implemented command
is relative, for the reasons given in §11.)

**Use Cases**:
- Automated game testing
- BASIC program entry without manual typing
- Game trainer/cheat input injection
- TAS (Tool-Assisted Speedrun) creation
- Accessibility automation

**Example Automation**:
```bash
# Automatically load and run a BASIC program
type 'LOAD "MYGAME"'
key tap enter
pause 5000  # Wait for load
type 'RUN'
key tap enter
```

### 4. Media & Tape/Disk Operations

Enhanced control over peripheral media devices.

**`media` — every slot (floppy drives, SD card, ...)** — the same verbs, slot names, options and
errors as the WebAPI, MCP, Lua and Python ([docs/features/media.md](../../../features/media.md)):

| Command | Description |
| :--- | :--- |
| `media list` | every slot and the detached media |
| `media info <slot>` | one slot (`fdd.b`, `B`, `b:`, `sd`, `floppy:1`, `tag:a+b`) |
| `media formats [--kind floppy]` | accepted formats |
| `media targets <path>` | where a file can go: what it is, the slots that take it (`*` = used without asking), or why nothing does |
| `media insert <slot\|auto> <path> [--access readonly\|session\|writethrough] [--fs fat16\|fat32] [--format audio-cd]` | a file or a folder; a folder of MP3 / FLAC / WAV files in a CD slot is an audio CD (`media info cd` lists its tracks) |
| `media swap <slot> <path> [--save\|--export <path>\|--discard]` | eject + insert |
| `media eject <slot> [--save\|--export <path>\|--discard]` | a dirty medium needs a disposition |
| `media save <slot> [path] [--compression ..]`, `media export <slot> <path> [--compression none\|default\|zlib,lzma,huff,flac,zstd] [--parent <base.chd>]`, `media discard <slot>` | keep or drop the writes; a `.chd` path writes a MAME CHD (hard disks, cards; `--parent` makes a delta CHD on a base image) |
| `media rescan <slot>`, `media create <slot> [--size bytes]`, `media protect <slot> --on true\|false` | |
| `media volumes <slot>`, `media files <slot> [dir] [--volume id] [--recursive]`, `media read <slot> <file> [--volume id] [--out path]`, `media write <slot> <file> --in host-file \| --data base64 [--start n] [--header=false] [--type t] [--param2 n] [--attributes RA]`, `media delete <slot> <file> [--recursive]`, `media rename <slot> <file> <to>`, `media mkdir <slot> <dir> [--parents]`, `media attrib <slot> <file> [+R-H \| RA] [--time t]`, `media label <slot> <name>` | the files of a floppy, hard disk or card, any file system: TR-DOS, +3DOS, iS-DOS / TASiS, ATM CP/M (read only), FAT12 / 16 / 32 (Sprinter DSS, NedoOS); volumes `trdos`, `plus3`, `isdos`, `cpm`, `fat`, `p1`..`p4`, `cpm-<cylinder>`, `isdos-<cylinder>`, `isdos-lba<sector>`; `write`, `delete`, `rename` on every one of them but ATM CP/M, a floppy, hard disk or card (directories made, moved and deleted with their contents on FAT and iS-DOS; attributes, times and labels ([disk-file-systems.md](../disk-file-systems.md)) |
| `--async`, `--json` | return at once; print the WebAPI body |

The `disk` commands below keep working for drive-letter scripts.

> [!NOTE]
> All tape transport, inspection and audio-bridge commands are **implemented** — see [§10. Tape Control Commands](#10-tape-control-commands).

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `disk insert <drive> <file> [autostart [48\|128]]` | `<A\|B\|C\|D> <filename> [autostart\|--autostart [48\|128]]` | Insert disk image (.trd, .scl, .fdi, .udi, .dsk, .td0, .mgt, .img). Optional trailing `autostart` (drive A only): quick-reset into TR-DOS and run the disk, same as the Qt UI's drag-and-drop autostart and the WebAPI's `"autostart": true` insert flag. An `.mgt` on an MGT card (+D: `48K-PLUSD`, `128K-PLUSD`; DISCiPLE: `48K-DISCIPLE`, `128K-DISCIPLE`) runs its plan instead (run, run+load, system-disk+load, mount; the steps go on after the answer, progress in `state fdc` -> `autostart`); the word after `autostart` is the BASIC of its reset: omitted = the machine's own (48 BASIC on a 48K, 128 BASIC on a 128K), `48` = 48 BASIC on any machine, `128` = 128 BASIC (refused on a 48K). Every plane: WebAPI / MCP `basic`, Python / Lua `basic` argument, action `media.open` param `basic`. See [.recipe/machines/plusd.md](../../../../.recipe/machines/plusd.md). | ✅ Implemented (`CLIProcessor::HandleDiskInsert`) |
| `disk eject <drive>` | `<A\|B\|C\|D>` | Eject disk from drive. | 🔮 Planned |
| `disk info <drive>` | `<A\|B\|C\|D>` | Show disk information (format, tracks, sectors, files). | 🔮 Planned |
| `disk catalog <drive>` | `<A\|B\|C\|D>` | List the files of the disk's first file system (TR-DOS, +3DOS, iS-DOS, ATM CP/M, MB-02, MDOS, FAT) through DiskFs; every volume and directory: `media files <drive>`. | ✅ Implemented |
| `disk protect <drive> <on\|off>` | `<A\|B\|C\|D> on\|off` | Toggle write protection. | 🔮 Planned |

### 5. Audio & Video Capture

Capture and export audio/video output for recording and analysis.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `screenshot <file>` | `<filename>` | Superseded by `capture screen [--area=full\|screen] [--format=png\|gif] <file>` (see 8.2): whole frame with border by default (352x288 on a Spectrum, 1024x768 for the FT812 picture), PNG. | ✅ Implemented as `capture screen` |
| `screenshot screen <file>` | `<filename>` | Superseded by `capture screen --area=screen <file>`: only the working picture (256x192 on a Spectrum, the graphics window on TS-Conf, the whole FT812 picture). | ✅ Implemented as `capture screen --area=screen` |
| `video record <file>` | `<filename>` | Start recording video to file (MP4, WebM, or AVI). Frame rate: 50 FPS (PAL) or 60 FPS (NTSC). | 🔮 Planned |
| `video stop` | | Stop video recording and finalize file. | 🔮 Planned |
| `audio record <file>` | `<filename>` | Start recording audio to WAV file. Captures beeper + AY output. | 🔮 Planned |
| `audio stop` | | Stop audio recording. | 🔮 Planned |
| `audio spectrum` | | Display real-time audio spectrum analyzer. | 🔮 Planned |

**Format Support**:
- **Images**: PNG, BMP, JPEG
- **Video**: MP4 (H.264), WebM (VP9), AVI (uncompressed)
- **Audio**: WAV (16-bit PCM), FLAC, MP3

### 6. Scripting & Automation Integration

Execute external scripts and dynamic expressions for advanced automation.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `script run <file>` | `<filename>` | Execute external Lua or Python script. Script has full access to emulator API. File extension determines interpreter (.lua or .py). | 🔮 Planned |
| `script eval <expr>` | `<expression>` | Evaluate single-line Lua/Python expression and return result. Useful for quick calculations or state queries. | 🔮 Planned |
| `script stop` | | Interrupt currently running script (useful for infinite loops). | 🔮 Planned |
| `watch add <expr>` | `<expression>` | Add a watch expression evaluated after each step. Example: `watch add "mem[0x5C6A]"` to monitor frame counter. | 🔮 Planned |
| `watch list` | | List all active watch expressions with current values. | 🔮 Planned |
| `watch remove <id>` | `<watch-id>` | Remove watch expression. | 🔮 Planned |

**Script Capabilities**:
- Full emulator control (all commands accessible as API)
- Register/memory read/write
- Breakpoint management with callbacks
- Event handling (frame rendered, breakpoint hit, etc.)
- Test automation and assertions
- Custom analysis and statistics

**Example Python Script**:
```python
# Find all CALLs in ROM
for addr in range(0x0000, 0x4000):
    opcode = emu.memory.read(addr)
    if opcode == 0xCD:  # CALL instruction
        target = emu.memory.read_word(addr + 1)
        print(f"CALL at 0x{addr:04X} to 0x{target:04X}")
```

### 7. Disassembly & Reverse Engineering

Enhanced code analysis and disassembly features. The core disassembler (`Z80Disassembler`) is fully implemented and exposed via all automation interfaces (WebAPI, Lua, Python, CLI).

**Implementation**: `core/src/debugger/disassembler/z80disasm.h/cpp`; the listing of every surface comes from the
virtual window `disassemblywindow.h` ([disassembly window](../debugger/disassembly-window.md)): rows forward, rows
above an address (`before`), the row start a drag snaps to (`snap`), anchors and data rows

Key decoding properties shared by all interfaces:
- **Signed displacements**: IX/IY indexed operands are rendered with the sign folded into the template (`(ix-#05)`), and the effective address (`IX+d`) is reported when runtime registers are available
- **Relative targets**: JR/DJNZ targets are computed as `instruction address + instruction length + signed 8-bit offset` (wrapping at 0x0000/0xFFFF)
- **Labels**: when a label exists for a jump/call/memory target, the mnemonic prints **both** the label and the address: `call TEST_ROUTINE (#8010)`; `ld (TEST_DATA (#8020)),hl` for absolute memory operands. 16-bit immediates (`ld hl,nn`) are not addresses by definition, but a label at exactly that value is shown too (`ld hl,TEST_DATA (#8020)`) - the operand keeps its immediate semantics (no `target`)
- **Indirect jumps**: `jp (hl)`/`jp (ix)`/`jp (iy)` targets are only resolved at runtime (static views omit the target)

#### 7.1 Disassembly Commands

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `disasm [addr] [count] [before]` | `[address] [lines] [rows above]` | Disassemble Z80 code starting at address (default: PC). Default count: 10 lines; `before` rows above the address first (a local backward sync). The memory markup's data ranges are `db` rows; an instruction running across a known instruction start is cut ([disassembly window](../debugger/disassembly-window.md)). Shows address, hex bytes, mnemonics, and operands. | ✅ Implemented |
| `disasm range <from> <to>` | `<start> <end>` | Disassemble address range. | 🔧 Ready to implement |
| `disasm function <addr>` | `[address]` | Disassemble entire function (until RET found). Default: function containing PC. | 🔮 Planned |
| `disasm page <type> <page> <offset> [count]` | `<ram\|rom> <page> <offset> [lines]` | Disassemble from physical memory page (bypasses paging). Useful for ROM banks not currently paged in. Example: `disasm page rom 2 0x0000 20` for TR-DOS ROM. | ✅ Implemented |

**Example Output**:
```
0x3683: CB 7F       bit 7,a
0x3685: 28 03       jr z,LOOP_EXIT (#368A)
0x3687: CD 00 10    call INIT_ROUTINE (#1000)
0x368A: C9          ret
```

**WebAPI Endpoints**:
```
GET /api/v1/emulator/{id}/disasm?address=0x3683&count=10
GET /api/v1/emulator/{id}/disasm/page?type=rom&page=2&offset=0&count=20
```

> [!NOTE]
> A range form (`?from=&to=`) is not implemented; use `address` + `count` instead.

**WebAPI Response** (field reference in [webapi-interface.md](./webapi-interface.md#disassembly-response)):
```json
{
  "address": 13955,
  "count": 4,
  "instructions": [
    {
      "address": 13955,
      "bytes": "CB7F",
      "mnemonic": "bit 7,a",
      "size": 2
    },
    {
      "address": 13957,
      "bytes": "2803",
      "mnemonic": "jr z,#368A",
      "size": 2,
      "target": 13962
    }
  ]
}
```

**Python Binding**:
```python
# Disassemble 10 instructions from PC
lines = emu.disasm()

# Disassemble from specific address
lines = emu.disasm(address=0x3683, count=20)

# Disassemble from physical ROM page (e.g., TR-DOS ROM at page 2)
lines = emu.disasm_page(type="rom", page=2, offset=0, count=20)

# Disassemble from physical RAM page
lines = emu.disasm_page(type="ram", page=5, offset=0x100, count=10)

# Returns list of dicts with: address/offset, bytes, mnemonic, size,
# label, target/targetLabel (branches), displacement/effectiveAddress/effectiveAddressLabel (indexed ops)
```

**Lua Binding**:
```lua
-- Disassemble from PC
local lines = emu:disasm()
local lines = emu:disasm(0x3683, 10)  -- address, count

-- Disassemble from physical page (bypasses Z80 paging)
local lines = disasm_page("rom", 2, 0, 20)  -- type, page, offset, count
local lines = disasm_page("ram", 5, 0x100, 10)

-- Each entry: {address/offset, bytes, mnemonic, size, label,
--              target/targetLabel (branches), displacement/effectiveAddress/effectiveAddressLabel (indexed ops)}
```

**CLI Commands**:
```
disasm [address] [count] [before] - Disassemble from address (default: PC), [before] rows above it first
disasm_page <ram|rom> <page> [offset] [count] - Disassemble from physical page
u [address] [count]            - Alias for disasm

# Examples:
disasm 0x3683 20
disasm_page rom 2 0 20         # TR-DOS ROM
disasm_page ram 5 0x100 10     # RAM page 5
```

#### 7.2 Symbol Management

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `symbol load <file>` | `<filename>` | Load symbol file (.map, .sym, .labels). Enables symbolic names in disassembly and breakpoints. | 🔮 Planned |
| `symbol list [filter]` | `[pattern]` | List loaded symbols, optionally filtered by pattern. | 🔮 Planned |
| `symbol find <name>` | `<symbol-name>` | Find address of symbol by name. | 🔮 Planned |
| `label set <addr> <name>` | `<address> <label>` | Manually set label at address. | 🔮 Planned |
| `comment set <addr> <text>` | `<address> <comment>` | Add comment annotation at address. | 🔮 Planned |

#### 7.3 Assembler Commands

Assemble Z80 source text in place — the counterpart of `disasm`, built on
`Z80TextAssembler`. Useful for patching code at runtime and for testing
small routines without a toolchain.

| Command | Aliases | Arguments | Description | Status |
| :--- | :--- | :--- | :--- | :--- |
| `assemble <addr> <code>` | `asm` | `<address> <source> [--write]` | Assemble Z80 source text at `<address>` (accepts `0x`/`$`/decimal). Prints the per-line listing (address, label, source, emitted bytes) and the collected `EQU` symbols. `--write` additionally writes the emitted bytes into emulator RAM. | ✅ Implemented |

Assembly errors report the offending source line and message; nothing is
written on failure.

#### 7.4 Source Listing Commands

Source-level debugging driven by sjasmplus debug info: the listing (`--lst`) and the SLD (`--sld`). Either file loads
alone; the other one of the same build beside it is read too and merged (unreal-asm `unrealasm::debuginfo`): the SLD
gives each line's device page, columns and the macro line that defined an instruction, the listing its bytes and
text. A lookup is page-aware: the line of the byte in the page mapped at the address now. Each line is checked
against memory: `stale` when the bytes there are not the build's (another build, not loaded yet, overwritten).
Built on `ListingParser`; every plane goes through `SourceControl` (`core/src/debugger/listing/sourcecontrol.h`): one
body, one refusal (nothing loaded: `Conflict` "No listing loaded", no line there: `NotFound`, a bad file:
`BadRequest`). Stepping is `RunControl`'s (**Runs to a place** in §7).

| Verb | CLI | WebAPI | MCP `manage_symbols` | Python / Lua |
| :--- | :--- | :--- | :--- | :--- |
| load | `listing load <file>` | `POST /listing/load` `{path}` | `load_listing` (`path`) | `listing_load(path)` |
| status | `listing status` (`info`) | `GET /listing/status` | `listing_status` | `listing_status()` |
| source line at | `listing source_at [addr]` | `GET /listing/source_at?address=&context=` | `source_at` (`address`, `context`) | `listing_source_at(addr?, context?)` |

A line: `line`, `file`, `has_code`, `address`, `address_end`, `size`, `page` (-1 without one), `source`, `column`,
`column_end`, `macro_file`, `macro_line`, `data`, `check` (`matching`, `differing`, `unmapped`, `unchecked`),
`stale`. Load and status add `path`, `files`, `sld`, `listing`, `device` (`page_size`, `page_count`), the counts,
`main_file`, `keywords` (the SLD's comment keywords) and `check` (bytes matching, differing, unmapped, unchecked);
load adds the labels published.

The debuggers show it: the Qt disassembler's source column (Debug > Metadata > Source Lines, the GUI plane's
`metadata.set` `source`) and eCat's listing (`--debug-info`): `file:line` and the text where a source line starts,
a stale row marked; the tooltip shows the source line highlighted amid four lines before and after it, its page, the
macro line and why a row is stale (`core/src/debugger/listing/sourcetip.h`, one builder for both).

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `listing load <file>` | `<path>` | Load an sjasmplus `.lst` or `.sld` (its pair beside it too). Prints the files, the device's pages, the counts and the byte check. | ✅ Implemented |
| `listing clear` | | Unload the current listing. | ✅ Implemented |
| `listing status` | | What is loaded and the build's bytes against memory (alias: `listing info`). | ✅ Implemented |
| `listing source_at <addr>` | `<address>` | Show the source line of the byte at `<address>` in the page mapped there: column, page, macro line, `STALE` (alias: `listing source`). | ✅ Implemented |
| `listing step_line` | | Run until the source line under PC changes (source-level step; ~2 s budget). | ✅ Implemented |
| `listing run_to_line <N>` | `<line>` | Run until PC reaches the first code byte of line N at/after the given number (~10 s budget). | ✅ Implemented |

### 8. Content Analyzers & Extractors

Intelligent analysis and extraction of various content types from memory or files. These analyzers help with reverse engineering, archiving, and understanding software structure.

#### 8.1 BASIC Program Extractor

**Status**: ✅ Implemented  
**Implementation**: `core/src/debugger/analyzers/basic-lang/basicextractor.h/cpp`, `core/src/debugger/analyzers/basic-lang/basicencoder.h/cpp`

Extract and detokenize ZX Spectrum BASIC programs from memory or files. Inject commands and programs into BASIC editor.

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `basic extract` | | | Extract BASIC program from current memory (using PROG/VARS system variables). Returns detokenized BASIC listing. | ✅ Implemented |
| `basic extract <addr> <len>` | | `<address> <length>` | Extract BASIC program from specific memory region. | 🔮 Planned |
| `basic inject <command>` | | `<basic-cmd>` | Inject command into BASIC edit buffer WITHOUT executing. Uses `BasicEncoder::injectCommand()`. Works for 48K (E_LINE) and 128K (SLEB) BASIC modes. Returns error if TR-DOS active or not in editor. | ✅ Implemented |
| `basic run [<command>]` | | `[<basic-cmd>]` | Inject command into edit buffer AND execute via ENTER. Uses `BasicEncoder::runCommand()`. Default command is "RUN" if not specified. Handles 128K menu navigation. | ✅ Implemented |
| `basic program <code>` | | `<basic-code>` | Load multi-line BASIC program into PROG area. Uses `BasicEncoder::loadProgram()`. Program must have line numbers (e.g., `"10 PRINT 1\n20 GOTO 10"`). | ✅ Implemented |
| `basic list` | | | Display currently loaded BASIC program from memory (detokenized). | ✅ Implemented |
| `basic clear` | | | Clear current BASIC program from memory (NEW command). | ✅ Implemented |
| `basic state` | | | Get current BASIC environment state (48K/128K mode, TR-DOS active, menu vs editor). | ✅ Implemented |

**BASIC Injection Workflow Examples**:

```bash
# Method 1: Inject command and execute immediately
basic run PRINT 1+1
basic run LIST

# Method 2: Inject without executing (appears in editor)
basic inject PRINT "Hello"
# (command appears in edit buffer, press ENTER manually to execute)

# Method 3: Inject complete program
basic inject "10 PRINT \"Hello, World!\"\n20 STOP"
basic run

# Method 4: Load from file
basic load /tmp/test.bas
basic run

# Check current state
basic state
# => state: basic48k, in_editor: true, ready_for_commands: true

# Check what's loaded
basic list
```

**Implementation Notes**:
- **`basic inject`**: Uses `BasicEncoder::injectCommand()` to tokenize and write to edit buffer. Does NOT execute.
  - 48K BASIC: Writes to E_LINE buffer at `$5C59` system variable
  - 128K BASIC: Writes to SLEB buffer at `$EC16` in RAM bank 7
  - Returns structured `InjectionResult` with success flag, detected state, and message
- **`basic run`**: Uses `BasicEncoder::runCommand()` which combines `injectCommand()` + `injectEnter()`. Executes immediately.
- **State Detection**: Uses `BasicEncoder::detectState()` with three-tier detection:
  - Tier 1: TR-DOS ROM hardware page check
  - Tier 2: Stack context analysis (detects SOS calls from DOS)
  - Tier 3: System variable initialization check


**Features**:
- Detokenizes all Spectrum 48K/128K BASIC tokens (0xA3-0xFF)
- Handles numeric constants (integral and floating-point formats)
- Extracts directly from memory using system variables
- Supports malformed programs (e.g., invalid line lengths)
- Line-by-line parsing with proper formatting

**Use Cases**:
- Archive BASIC programs from tape/disk images
- Analyze game loaders and protection routines
- Convert tokenized BASIC to editable text
- Study programming techniques in commercial software

#### 8.2 Capture Commands (OCR, Screen, ROM Text)

**Status**: 🚧 In Progress  
**Implementation**: `core/src/debugger/analyzers/rom-print/screenocr.h/cpp`, `core/automation/cli/src/commands/cli-processor-capture.cpp`

Capture and extract various output data from the emulator: screen text via OCR, screen bitmaps, ROM print output.

| Command | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- |
| `capture ocr` | | OCR text from screen using ROM font bitmap matching. Returns 24 lines × 32 characters. | ✅ Implemented |
| `capture romtext` | | Start/show captured ROM print output (uses ROMPrintDetector). | 🔮 Planned |
| `capture screen` | `[--area=full\|screen] [--format=png\|gif] [--source=presented\|live\|window] [file]` | Screenshot of the session's emulator: the whole frame with its border by default, `--area=screen` the working picture; PNG by default; the presented frame by default, `--source=live` the frame as drawn now, `--source=window` the picture as the unreal-qt window draws it (GUI only). Prints the geometry and a data URI, or saves to `file`. Legacy spellings `-png`, `-gif`, `png`, `gif`, `full`, `screen` still work. An unknown word is an error. | ✅ Implemented |
| `capture framebuffer` | `<file> [rgba\|index]` | Raw pixels of the same presented frame (RGBA, or the Sprinter's u16 pens with `index`). | ✅ Implemented |

`source=presented` (default) is the finished frame the window shows, a couple of frames behind the machine. `source=live` is the frame as drawn right now, with no present delay and no ZX DLSS processing: on a running machine the emulation thread copies it at the end of its next frame (an answer within one frame time; 409 `no-frame` if none comes within 1 s), on a paused one it is read directly and the answer says where the beam stopped (`frame.beam.line`, `frame.beam.tstate`) and whether the frame is half drawn (`frame.partial`: the beam is inside a frame drawn per T-state, so the lines it has not reached are still the previous frame's). The master of a ZX-Poly group shows the group's composed display frame (2x, `frame.source: composed`, the working picture 512x384); a slave keeps its own frame.

A screenshot is one frame snapshot: the pixels and the frame's own geometry, taken together from the presented frame (the tear-free frame the window shows, a couple of frames behind the machine; more with ZX DLSS). `area=screen` cuts the frame geometry's screen window: the paper of a Spectrum, the graphics window of a TS-Conf (from V_CONFIG), the whole picture of an FT812 card, and on a hires mode the whole frame when the picture fills it. The old per-page (`5` / `7` / `shadow`) capture was never implemented and is not planned: the picture is what the monitor shows. Design: [`docs/inprogress/2026-10-03-screenshotter/design.md`](../../../inprogress/2026-10-03-screenshotter/design.md).

**OCR Implementation Details**:
- Uses `ZXSpectrum::FONT_BITMAP[96][8]` from ROM for character matching
- Handles ZX Spectrum interleaved screen layout (3 "thirds")
- Returns '?' for unrecognized patterns, ' ' for empty cells
- Tested at all 768 screen positions (32×24) and all 96 font characters

**WebAPI Response Format** (for `GET /capture/screen`, here `area=full` on a Pentagon):
```json
{
  "status": "success",
  "format": "png",
  "area": "full",
  "source": "presented",
  "width": 352,
  "height": 288,
  "size": 12345,
  "crop":          { "x": 0,  "y": 0,  "width": 352, "height": 288 },
  "screen_window": { "x": 48, "y": 48, "width": 256, "height": 192 },
  "frame": { "width": 352, "height": 288, "mode": "Pentagon128K", "source": "native", "frame_number": 4711 },
  "data": "base64encodeddata..."
}
```
`crop` is the returned image's rectangle inside the frame, `screen_window` the working picture inside the frame, `frame.source` is `native` (the machine's own frame), `external` (a video card's picture: the FT812) or `composed` (a ZX-Poly group's display frame). With `path=` the image is written on the server and `saved: true, file` replace `data`.

**Errors** (JSON `{error, message, kind}`): 400 `bad-parameter` for an unknown `area`, `mode` or `format` (the message lists the allowed words) or an `area` and `mode` that disagree; 404 `not-found`; 409 `no-frame` when the emulator has not presented a frame yet; 500 `bad-geometry` (the screen window does not fit the frame, the message has both sizes), `encode-failed`, `io-failed`; 503 while the emulator shuts down.

#### 8.3 Music Detector & Ripper

**Status**: 🔮 Planned (Q2-Q3 2026)

Detect music players, identify formats, and extract music data (RIP).

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `music detect` | | Scan memory for known music player signatures (AY, Beeper engines). | 🔮 Planned |
| `music identify` | | Identify music format: AY (Vortex, PT3, ASC), Beeper (Special FX, Phaser1). | 🔮 Planned |
| `music extract <addr>` | `<address>` | Extract music data starting at address. Auto-detects format. | 🔮 Planned |
| `music rip <file>` | `<filename>` | Rip music to standard format (.pt3, .ay, .sna with player). | 🔮 Planned |
| `music info` | | Display music metadata (title, author, format details). | 🔮 Planned |

**Supported Formats**:
- **AY Players**: Vortex Tracker II, ProTracker 3, ASC Sound Master
- **Beeper Engines**: Special FX, Phaser1, Octode, 1-bit engines
- **Sample Players**: SpecialFX, Covox, MegaBlaster
- **Custom**: Game-specific music routines

**Detection Methods**:
- Signature scanning (known player code patterns)
- Heuristic analysis (interrupt handlers, port writes)
- Frequency analysis (audio output patterns)
- Structure recognition (pattern tables, note data)

#### 8.3 Sprite Ripper

**Status**: 🔮 Planned (Q3 2026)

Extract graphics sprites from memory.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `sprite scan <addr> <len>` | `<address> <length>` | Scan memory region for sprite data. | 🔮 Planned |
| `sprite extract <addr> <w> <h>` | `<address> <width> <height>` | Extract sprite at address with dimensions. | 🔮 Planned |
| `sprite save <file>` | `<filename>` | Save extracted sprites to image file (PNG, GIF). | 🔮 Planned |
| `sprite sheet <file>` | `<filename>` | Save all sprites as sprite sheet. | 🔮 Planned |
| `sprite detect format` | | Detect sprite format: standard, mask, multi-color. | 🔮 Planned |

**Detection Capabilities**:
- Standard 8x8, 16x16, 32x32 sprites
- Masked sprites (AND/OR masks)
- Multi-color sprites
- Attributed sprites (color-per-char)
- Compiled sprites
- RLE/packed sprites

#### 8.4 Self-Modifying Code Detector

**Status**: 🔮 Planned (Q3 2026)

Detect and analyze self-modifying code - code that modifies its own instructions during execution, then loops back to execute the newly modified code.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `smc detect` | | Scan for self-modifying code (writes to recently executed code). | 🔮 Planned |
| `smc watch <addr> <len>` | `<address> <length>` | Monitor code region for self-modifications during execution. | 🔮 Planned |
| `smc trace` | | Record all code modifications with execution context. | 🔮 Planned |
| `smc analyze` | | Analyze self-modification patterns and generate report. | 🔮 Planned |

**Analysis Features**:
- Detects writes to recently executed code regions
- Identifies code that modifies itself then re-executes modified parts
- Tracks modification-execution cycles and patterns
- Logs modification sequences with timing information
- Generates before/after disassembly comparisons

**Use Cases**:
- **Demo Effects**: Understand optimized raster effects and display tricks
- **Protection Schemes**: Analyze decryption and obfuscation techniques
- **Packers/Crunchers**: Study unpacking and decompression routines
- **Code Optimization**: Learn advanced Z80 programming techniques

#### 8.5 Compressor/Packer Detector

**Status**: 🔮 Planned (Q2-Q3 2026)

Detect and unpack compressed/protected software.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `pack detect` | | Detect known compression/protection: Turbo, RCS, Hrust, etc. | 🔮 Planned |
| `pack identify` | | Identify packer version and parameters. | 🔮 Planned |
| `pack unpack <addr>` | `<address>` | Unpack compressed data at address. | 🔮 Planned |
| `pack trace` | | Trace unpacking process (breakpoint on unpack completion). | 🔮 Planned |
| `pack save <file>` | `<filename>` | Save unpacked data to file. | 🔮 Planned |

**Supported Packers/Protectors**:
- **Compressors**: Turbo, Hrust 1.x/2.x, RCS, ASC, CharPres
- **Protectors**: Speedlock, Alkatraz, Bleepload, Microsphere
- **Crunchers**: Exomizer, ZX7, MegaLZ, MS-Pack
- **Encryptors**: XOR variants, custom encryption schemes

**Detection Methods**:
- Signature scanning (known depacker code)
- Entropy analysis
- Code pattern recognition
- Loader behavior analysis

#### 8.6 Tape Loader Detector

**Status**: 🔮 Planned (Q3 2026)

Detect and analyze non-standard tape loading routines. Tape loaders use audio signal processing to load data from cassette tapes.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `tape loader detect` | | Detect custom tape loaders in current code. | 🔮 Planned |
| `tape loader identify` | | Identify loader type: turbo, custom sync, headerless. | 🔮 Planned |
| `tape loader params` | | Extract loader parameters (timing, pilot tone, sync patterns). | 🔮 Planned |
| `tape loader trace` | | Trace tape loader execution and audio I/O operations. | 🔮 Planned |

**Loader Types Detected**:
- **Standard ROM Loader**: Built-in Spectrum ROM tape routines (0x056B, 0x04C2)
- **Turbo Loaders**: Faster custom loaders (various speeds: 1500-3000 baud)
- **Custom Sync Patterns**: Non-standard pilot tones and sync sequences
- **Headerless Loaders**: No header block, direct data loading
- **Multi-Stage Loaders**: Chained loading with multiple custom routines
- **Protection Schemes**: Anti-copy tape tricks, timing-based protection

**Audio Analysis Features**:
- Pilot tone duration and frequency detection
- Sync pattern recognition
- Bit timing analysis (0 and 1 pulse lengths)
- Baud rate calculation
- Custom border effects during loading

**Use Cases**:
- Understand commercial game loaders
- Archive protected software
- Document loading algorithms
- Optimize tape image conversion

#### 8.7 Disk System Detector

**Status**: 🔮 Planned (Q3 2026)

Detect and analyze disk operating systems and custom disk routines. Context-aware detection based on emulated disk interface(s).

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `disk system detect` | | Detect which disk operating system is in use. | 🔮 Planned |
| `disk system identify` | | Identify DOS type and version (TR-DOS, +3DOS, ESXDOS, etc.). | 🔮 Planned |
| `disk loader detect` | | Detect custom disk loading routines. | 🔮 Planned |
| `disk loader params` | | Extract loader parameters (FDC commands, sector access patterns). | 🔮 Planned |
| `disk loader trace` | | Trace disk I/O operations and FDC command sequences. | 🔮 Planned |

**Supported Disk Interfaces**:

**Classic External Interfaces**:
- **Beta Disk Interface (1984/1985)**: TR-DOS operating system, standard in Eastern Europe/Russia. Uses WD1793 FDC, single/double density 3.5"/5.25" drives.
- **Beta 128 (1987)**: Updated for ZX Spectrum 128 with adjusted memory paging.
- **DISCiPLE & +D (MGT, 1987-1988)**: Popular in UK, Shugart standard drives, snapshot feature, G+DOS operating system.
- **MB02+ (Late 1990s)**: Advanced interface, HD 1.8MB support, Z80DMA controller for high-speed transfers.

**Integrated Interface**:
- **+3DOS (ZX Spectrum +3, 1987)**: Built-in 3-inch disk drive, CP/M compatible, Amstrad-era standard.

**Modern Interfaces**:
- **ESXDOS** ([esxdos.org](https://www.esxdos.org)): For DivIDE/DivMMC interfaces, FAT16/FAT32 support, virtual disk, .TRD emulation, TAP file support.
- **ZX-Next DOS**: For ZX Spectrum Next, modern SD card support.
- **NEMO IDE**: HDD/CompactFlash interface with IDE protocol.
- **DivIDE/DivMMC**: IDE and SD/MMC card interfaces.

**Operating Systems Detected**:
- **TR-DOS**: Beta Disk standard (multiple versions: 4.xx, 5.xx, 6.xx)
- **iS-DOS**: RAM-resident DOS (Iskra Soft, 1990-1991, Saint Petersburg), supports FDD/HDD/CD-ROM
- **+3DOS**: Spectrum +3 built-in DOS
- **G+DOS**: DISCiPLE/+D operating system
- **ESXDOS**: Modern FAT filesystem DOS
- **CP/M**: CP/M 2.2 and Plus variants
- **Custom DOS**: Game-specific or commercial DOS variants

**Detection Methods**:
- ROM signature scanning (known DOS entry points)
- System variable analysis (DOS workspace locations)
- FDC command pattern recognition
- Filesystem structure detection (boot sector, FAT, directory structure)
- I/O port access patterns (specific to interface type)

**FDC Analysis Features**:
- WD1793/WD1773 command sequence analysis
- Sector read/write patterns
- Track seek optimization detection
- Multi-sector operations
- DMA transfer detection (MB02+)
- Copy protection schemes:
  - Weak bits (intentional read errors)
  - Fuzzy bits (variable data on reads)
  - Protection tracks (non-standard formats)
  - Bad sector maps
  - Custom sector sizes

**Context-Aware Operation**:
The disk detector operates based on the currently emulated interface(s):

```bash
# Example: Detect DOS on Beta Disk system
> disk system detect
Detected: TR-DOS 5.03
Interface: Beta Disk (WD1793)
Tracks: 80, Sides: 2, Sectors/Track: 16
Format: 720KB (TR-DOS standard)

# Example: Detect on +3
> disk system detect
Detected: +3DOS 1.0
Interface: Amstrad +3 (µPD765A)
Format: 3-inch disk, 180KB per side

# Example: Detect ESXDOS
> disk system detect
Detected: ESXDOS 0.8.9
Interface: DivMMC (SD Card)
Filesystem: FAT32
Virtual Disks: 2x .TRD mounted
```

**Use Cases**:
- Identify which DOS is running
- Analyze commercial disk protection
- Understand FDC access patterns
- Document disk format structures
- Debug custom loaders
- Convert between disk formats

#### 8.8 Graphics Effects Detector

**Status**: 🔮 Planned (Q4 2026)

Detect advanced graphics techniques.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `gfx detect` | | Detect special graphics effects in use. | 🔮 Planned |
| `gfx identify` | | Identify effect type: multicolor, gigascreen, hardware scroll. | 🔮 Planned |
| `gfx parameters` | | Extract effect parameters (frame timing, color patterns). | 🔮 Planned |

**Effects Detected**:
- **Multi-color**: Attribute flashing techniques, color cycling
- **Gigascreen**: Interlaced frame techniques
- **Hardware Scrolling**: ULA tricks, border manipulation
- **Raster Effects**: Split-screen, raster bars, parallax
- **3D Graphics**: Polygon renderers, raycasting engines

#### 8.9 Analyzer Framework

**Common Features**:
- **Batch Analysis**: Run multiple analyzers simultaneously
- **Confidence Scoring**: Rate detection accuracy (0-100%)
- **Report Generation**: JSON, XML, or text reports
- **Pattern Database**: User-extensible signature database
- **Python/Lua API**: Create custom analyzers in scripts

### Analyzer Control Interface (Capture Sessions)

The analyzer framework supports **Capture Sessions** to isolate analysis data.

| Command | Arguments | Description |
|:---|:---|:---|
| `analyzer activate` | `id` | **Start Session**: Create new session and start capturing. Clears previous data for this analyzer. |
| `analyzer deactivate` | `id` | **End Session**: Stop capturing and close/archive the session. Data remains available until next activation. |
| `analyzer pause` | `id` | **Pause Capture**: Suspend event capture but keep session open. Low overhead mode. |
| `analyzer resume` | `id` | **Resume Capture**: Resume capturing events into the current active session. |
| `analyzer status` | `id` | Get session state (IDLE, ACTIVE, PAUSED) and event counts. |

#### Data Access (Active Session)

| Command | Arguments | Description |
|:---|:---|:---|
| `analyzer events` | `id` | Get **Semantic Events** (high-level patterns) from active session. |
| `analyzer raw fdc` | `id` | Get **Raw FDC Events** (register/port snapshots) from active session. |
| `analyzer raw breakpoints` | `id` | Get **Raw Breakpoint Events** (CPU/Stack snapshots) from active session. |
| `analyzer export` | `id`, `path` | Export full session data to JSON file. |

**Example Usage**:
```bash
# Start analysis
analyzer activate trdos

# Perform disk operations...

# Pause to inspect without noise
analyzer pause trdos

# Get captured data
analyzer events trdos --limit 50
analyzer raw fdc trdos

# Finish
analyzer deactivate trdos
```

### 9. LLM Integration Interfaces (MCP/A2A)

**Status**: 🔮 Planned (Q3-Q4 2026)

Model Context Protocol (MCP) and Agent-to-Agent (A2A) interfaces enable Large Language Models and AI agents to interact with the emulator programmatically for automated analysis, testing, and content generation.

#### 9.1 Model Context Protocol (MCP)

**Overview**: MCP provides a standardized way for LLMs to access emulator context, state, and capabilities as part of their reasoning process.

**Use Cases**:
- **Automated Testing**: LLM generates test cases and validates behavior
- **Code Analysis**: AI analyzes assembly code and suggests optimizations
- **Documentation**: Auto-generate documentation from code behavior
- **Debugging**: AI-assisted debugging with natural language queries
- **Retro Game AI**: Train agents to play and master classic games

#### 9.2 MCP Commands

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `mcp enable` | | Enable MCP interface on specified port/endpoint. | 🔮 Planned |
| `mcp query <prompt>` | `<natural-language>` | Send natural language query to configured LLM about emulator state. | 🔮 Planned |
| `mcp context set <type>` | `<full\|minimal\|custom>` | Configure context detail level sent to LLM. | 🔮 Planned |
| `mcp analyze <target>` | `<code\|memory\|behavior>` | Request LLM analysis of specific emulator aspect. | 🔮 Planned |
| `mcp suggest` | | Get AI suggestions for current debugging context. | 🔮 Planned |

#### 9.3 Agent-to-Agent (A2A) Protocol

**Overview**: A2A enables autonomous agents to control the emulator and coordinate complex multi-step tasks.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `a2a register <agent>` | `<agent-id>` | Register an AI agent with the emulator. | 🔮 Planned |
| `a2a task assign <task>` | `<task-definition>` | Assign task to agent (e.g., "find all CALLs to ROM"). | 🔮 Planned |
| `a2a task status` | | Query task progress and results. | 🔮 Planned |
| `a2a collaborate <agents>` | `<agent-list>` | Enable multi-agent collaboration on complex tasks. | 🔮 Planned |
| `a2a unregister <agent>` | `<agent-id>` | Unregister agent and cleanup resources. | 🔮 Planned |

#### 9.4 MCP Context Types

**Full Context** (for deep analysis):
```json
{
  "emulator_state": {
    "cpu": { "registers": {...}, "pc": "0x8000", "flags": {...} },
    "memory": { "prog_start": "0x5C53", "vars_start": "0x5C4B" },
    "devices": { "tape": "playing", "disk": "idle" },
    "breakpoints": [...],
    "call_stack": [...]
  },
  "code_context": {
    "current_instruction": "LD A, (HL)",
    "disassembly": [...],
    "symbols": {...}
  },
  "analysis": {
    "basic_program": "10 PRINT \"Hello\"\n20 GOTO 10",
    "detected_patterns": ["infinite loop", "basic program"]
  }
}
```

**Minimal Context** (for quick queries):
```json
{
  "pc": "0x8000",
  "af": "0x44C4",
  "instruction": "LD A, (HL)"
}
```

#### 9.5 Example LLM Workflows

**Automated Game Testing**:
```bash
# AI agent plays game and reports bugs
a2a register game-tester
a2a task assign "Play game for 5 minutes, find edge cases"
# Agent uses key injection, monitors crashes, logs anomalies
a2a task status
```

**Code Reverse Engineering**:
```bash
# LLM analyzes unknown routine
mcp query "What does the code at 0x8000 do?"
# Response: "This appears to be a sprite drawing routine..."

# Follow-up analysis
mcp analyze code --range 0x8000-0x8100
# Generates detailed analysis with pseudocode
```

**Natural Language Debugging**:
```bash
# Developer asks question in natural language
mcp query "Why is the screen flickering?"
# LLM analyzes interrupt timing, screen updates, identifies issue
# Response: "Interrupt handler at 0x0038 is taking 25000 T-states..."
```

**Content Generation**:
```bash
# AI generates test content
a2a task assign "Create BASIC program to test all graphics modes"
# Agent generates tokenized BASIC, loads it, validates output
```

#### 9.6 Integration Points

**Language Models**:
- OpenAI GPT-4/GPT-4o (API)
- Anthropic Claude (API)
- Local LLMs (Ollama, LM Studio)
- Specialized code models (CodeLlama, StarCoder)

**Agent Frameworks**:
- LangChain
- AutoGPT
- BabyAGI
- Custom agent implementations

**Protocols**:
- REST API endpoints (for stateless queries)
- WebSocket (for streaming context)
- gRPC (for high-performance agent communication)
- JSON-RPC (for structured commands)

#### 9.7 Safety & Sandboxing

**Resource Limits**:
- Query rate limiting
- Context size limits
- Agent execution timeouts
- Memory usage caps

**Permission Model**:
- Read-only mode (safe exploration)
- Read-write mode (testing, requires confirmation)
- Admin mode (full control, authentication required)

**Audit Logging**:
- All LLM queries logged
- Agent actions tracked
- Decision reasoning recorded
- Compliance with AI safety guidelines

#### 9.8 Implementation Architecture

```
┌─────────────────────────────────────────┐
│  LLM / AI Agent                         │
│  (GPT-4, Claude, Local Model)           │
└──────────────┬──────────────────────────┘
               │ MCP Protocol (JSON)
               ▼
┌─────────────────────────────────────────┐
│  MCP/A2A Interface Layer                │
│  • Context serialization                │
│  • Query processing                     │
│  • Response generation                  │
│  • Safety checks                        │
└──────────────┬──────────────────────────┘
               │
               ▼
┌─────────────────────────────────────────┐
│  Emulator Control Interface (ECI)       │
│  All standard commands available        │
└─────────────────────────────────────────┘
```

**Context Serialization**:
- Automatic state extraction
- Relevance filtering (only send what's needed)
- Compression (large contexts compressed)
- Caching (avoid redundant context generation)

**Query Processing**:
- Natural language → Command translation
- Intent recognition
- Parameter extraction
- Error handling with suggestions

**Response Generation**:
- Command results → Natural language
- Code formatting and syntax highlighting
- Visualization hints (for GUI clients)
- Confidence scores

#### 9.9 Example Use Cases

**Scenario 1: Automated Bug Finder**
```python
# Python agent using MCP
agent = A2A_Agent("bug-finder")
agent.task = "Find buffer overflows in this game"

# Agent methodology:
# 1. Analyze BASIC program structure
# 2. Set watchpoints on variables
# 3. Inject edge-case inputs
# 4. Monitor memory corruption
# 5. Generate bug report

results = agent.execute()
print(results.bugs_found)
```

**Scenario 2: Interactive Tutor**
```bash
# Student asks question
> mcp query "How do I implement PRINT in my BASIC interpreter?"

# LLM analyzes ROM PRINT routine, explains:
# - Token parsing
# - Character output via RST 10h
# - Screen positioning
# - Scroll handling
# - Provides working example code
```

**Scenario 3: Code Optimizer**
```bash
# AI suggests optimizations
> mcp analyze code --optimize --range 0x8000-0x8100

# LLM identifies:
# - Redundant loads: "LD A, (HL); LD A, (HL)" → optimize
# - Loop unrolling opportunities
# - Register allocation improvements
# - Generates optimized version with explanation
```

### 10. Performance & Profiling

Commands for analyzing emulator and emulated code performance.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `profile start` | | Begin CPU profiling. Tracks instruction frequency and execution time per address. | 🔮 Planned |
| `profile stop` | | Stop profiling and display results. | 🔮 Planned |
| `profile report [top]` | `[N]` | Show top N hottest code regions. Default: top 20. | 🔮 Planned |
| `profile export <file>` | `<filename>` | Export profiling data to CSV for external analysis. | 🔮 Planned |
| `benchmark` | | Run standard benchmark (e.g., empty loop timing) and report performance. | 🔮 Planned |
| `fps` | | Display current frames-per-second and frame time statistics. | 🔮 Planned |

### 11. Network & Multi-Emulator Operations

Experimental features for networked emulation and multi-instance orchestration.

| Command | Arguments | Description | Status |
| :--- | :--- | :--- | :--- |
| `link create <id1> <id2>` | `<emu1> <emu2>` | Create virtual link between two emulator instances (simulated serial or network connection). | 🔮 Planned |
| `link send <data>` | `<hex-data>` | Send data through established link. | 🔮 Planned |
| `sync all pause` | | Pause all emulator instances simultaneously. | 🔮 Planned |
| `sync all resume` | | Resume all emulator instances simultaneously. | 🔮 Planned |

---

## Implementation Priority

### Phase 1: Core Functionality (Q1-Q2 2026)
**Focus**: Essential debugging and state management
- ✅ **BASIC Extractor** - Already implemented
- **Emulator Instance Management** - `start`, `stop`, `list`, `status` commands with Message Center notifications
- Snapshot save/load
- Input injection (key press, type text)
- Screenshot capture
- Disassembly commands
- Symbol file loading

### Phase 2: Advanced Debugging (Q2-Q3 2026)
**Focus**: Professional tools and content analysis
- **GDB Remote Serial Protocol** - Industry-standard debugging
- **Music Detector & Ripper** - Extract and identify music
- **Compressor/Packer Detector** - Identify and unpack protection
- Enhanced tape/disk control
- Audio/video recording
- Script execution (Lua/Python command sequences)

### Phase 3: Intelligent Analysis (Q3 2026)
**Focus**: Automated content extraction and analysis
- **Sprite Ripper** - Extract graphics assets
- **Self-Modifying Code Detector** - Analyze dynamic code
- **Tape/Disk Loader Detector** - Identify custom loaders
- **Graphics Effects Detector** - Identify multicolor, gigascreen
- Performance profiling
- History rewind/replay

### Phase 4: AI Integration & Advanced Features (Q3-Q4 2026)
**Focus**: LLM integration and cutting-edge capabilities
- **Model Context Protocol (MCP)** - LLM integration
- **Agent-to-Agent (A2A) Protocol** - Autonomous agents
- **Universal Debug Bridge Protocol** - High-performance analysis
- Analyzer framework extensibility (Python/Lua custom analyzers)
- Multi-emulator networking
- Collaborative debugging features

### Implementation Notes

**Analyzer Framework**:
- Core analyzer infrastructure (Q2 2026)
- Plugin system for custom analyzers (Q3 2026)
- Machine learning-based detection (Q4 2026)

**MCP/A2A Interfaces**:
- Basic MCP query support (Q3 2026)
- Context serialization and optimization (Q3 2026)
- Agent registration and task management (Q4 2026)
- Multi-agent collaboration (Q4 2026+)

**Performance Targets**:
- Analyzers should process 48KB in <1 second
- MCP context generation <100ms
- Pattern database: 1000+ signatures by end of 2026

---

## See Also

### Interface Implementations
- **[CLI Interface](./cli-interface.md)** - TCP-based text protocol for interactive debugging
- **[WebAPI Interface](./webapi-interface.md)** - HTTP/REST API for web integration
- **[WebSocket Interface](./websocket-interface.md)** - One socket: REST routes as calls, pushed topics
- **[Python Bindings](./python-interface.md)** - Direct C++ bindings for automation and AI/ML
- **[Lua Bindings](./lua-interface.md)** - Lightweight scripting and embedded logic
- **[GDB Protocol](./gdb-protocol.md)** - Professional debugging with standard GDB/LLDB clients
- **[Universal Debug Bridge](./udb-protocol.md)** - High-performance analysis and profiling

---

## 7. Interpreter Control

Commands to remotely control the embedded Python and Lua automation interpreters. These commands allow execution of code, loading of scripts, and introspection of interpreter state via CLI and WebAPI interfaces.

### Design Principles

**Cross-Control Model**:
- ✅ **CLI can control both** Python and Lua interpreters
- ✅ **WebAPI can control both** Python and Lua interpreters  
- ✅ **Python can control Lua** (cross-control allowed)
- ✅ **Lua can control Python** (cross-control allowed)
- ❌ **Python cannot control Python** (self-control forbidden)
- ❌ **Lua cannot control Lua** (self-control forbidden)

**Security Considerations**:
- File paths validated via `FileHelper::AbsolutePath()`
- Directory traversal prevention
- Optional authentication for WebAPI endpoints
- Emergency stop capability via interrupt signals

### 7.1 Python Interpreter Control

Commands to control the embedded Python interpreter (pybind11-based).

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `python exec <code>` | `py exec` | `<code-string>` | Execute Python code string directly. Code is executed in the interpreter's global namespace with access to emulator bindings. Returns execution status and any output/errors. Multi-line code should be quoted. | 🔮 Planned |
| `python file <path>` | `py file` | `<file-path>` | Load and execute a Python file. Path is validated and resolved via `FileHelper::AbsolutePath()`. File must have `.py` extension. Returns execution status. | 🔮 Planned |
| `python load <module>` | `py load` | `<module-path>` | Load a Python module into the interpreter namespace. Similar to `import` statement. Module path can be absolute or relative to workspace. | 🔮 Planned |
| `python stop` | `py stop` | | Interrupt Python execution immediately using `PyErr_SetInterrupt()` and `PyThreadState_SetAsyncExc()`. Sends `KeyboardInterrupt` to running code. Useful for stopping infinite loops or long-running scripts. | 🔮 Planned |
| `python status` | `py status` | | Display Python interpreter status:<br/>• Interpreter state (initialized/running/idle)<br/>• Thread ID and status<br/>• GIL state<br/>• Last execution result<br/>• Loaded modules count<br/>• Memory usage | 🔮 Planned |
| `python globals` | `py globals` | | List all variables in Python global namespace with their types and values. Useful for debugging and introspection. Output formatted as table. | 🔮 Planned |
| `python eval <expr>` | `py eval` | `<expression>` | Evaluate Python expression and return the result. Equivalent to Python's `eval()`. Useful for quick checks and queries without full `exec`. | 🔮 Planned |

**Implementation Details**:

**Code Execution**:
```cpp
// AutomationPython::executeCode() is thread-safe
PyGILState_STATE gstate = PyGILState_Ensure();
try {
    py::exec(code, py::globals());
    result = true;
} catch (const py::error_already_set& e) {
    errorMessage = e.what();
    result = false;
}
PyGILState_Release(gstate);
```

**File Loading**:
- File path must be absolute or relative to workspace root
- Validated via `FileHelper::AbsolutePath()` 
- Prevents directory traversal (e.g., `../../etc/passwd`)
- File content read and passed to `executeCode()`

**Thread Safety**:
- Python GIL (Global Interpreter Lock) ensures thread safety
- All execution goes through `PyGILState_Ensure()` / `PyGILState_Release()`
- Interrupt capability via `PyThreadState_SetAsyncExc()`

**Available Bindings** (in Python namespace):
- `emulator` - Access to emulator core functions
- `unrealng.lua_exec(code)` - Control Lua interpreter (cross-control)
- `unrealng.lua_load(path)` - Load Lua scripts (cross-control)

### 7.2 Lua Interpreter Control

Commands to control the embedded Lua interpreter (sol2-based).

| Command | Aliases | Arguments | Description | Implementation Status |
| :--- | :--- | :--- | :--- | :--- |
| `lua exec <code>` | | `<code-string>` | Execute Lua code string directly. Code runs in the interpreter's global environment with access to emulator bindings. Returns execution status and any output/errors. | 🔮 Planned |
| `lua file <path>` | | `<file-path>` | Load and execute a Lua file using `dofile()`. Path is validated and resolved via `FileHelper::AbsolutePath()`. File should have `.lua` extension. Returns execution status. | 🔮 Planned |
| `lua load <module>` | | `<module-path>` | Load a Lua module using `require()`. Module path can be absolute or relative. Standard Lua module search paths apply. | 🔮 Planned |
| `lua stop` | | | Interrupt Lua execution. Sets a flag that cooperative scripts can check. Note: Lua has no async exception mechanism like Python; scripts must cooperatively check for stop signals. | 🔮 Planned |
| `lua status` | | | Display Lua interpreter status:<br/>• Interpreter state (initialized/running/idle)<br/>• Thread ID and status<br/>• Last execution result<br/>• Loaded modules count<br/>• Memory usage (via `collectgarbage("count")`) | 🔮 Planned |
| `lua globals` | | | List all variables in Lua global namespace (`_G`) with their types and values. Output formatted as table. | 🔮 Planned |
| `lua eval <expr>` | | `<expression>` | Evaluate Lua expression and return the result. Expression is wrapped in `return` statement. Useful for quick queries. | 🔮 Planned |

**Implementation Details**:

**Code Execution**:
```cpp
// AutomationLua::executeCode() with mutex protection
std::lock_guard<std::mutex> lock(_luaMutex);
try {
    _lua->script(code);
    result = true;
} catch (const sol::error& e) {
    errorMessage = e.what();
    result = false;
}
```

**File Loading**:
- Same path validation as Python (via `FileHelper::AbsolutePath()`)
- Uses Lua's `dofile()` for execution
- Standard error handling with `pcall()`

**Thread Safety**:
- sol2 state access protected by mutex
- No GIL equivalent in Lua; manual synchronization required
- Consider using `std::mutex` in `AutomationLua` class

**Available Bindings** (in Lua namespace):
- `emulator` - Access to emulator core functions (table/userdata)
- `python_exec(code)` - Control Python interpreter (cross-control)
- `python_load(path)` - Load Python scripts (cross-control)

### 7.3 WebAPI Interpreter Endpoints

REST API endpoints for remote interpreter control via HTTP.

**Python Endpoints**:

| Method | Endpoint | Request Body | Description |
| :--- | :--- | :--- | :--- |
| `POST` | `/api/v1/python/exec` | `{"code": "print('hello')"}` | Execute Python code. Returns execution result and output. |
| `POST` | `/api/v1/python/file` | `{"path": "/path/to/script.py"}` | Load and execute Python file. Path must be absolute. |
| `GET` | `/api/v1/python/status` | - | Get Python interpreter status (JSON). |
| `POST` | `/api/v1/python/stop` | - | Interrupt Python execution immediately. |
| `GET` | `/api/v1/python/globals` | - | List Python global variables (JSON array). |

**Lua Endpoints**:

| Method | Endpoint | Request Body | Description |
| :--- | :--- | :--- | :--- |
| `POST` | `/api/v1/lua/exec` | `{"code": "print('hello')"}` | Execute Lua code. Returns execution result and output. |
| `POST` | `/api/v1/lua/file` | `{"path": "/path/to/script.lua"}` | Load and execute Lua file. Path must be absolute. |
| `GET` | `/api/v1/lua/status` | - | Get Lua interpreter status (JSON). |
| `POST` | `/api/v1/lua/stop` | - | Request Lua execution stop. |  
| `GET` | `/api/v1/lua/globals` | - | List Lua global variables (JSON array). |

Code sent through `exec` / `file` acts in the sender's automation session: on a machine the sender holds (its
`X-Unreal-Session`, or its implicit session, an MCP agent's for example) the script's control calls pass as the
sender's own, so the client and its script drive one machine together; `release_control()` in the script leaves the
sender's session in place ([execution arbiter design §6a](../../../inprogress/2026-10-09-execution-arbiter/design.md#6a-automation-sessions-visible-remote-control-x7)).

**Response Format**:

Success response:
```json
{
  "success": true,
  "result": "Code executed successfully",
  "output": "hello\n",
  "executionTime": 0.023
}
```

Error response:
```json
{
  "success": false,
  "error": "NameError: name 'undefined_var' is not defined",
  "line": 1,
  "type": "NameError"
}
```

**CORS Headers**:
- All endpoints include proper CORS headers
- Supports preflight OPTIONS requests
- Configurable allowed origins

### 7.4 Cross-Control Examples

**Python Controlling Lua**:

```python
# In Python script executed via CLI/WebAPI
import unrealng

# Execute Lua code from Python
unrealng.lua_exec("""
    emulator:pause()
    print('Paused from Python via Lua')
""")

# Load Lua utility module
unrealng.lua_load("utils.lua")

# Call Lua function
unrealng.lua_exec("utils.reset_state()")
```

**Lua Controlling Python**:

```lua
-- In Lua script executed via CLI/WebAPI

-- Execute Python code from Lua
python_exec([[
import sys
print(f"Python version: {sys.version}")
emulator.reset()
]])

-- Load Python test framework
python_load("tests/framework.py")

-- Call Python function
python_exec("run_test('snapshot_loading')")
```

**CLI Usage**:

```bash
# Connect to CLI
telnet localhost 5555

# Execute Python code
> python exec "print('Hello from Python')"
Python code executed successfully
Hello from Python

# Load and run Python script
> python file /path/to/automation.py
Executing: /path/to/automation.py
Script completed successfully

# Check Python status
> python status
Python Interpreter Status
=========================
State: Running
Thread: Active (ID: 123456)
Interpreter: Initialized (Py_IsInitialized: True)
GIL State: Released
Loaded Modules: 47
Memory Usage: 12.3 MB

# Execute Lua code
> lua exec "print('Hello from Lua')"
Lua code executed successfully
Hello from Lua

# Python→Lua cross-control
> python exec "unrealng.lua_exec('print(\"Lua called from Python\")')"
Python code executed successfully
Lua called from Python
```

**WebAPI Usage**:

```bash
# Execute Python code via REST
curl -X POST http://localhost:8090/api/v1/python/exec \
  -H "Content-Type: application/json" \
  -d '{"code": "print(\"Hello from WebAPI\")"}'

# Response:
# {"success": true, "result": "Hello from WebAPI\n", "executionTime": 0.012}

# Load Python file
curl -X POST http://localhost:8090/api/v1/python/file \
  -H "Content-Type: application/json" \
  -d '{"path": "/path/to/test.py"}'

# Get status
curl http://localhost:8090/api/v1/python/status

# Stop execution
curl -X POST http://localhost:8090/api/v1/python/stop
```

### 7.5 Security Considerations

**File Path Validation**:
- All file paths validated using `FileHelper::AbsolutePath()`
- Prevents directory traversal attacks (`../`, `../../`)
- Restricts access to workspace directories only
- Checks file existence before execution
- Validates file extensions (`.py` for Python, `.lua` for Lua)

**Code Injection Prevention**:
- No eval() of unvalidated user input in core (only in isolated interpreters)
- Interpreter namespaces are sandboxed
- No automatic privilege escalation

**Authentication** (Optional):
- WebAPI endpoints can require authentication tokens
- CLI can require password/key authentication
- Consider implementing role-based access control (RBAC)

**Resource Limits**:
- Execution timeout can be configured
- Memory limits via interpreter settings
- Emergency stop commands available (`python stop`, `lua stop`)

**Audit Logging**:
- All interpreter commands logged with timestamp and caller
- Execution results logged for debugging
- Failed authentication attempts logged

### 7.6 Error Handling

**Python Errors**:
```bash
> python exec "undefined_variable"
Python execution failed
Error: NameError: name 'undefined_variable' is not defined
  File "<string>", line 1, in <module>

> python file /nonexistent/script.py
Error: File not found: /nonexistent/script.py
```

**Lua Errors**:
```bash
> lua exec "undefined_function()"
Lua execution failed
Error: attempt to call a nil value (global 'undefined_function')
stack traceback:
	[string "undefined_function()"]:1: in main chunk

> lua file /invalid/path.lua
Error: Invalid file path: /invalid/path.lua
```

**WebAPI Errors** (HTTP status codes):
- `200 OK` - Success
- `400 Bad Request` - Invalid request body/parameters
- `404 Not Found` - File not found
- `500 Internal Server Error` - Execution error
- `503 Service Unavailable` - Interpreter not initialized

### 7.7 Implementation Architecture

**Class Hierarchy**:
```
Automation (Orchestrator)
├── getPython() → AutomationPython*
└── getLua() → AutomationLua*

AutomationPython
├── executeCode(code) → bool
├── executeFile(path) → bool
├── getStatus() → InterpreterStatus
└── [Python→Lua bindings via pybind11]

AutomationLua
├── executeCode(code) → bool
├── executeFile(path) → bool
├── getStatus() → InterpreterStatus
└── [Lua→Python bindings via sol2]

CLIProcessor
├── HandlePython(session, args)
│   ├── executePythonCode()
│   ├── executePythonFile()
│   └── showPythonStatus()
└── HandleLua(session, args)
    ├── executeLuaCode()
    ├── executeLuaFile()
    └── showLuaStatus()
```

**Modular File Organization**:
```
core/automation/
├── cli/src/handlers/
│   ├── python-handler.cpp    [NEW] Python CLI command handlers
│   └── lua-handler.cpp        [NEW] Lua CLI command handlers
├── webapi/src/api/
│   ├── interpreter_api.h      [NEW] Interpreter API declarations
│   └── interpreter_api.cpp    [NEW] Interpreter REST endpoints
```

**Design Patterns**:
- **Command Pattern**: CLI commands map to handler methods
- **Strategy Pattern**: Different execution strategies for Python vs Lua
- **Facade Pattern**: Automation orchestrator provides unified interface
- **Observer Pattern**: Execution status can trigger notifications

---

### Navigation
- **[Interface Documentation Index](./README.md)** - Overview of all control interfaces

## Contributing

Interface implementations and command additions are welcome! Please see:
- Architecture documentation: [architecture_overview.md](../../../inprogress/architecture_overview.md)
- Coding guidelines: [coding-guidelines.md](../../../guidelines/coding-guidelines.md)
- Command implementation notes: [Implementation Notes](#implementation-notes) (this document)
