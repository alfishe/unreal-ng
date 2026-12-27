# Breakpoints, profilers and traces on every plane

The debugger's breakpoints (`BreakpointManager`), its profilers and traces, and the machine-state edits a debugger
makes, as every automation plane reaches them. The verb table with the status per plane is
[command-interface.md §4.3a](../control-interfaces/command-interface.md#43a-debug-tools-on-every-plane-status);
this page is the design behind it.

## 1. Selections: `BreakpointSelection`

`core/src/debugger/breakpoints/breakpointselection.h` names a set of the user's breakpoints in one text form that
every surface takes:

| Form | Selects |
| :--- | :--- |
| `all` | every user breakpoint |
| `5`, `0x05`, `#05` | one breakpoint by id |
| `exec`, `read`, `write`, `mem` | memory breakpoints by access (`mem`: any) |
| `port`, `in`, `out` | port breakpoints (`port`: either direction) |
| `nextreg`, `nextreg_read`, `nextreg_write`, `beam`, `copper`, `magic` | the ZX Next kinds |
| `keyboard` | keyboard breakpoints |
| `group:<name>` | a group (the name keeps its case) |

Only the user's breakpoints are selected (`BreakpointManager::IsUserBreakpoint`): the BASIC typer's control points,
the debugger adapters' and the step traps stay with their owners, as `ClearUserBreakpoints` leaves them. `SetActive`,
`Toggle` (all on when one is off, else all off) and `Remove` run in one `BreakpointManager::Batch`: one repaint of
the hot path and one `breakpoints_changed` for the whole selection. `IsActive` is the state a toggle key shows (null
when nothing is selected).

| Plane | Switch / toggle / remove a selection | Groups |
| :--- | :--- | :--- |
| CLI | `bpon`, `bpoff`, `bpclear`, `bptoggle <select>` | `bpgroup on\|off\|toggle\|list\|set\|remove` |
| Lua | `bp_select(select, op)` | `bp_groups()`, `bp_group(id, name)` |
| Python | `emu.bp_select(select, op)` | `emu.bp_groups()`, `emu.bp_group(id, name)` |
| MCP | `control_execution` `bp_enable` / `bp_disable` / `bp_toggle` / `bp_remove` with `select` | `bp_groups`, `bp_group_set`, `bp_note` |
| REST | `PUT /breakpoints/active {select, active}`, `GET /breakpoints/active?select=`, `POST /breakpoints/remove {select}` | `GET /breakpoints/groups`, `PUT /breakpoints/{bp_id}/group`, `PUT /breakpoints/{bp_id}/note` |
| WebSocket | the REST routes as `call`s; every change is pushed as `breakpoints_changed` on `debug.events` | the same |
| Catalogue | `dbg.bp_enable`, `dbg.bp_disable`, `dbg.bp_toggle` (readout `toggle.bp.<select>`), `dbg.bp_remove` | `dbg.bp_group_toggle` (readout `toggle.bp_group.<group>`) |

## 2. Keyboard breakpoints

`BRK_KEYBOARD` existed as a type but could not be added (no case in `AddBreakpointAdopting`). It now stops on the
**first keyboard read that sees the key change**: `Keyboard::HandlePortIn` (every model's matrix read, `IN #xxFE`)
hands the rows it selects and the matrix it returns to `BreakpointManager::HandleKeyboardRead`. A keyboard breakpoint
remembers, per half-row, what the program last saw of its key (`keySeenRows`), so a scanning loop that reads the key
thousands of times stops once per press (or release), at the instruction that read it: the program's key handling,
not the host's key event. The key is a key of the matrix (`space`, `enter`, `caps`, `symbol`, `a`..`z`, `0`..`9`) or
`any` (any key of the rows the read selects); the edge is `press`, `release` or `both`. A gate (`hasKeyboard`) keeps
the cost at one load and one test per keyboard read while no keyboard breakpoint is set; replays and tool reads never
hit (`ttdReplayActive`, `toolAccessActive`). The stop is reported with `BreakpointHitKind::Keyboard` ("keyboard").

| Plane | Add |
| :--- | :--- |
| CLI | `bkey <key\|any> [press\|release\|both] [--hits] [--group] [note]` |
| Lua / Python | `bp_key("space", {on = "release"})` / `emu.bp_key("space", on="release")` |
| MCP | `control_execution` `bp_add` `type: keyboard`, `key`, `on` |
| REST / WebSocket | `POST /breakpoints {"type": "keyboard", "key": "space", "on": "press"}` |
| Catalogue | `dbg.bp_add` `kind: keyboard`, `key`, `on` |
| Qt | the breakpoint editor's Keyboard kind |

## 3. Profilers and traces: `tracecontrol`

`core/src/debugger/tracecontrol/tracecontrol.h` drives every profiler, trace and capture with one verb set: `start`,
`stop`, `toggle`, `pause`, `resume`, `pause_toggle`, `clear`, `status`, on `opcode` (the opcode profiler), `memory`
(memory tracking counters), `calltrace`, `coverage`, `porttrace`, `gsporttrace` (General Sound), `pchist`, `aylog`,
`audio` (the audio capture: `seconds`, `source`) and `all` (memory + call trace + opcode, as `POST /profiler/start`).
A start switches on the features it needs, as the REST start routes do. `State` reads the session flags and atomics
only, so a key may show it at the readout rate.

| Plane | Calls |
| :--- | :--- |
| Catalogue | `prof.toggle` (readout `toggle.profiler.<name>`), `prof.pause_toggle` (`toggle.profiler_paused.<name>`), `prof.clear`; `analyzer.toggle` (`toggle.analyzer.<name>`), `analyzer.clear` |
| Lua / Python | `trace(name, op, opts)` / `emu.trace(name, op, **opts)`; Lua `analyzer_list/enable/disable/active` |
| MCP | `analyze_performance` `profiler` {profiler, op}, `gs_trace`, `aylog`, `pchist`, `analyzers` {op, name} |
| CLI | `profiler`, `coverage`, `porttrace`, `gsporttrace`, `pchist`, `aylog`, `audiocapture`, `analyzer` |
| REST / WebSocket | the per-profiler routes (`/profiler/opcode/*`, `/profiler/*`, `/coverage/*`, `/control/audio/gs/porttrace`, `/debug/pchist`, `/ay/log`, `/audio/capture`, `/analyzer/{name}`) |

## 4. Machine state and symbols

The catalogue adds `dbg.register_set` (`Emulator::SetRegisterFromTool`), `mem.write` (bytes, or a fill),
`port.out` (`PortWrite::Write`, with the port presets `fe`, `7ffd`, `1ffd`, `fffd`, `bffd`) and the symbol verbs
`sym.import`, `sym.export`, `sym.import_source`, `sym.import_live`, `sym.drop`, `sym.set_toggle` (readout
`toggle.sym_set.<id>`, `LabelManager::IsSymbolSetEnabled`). MCP gains `control_execution` `set_register`. The readout
`debug.breakpoints` shows `{total, active, inactive, owned, by_kind, groups, last_hit}` (the monitoring value, `GET /api/v1/monitor/debug.breakpoints`).

## 5. Port presets

| Preset | Port | Mask | What |
| :--- | :--- | :--- | :--- |
| `fe` | `#00FE` | `#00FF` | the ULA: border, beeper, keyboard |
| `7ffd` | `#7FFD` | `#8002` | 128K paging (A15 = 0, A1 = 0) |
| `1ffd` | `#1FFD` | `#F002` | +3 paging |
| `fffd` | `#FFFD` | `#C002` | AY register select |
| `bffd` | `#BFFD` | `#C002` | AY data |

## 6. The debug path follows the breakpoints

`FeatureManager::debugModeInEffect` is true while the `debugmode` feature is on, a replay or taps hold it, or
(`setBreakpointDebugHold`) an active stopping breakpoint exists and the `breakpoints` feature is on.
`BreakpointManager::ApplyTapDemand` pushes that last hold at each repaint (`BreakpointTapDemand::stop`), and Memory's
breakpoint gate follows it. So a breakpoint is never accepted and inert because `debugmode` went off (the hidden Qt
debugger, a client); without breakpoints `debugmode` alone decides and the fast path stays.

## 7. Conditions

A memory or port breakpoint can carry a condition (`core/src/debugger/breakpoints/breakpointcondition.h`); the
language is on [docs/features/conditional-breakpoints.md](../../../features/conditional-breakpoints.md), the design
and measurements on [conditions-and-callbacks.md](../../../inprogress/2026-10-26-breakpoint-taps/conditions-and-callbacks.md).

- **Compiled once.** `BreakpointConditionProgram::Compile` tokenizes, parses (the Unreal order, or the `c` dialect)
  and emits a stack-machine program, checks every access operand against the breakpoint's trigger
  (`BRK_COND_EXEC`/`READ`/`WRITE`/`PORT_IN`/`PORT_OUT`), resolves labels, and with a machine runs it once on the
  current state. A refusal carries the reason and the column; nothing is added or changed. Common shapes (a register,
  a variable or a byte against a constant) run without the stack machine and fall back to it when their context is
  missing.
- **Only after a match.** The filters and candidate sets of the hot path are unchanged: the condition runs in
  `WalkCandidates` for the breakpoint that matched, with the access the hot path saw (`ResolveMemory` /
  `ResolvePort` pass the value: the byte read or written, the OUT's byte; an IN has none). Bytes are read with
  `DirectReadFromZ80Memory`, without side effects.
- **The hit order.** `++matchCount`, the condition, then `++hitCount` and the hit policy on `hitCount`. A breakpoint
  without a condition counts both. A tap with a condition tells its sink only on condition-true hits.
- **Never shared.** A conditional breakpoint is never plain (`IsPlainMemory` / `IsPlainPort`): it is not in the key
  maps and no request adopts it; setting a condition later moves a plain one out of them.
- **The error mark.** An evaluation error sets `conditionFailed`, writes `conditionError` (the reason, the frame, the
  PC), bumps the revision and posts one `NC_BREAKPOINTS_CHANGED` with the id; the breakpoint is skipped until
  `ActivateBreakpoint` or `SetBreakpointCondition` clears the mark. The machine never stops on it.

| Plane | Set | Change, clear | Read |
| :--- | :--- | :--- | :--- |
| CLI | `bp`, `wp`, `bport ... [--dialect c] if <cond>` | `bpcond <id> [cond]` | `bplist` |
| Lua | `condition=`, `dialect=` in the options of `bp`, `bp_read`, `bp_write`, `bp_port_in/out` | `bp_condition(id, text[, dialect])` | `bp_status()` |
| Python | `condition=`, `dialect=` | `emu.bp_condition(id, text, dialect)` | `emu.bp_status()` |
| MCP | `control_execution` `bp_add` `condition`, `condition_dialect` | `bp_condition` | `bp_list` |
| REST | `POST /breakpoints {condition, condition_dialect}` | `PUT /breakpoints/{bp_id}/condition {condition, dialect}` | `condition`, `match_count`, `condition_error` |
| WebSocket | the REST routes as `call`s | the same | `breakpoints_changed` |
| Catalogue | `dbg.bp_add` (condition, dialect) | - | - |

## 8. The sound card CPU

The General Sound / NeoGS card's Z80 has its own breakpoints (`GSCardTarget`, `core/src/debugger/targets/`, design
on [gs-debugger §4](../../../inprogress/2026-09-27-gs-debugger/design.md)). `DebugManager::GetBreakpointsManager(cpu)`
picks the manager: `main` (also `z80` or nothing) the machine's, `gs` (or `neogs`) the card's, `ms` (or `multisound`)
the General Sound on a MultiSound slot card (a second `GSCardTarget`, the card found through
`ICard::DebugGeneralSound`; `SlotManager` tells it when the cards are built or released). Everything below holds for
both card CPUs; `--cpu ms`, `cpu="ms"`, `?cpu=ms` name the MultiSound's.

- **Kinds.** Execute, memory read / write (addresses of the card's CPU, `--page romN` / `ramN` its flash / ROM and RAM
  pages), port in / out, and the protocol events (`BRK_EVENT`). The card refuses the rest (NextREG, beam, keyboard).
- **Conditions.** A memory or port breakpoint of the card takes a condition (§7) on the card's registers, memory and
  pages: `IDebugTarget::Registers` (the card's register file in the `Z80Registers` layout, copied per evaluation),
  `Peek` and `MapAddress` behind `BreakpointConditionContext::target`. The compiler gets `BRK_COND_TARGET` and refuses
  the machine's `T`, `FD` and `DOS`; labels are not passed. See
  [conditional-breakpoints.md](../../../features/conditional-breakpoints.md#the-sound-cards-cpu).
- **Events.** The card's: `int`, `nmi`, `reset`, `page` (a page switch), `card_command`, `card_data` (the card read the
  host's command / data byte), `card_reply` (it wrote its reply), and the card's hardware: `dac_fetch` (the player
  fetched a sample; the detail is the DAC channel 0..3), `clock_change` (NeoGS GSCFG0 changed the clock; the detail is
  the clock in MHz, the value GSCFG0), `dma_start` / `dma_done` (a NeoGS DMA module, the value its number; the detail of
  `dma_done` is 1 for a finished block, 0 for an abort), `gscfg0` (every GSCFG0 write of the NeoGS CPU, the value the
  byte; a reset's GSCFG0 is the `reset` event). The host's: `host_command` (#BB), `host_data` (#B3 written),
  `host_reply` (#B3 read), on the main CPU's manager; each kind on the other CPU is refused. `value` / `vmask` filter
  the byte.
- **DMA writes.** A NeoGS DMA module's write to the card's RAM (ZX-DMA, a byte the host wrote; SD, a 512-byte block)
  goes through the write watchpoints tied to that RAM page (`wp 0x2005 --page ram4 --cpu gs`), not through those on a
  CPU address: the card CPU is off the bus. The stop's access is `dma_write`, its address the offset in the page
  (`GSCardTarget::Stop` also keeps the module and the page). A flash write is the CPU's own: a write watchpoint on a
  `romN` page sees it.
- **Where it stops.** An execute breakpoint before the instruction; a watchpoint, a port or an event at the card's next
  instruction boundary, with the PC of the instruction that did it. The machine parks (pause) inside the card's
  catch-up; a direct step of the main CPU ends after its instruction.
- **Tight mode** (gs-debugger design §5.2). While a stopping card breakpoint is active or a card step is armed, the
  main CPU catches the card up at every instruction start (`Z80::cardTight`), not only at a host port access and the
  frame end. So a card stop finds the main CPU at the start of the instruction under way at that card time, not up
  to a frame later; its memory path stays as it was. Tight mode only splits the card's catch-up into shorter runs: the card
  executes the same instructions at the same card times as without it.
- **The CPU shown** (gs-debugger design §5.2, the third trigger). A front-end says which CPU it shows
  (`DebugManager::SelectCpu`; the Qt debugger with its CPU tab). A card shown follows the main CPU's steps of the paused
  machine (step, steps, a run of T or frames on a control thread, `Emulator::DirectStepScope`): tight mode for that
  run, and one more catch-up at its end, so the card's registers and memory are the ones at the main CPU's moment, not
  at the last host port access or frame end. One choice per machine, the last front-end's; `main` ends it. It costs
  nothing while the machine runs: tight mode comes only with a direct run. The card does not catch up at the choice
  itself, only with the next step.

  | Plane | The CPU shown |
  | :--- | :--- |
  | CLI | `selected-cpu [main\|gs\|ms]` |
  | Lua | `select_cpu("gs")`, `selected_cpu()` |
  | Python | `emu.select_cpu("gs")`, `emu.selected_cpu()` |
  | MCP | `control_execution` `select_cpu` with `cpu` (none: the report) |
  | REST | `GET` / `PUT /debug/selected_cpu {cpu}` |
  | WebSocket | the REST routes as `call`s |

  The answer: `{cpu, follows}` (`follows`: a card is shown and is in its slot). An unknown name is a 400 (a script
  error, Python `ValueError`), a card CPU with no card a 404.
- **Cost.** The hooks are on the card only while an active card breakpoint exists; without them the card runs its
  fast loop unchanged. Tight mode splits the card's run into one piece per main instruction while a card breakpoint
  or step asks for it (about a quarter more per host frame than the same breakpoint without it); with none, the
  instruction start tests one more flag.
- **Stops.** The pause, the breakpoint payload, a step's stop and `wait` carry `cpu` (`main` or `gs`) and, for a card
  stop, `cpu_pc` (the card instruction) beside the main PC. A card's pause in the machine's own run (the `debug`
  topic's `paused` event, the card step's `stop`) adds `main`: where the main CPU parked with the card - `pc` (the
  instruction the card's moment falls in), `t_in_instruction` (T of it main has run), `gap_t` (main's time past the
  card's, in main T; under one main instruction in tight mode), `frame_end` (the stop came in the frame-end catch-up,
  main between frames) and `on_boundary` (tight mode's catch-up: main finished `pc` and stands at the next
  instruction's start).
- **Instruction progress** (gs-debugger design §5.4). `main.text` says it in one line ("main #8123 (finished): T 9 of
  11, port write; 2 T past the card"): MCP `wait` adds it to its answer, the debugger's status line shows it after a
  card's stop. When main runs its instruction-start debug work (debug mode,
  exec taps, tight mode) and the card's moment is inside `pc`, `main` also has `elapsed_t` (T into `pc` at the card's
  moment, `t_in_instruction - gap_t`), `total_t` (its T, uncontended; the way taken when it is known),
  `total_t_alt` (a conditional instruction still under way: the other way's T), `bus_cycles` (its machine cycles,
  `{kind, t}` with `kind` `ocf` opcode fetch, `od` operand read, `mr` / `mw` memory read / write, `pr` / `pw` port
  read / write, `int` internal T), `bus_cycle` and `bus_cycle_index` (the cycle under way at `elapsed_t`) and
  `contended` (main spent more T on `pc` than the table's - contention, an interrupt's acknowledge after it; the
  cycle is then the uncontended one at `elapsed_t`). The cycles come from `Z80MCycleDecoder`, checked against the FUSE
  vectors' bus traces opcode by opcode.

| Plane | The CPU | Event breakpoint |
| :--- | :--- | :--- |
| CLI | `--cpu gs` on `bp`, `wp`, `bport`, `bplist`, `bpclear`, `bpon`, `bpoff`, `bptoggle`, `bphits`, `bpgroup`, `bpnote` | `bevent <kind> [--value V [--vmask M]] [--hits ...] [--cpu ...]` |
| Lua | `cpu="gs"` in the options; `bp_remove`, `bp_enable`, `bp_disable`, `bp_clear`, `bp_count`, `bp_list` take it last | `bp_event(kind, {value=, vmask=, hits=, cpu=})` |
| Python | `cpu="gs"` keyword on `bp`, `bp_read`, `bp_write`, `bp_port_*`, `bp_remove`, `bp_enable`, `bp_disable`, `bp_clear`, `bp_count`, `bp_list` | `emu.bp_event(kind, value=, vmask=, hits=, cpu=)` |
| MCP | `control_execution` `cpu` on every `bp_*` action | `bp_add` `type` `event`, `event` |
| REST | `?cpu=gs` or the body's `cpu` on `/breakpoints...` (400 for another name) | `POST /breakpoints {type: "event", event, value, value_mask}` |
| WebSocket | the REST routes as `call`s; `cpu` / `cpu_pc` in `breakpoint` events | the same |

The event kind's default CPU is its side (`bevent card_reply` and `bp_event("int")` go to the card). The groups'
listing takes the CPU too (`GET /breakpoints/groups?cpu=gs`, `bp_groups("gs")`, `emu.bp_groups(cpu="gs")`, MCP
`bp_groups` with `cpu`) and names it in the answer (`cpu`).

The card CPU's registers, memory, disassembly and memory windows go through core `CpuView`
(`core/src/debugger/targets/cpuview.h`) on every plane, with the main CPU's answer shapes plus `cpu`: the registers
as GET /registers has them (`special.card_time`, the card's own clock, instead of `t`), memory as the card CPU sees it
now (wrapping at #FFFF; a write lands as the card CPU's would: a ROM or flash window and a write-protected RAM page,
NeoGS RAMRO, keep their bytes, and the answer counts what landed: `bytes_written`, `written`), the disassembly from the card's PC without labels,
the four 16K windows (`kind` `rom` / `ram` / `none`, `page`, `offset`). A register or memory write is a tool edit
(`Emulator::EditMemoryFromTool`): recorded by a time travel session, in the recorded past on a branch it forks there
(the card is a TTD device). The memory spaces `gs` / `ms` of `MemoryRead` serve the binary reads.

| Plane | Registers | Memory | Disassembly, windows |
| :--- | :--- | :--- | :--- |
| CLI | `registers [name [value]] --cpu gs` | `memory [read] <addr> [len] --cpu gs`, `memory write <addr> <bytes...> --cpu gs` | `disasm [addr] [count] --cpu gs`, `memory info --cpu gs` |
| Lua | `get_registers("gs")`, `get_register(name, "gs")`, `set_register(name, v, "gs")` | `mem_read(addr, "gs")`, `mem_write(addr, v, "gs")` | `disasm(addr, count, "gs")`, `memory_map("gs")` |
| Python | `emu.get_registers(cpu="gs")`, `get_register(name, cpu=)`, `set_register(name, v, cpu=)` | `emu.mem_read(addr, cpu="gs")`, `mem_write(addr, v, cpu=)` | `emu.disasm(addr, count, cpu="gs")`, `emu.memory_map("gs")` |
| MCP | `inspect_state` `cpu` (registers, breakpoints), `control_execution` `set_register` `cpu` | `memory_access` space `gs` / `ms`; `inspect_state` `cpu` with memory | `inspect_state` `cpu` with disasm, memory_map |
| REST | `GET /registers?cpu=gs`, `PUT /registers/{name}?cpu=gs` | `GET` / `PUT /memory/{addr}?cpu=gs`, `GET /memory/read/{address}?cpu=gs`, `POST /memory/write {cpu}` | `GET /disasm?cpu=gs` (default address the card's PC), `GET /memory/map?cpu=gs`, `GET /memory/info?cpu=gs` |
| WebSocket | the REST routes as `call`s | the same | the same |

A name that is not `main`, `gs` or `ms` is a 400 (a script error, Python `ValueError`); a card CPU that is not there
(no card with a CPU in its slot) is a 404 (`RuntimeError`, a Lua error, MCP `unavailable` with the reason).

**Every other CPU read and command** (debugger model Phase 3 stage 3). The rest of the debugger takes the same `cpu`
on every plane, through `CpuView` (`Targets`, `MemoryInfo`, `PageRead`, `Stack`), `DebugSnapshot::Options::cpu` and
`MemorySearchRequest::cpu`:

- **The CPU list**: `{selected, targets: [{cpu, available, card}]}`, every value `cpu` takes, whether it is there now
  and its card (`gs`, `neogs`).
- **The snapshot**: `cpu` stays `"z80"` (the instruction set), `debug_cpu` names the CPU. A card CPU's snapshot has its
  registers, `prev_regs` null, `pages` its four windows `{window, start, kind, page}`, `stack` from its SP, `time`
  `{frame, t, frame_t, card_time}`, code from its PC and memory windows in its view (space `cpu` or the CPU's name).
- **Block and page I/O**: the scripts' block functions read and write the card's view; a page read takes the card's
  own `rom` / `ram` page by number (offset inside its 16K); a page write is refused (write the view instead).
- **Find, fill, assemble**: find searches the card CPU's 64K view (space `cpu` only), fill and assemble's write go to
  its view as a tool edit.
- **The stack**: MCP aspect `stack` reads the card's SP and view; the snapshot's `stack`.
- **Main only**: the call trace, the PC history and the page disassembly (the machine's pages) refuse a card CPU with
  the code `not_supported`.

| Read / command | CLI | Lua | Python | MCP | REST (WebSocket: a `call` of it) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| CPU list | `debug-targets` | `debug_targets()` | `emu.debug_targets()` | `inspect_state` aspect `debug_targets` | `GET /debug/targets` |
| Snapshot | `debug-snapshot --cpu gs` | `debug_snapshot({cpu = "gs"})` | `emu.debug_snapshot(cpu="gs")` | aspect `snapshot` + `cpu` | `GET /debug/snapshot?cpu=gs` |
| Block I/O | (`memory [read] / write --cpu`) | `mem_read_block`, `mem_write_block`, `mem_hexdump`, `mem_read_word`, `mem_write_word`: `cpu` last | the same, `cpu=` | `memory_access` space `gs` | `GET /memory/read/{address}?cpu=`, `POST /memory/write {cpu}` |
| Page read | `memory read rom\|ram <page> <offset> [len] --cpu gs` | `page_read`, `page_read_block`: `cpu` last | `cpu=` | - | `GET /memory/{type}/{page}/{offset}?cpu=`, `GET /memory/page/{type}/{page}?cpu=` |
| Memory info | `memory info --cpu gs` | `memory_info("gs")` | `emu.memory_info(cpu="gs")` | aspect `memory_banks` + `cpu` | `GET /memory/info?cpu=` |
| Find | `find <pattern> --cpu gs` | `mem_find(..., cpu)` (8th) | `emu.mem_find(..., cpu="gs")` | `debug_code` `find_bytes` + `cpu` | `POST /memory/find {cpu}` |
| Fill | `memory fill <addr> <len> <byte> --cpu gs` | (`mem_write_block`) | (`mem_write_block`) | (`memory_access` write) | (`POST /memory/write`) |
| Assemble | `assemble <addr> <code> --write --cpu gs` | `assemble(code, addr, write, "gs")` | `emu.assemble(..., cpu="gs")` | `debug_code` `assemble` + `cpu` | `POST /assemble {cpu}` |
| Breakpoint note / group / select | `bpnote`, `bpgroup` `--cpu` | `bp_note`, `bp_group`, `bp_select`: `cpu` last | `cpu=` | `control_execution` `cpu` | `/breakpoints...?cpu=` |
| Main only (refused for a card) | `calltrace`, `pchist`, `disasm_page` with `--cpu gs` | `disasm_page(..., "gs")` | `calltrace`, `disasm_page` with `cpu=` | `debug_code` `trace`, aspect `pchist` + `cpu` | `/calltrace`, `/debug/pchist`, `/disasm/page` `?cpu=` |

Each refusal and error carries one code beside its text ([protocol §4.5](../../../inprogress/2026-09-28-debugger-model/protocol.md#45-errors)):
`cpu_unavailable` (a card CPU that is not there), `invalid_argument` (a bad name), `not_supported` (main only, a page
write on a card, a find in another space). The surface-parity test (`AutomationParity_Test`,
`core/tests/automation/lua/automation-parity_test.cpp`) runs one card scenario through Lua and through the core calls
the other planes answer with and compares the answers field by field.

**Stepping the card CPU** (gs-debugger design §5.3). A step of the card CPU arms a one-shot park at a card instruction
boundary (`GSCardTarget::ArmStep`), resumes the machine and waits until it pauses again (`RunControl::CardStep`):

- **in** (`count` 1-10000): after that many card instructions;
- **over**: a CALL, RST, DJNZ or block instruction runs to the next instruction with SP at or above the entry SP; any
  other instruction is a step in;
- **out**: after a taken return (RET, RET cc, RETI, RETN) run with SP at or above the entry SP;
- **to** (run to the cursor): at the next card instruction at the address; a cursor at the card's PC means that
  instruction's next run. The reply adds `hit` (false when a breakpoint or a pause ended it first).

The pause names the card CPU: `reason` `step`, `cpu`, `cpu_pc` and `main` (the snapshot's and `wait`'s `pause`, the
WebSocket `debug` topic's `paused` event; a card breakpoint's pause carries `main` too). A breakpoint of any CPU on the way ends the step there (its stop is the breakpoint's). No end within
2 s (over / out / to 5 s) pauses the machine with the reason `timeout`. The reply: `stop` (`cpu`, `reason` `step` /
`breakpoint` / `pause` / `timeout`, `cpu_pc`, `breakpoint_id`, `address`, `access`), the card CPU's `pc` and `sp`, the
main CPU's `main_pc` and `main_sp`, `state`.

The card never runs ahead of the main CPU: an armed step turns tight mode on, so the card catches up at every main
instruction start and its step parks inside that catch-up, with the main CPU at the start of its next instruction
(the stop's `main`). The main CPU moves on during a card step only as far as the card's time needs. Paused inside the card's run
(after a card step or breakpoint) the next step starts from that boundary; paused between frames, the card's first
boundary is the instruction at its PC.

| Plane | Step in | Step over / out | Run to the cursor |
| :--- | :--- | :--- | :--- |
| CLI | `step [count] --cpu gs`, `steps <count> --cpu gs` | `stepover --cpu gs`, `stepout --cpu gs` | `skip_until <pc> --cpu gs` |
| Lua | `step("gs")`, `step(skip_bp, "gs")`, `steps(count, skip_bp, "gs")` | `stepover("gs")`, `step_out("gs")` | `skip_until(pc, "gs")` |
| Python | `emu.step(cpu="gs")`, `emu.steps(count, cpu="gs")` | `emu.stepover(cpu="gs")`, `emu.step_out(cpu="gs")` | `emu.skip_until(pc, cpu="gs")` |
| MCP | `control_execution` `step` / `step_n` `cpu` | `control_execution` `step_over` / `step_out` `cpu` | `control_execution` `run_until_pc` `pc` `cpu` |
| REST | `POST /step?cpu=gs`, `POST /steps?cpu=gs {count}` | `POST /stepover?cpu=gs`, `POST /stepout?cpu=gs` | `POST /skip_until?cpu=gs {pc}` |
| WebSocket | the REST routes as `call`s | the same | the same |

**Runs to a moment** (gs-debugger TODO P5.4, the card debugger's Run to; `RunControl::CardRunTo`,
`GSCardTarget::ArmUntil`). From a card CPU's view, the machine paused:

- **cycle** `value`: at the first card instruction boundary at or after card cycle `value` of the ZX frame (the count
  of the `gs` report's `cpu.frame_cycle`: `cardCycles(cardFrameTime())`); a cycle the card already stands at or passed
  is the next frame's. A frame start is seen as the card's frame time dropping, so a cycle between the frame's last
  boundary and its end parks at the next frame's first boundary. `value` from 0 to the frame's card cycles - 1;
- **int**: at the first instruction of the handler of the card's next accepted interrupt (where an `int` event
  breakpoint parks; the INT is noted by the card's event hook, the park is at the next boundary);
- **command**: the host's next command write (OUT #BB, the main CPU; `GSReportHostEvent`): the machine pauses after
  that main instruction (the loop parks at its next instruction boundary), the card has not run since, so it has not
  taken the command. The card runs its fast loop meanwhile, no tight mode. The reply names the byte (`command`);
- **main_t** `value`: the main CPU runs to T-state `value` of the frame (the next frame's when at or past it), a direct
  run of at most a frame (`RunTStates` with breakpoints), the card following as on any main run.

A breakpoint of any CPU on the way ends a run (`hit` false); no end of cycle, int or command within 5 s pauses the
machine with the reason `timeout`. The reply is the card step's plus `until`, `hit`, `target_cycle` (cycle) /
`target_t` (main_t), `command`; every card step's and run's reply has `card_cycle`, `main_t` and `frame`, where both
CPUs stand. The main CPU's own step from a card view is the main CPU's step (`POST /step` without `cpu`).

| Plane | Runs to a moment |
| :--- | :--- |
| CLI | `card_run_to cycle <N> \| int \| command \| main_t <T> [--cpu gs\|ms]` |
| Lua | `card_run_to(until, [value], [cpu])` |
| Python | `emu.card_run_to(until, value=0, cpu="gs")` |
| MCP | `control_execution` `card_run_to` `until`, `value`, `cpu` |
| REST | `POST /card_run_to {cpu, until, value}` |
| WebSocket | the REST route as a `call` |

Lua and Python return the reply as a table / dict with `ok` (`ok` false and `error` when refused: not paused, a step
already under way). A card's run to the cursor always stops at a breakpoint on the way and does not take a t-state
budget (`max_tstates`, `breakpoints` are the main CPU's). The other runs (frames, t-states) stay the machine's: MCP
refuses a card `cpu` on them. The Qt debugger runs a card to the cursor with a breakpoint of its own.

The card's events have named callbacks too (`gs_on_command`, `gs_on_data`, `gs_on_reply`, `gs_on_int`, `gs_on_nmi`,
`gs_on_page`, `gs_on_dac_fetch`, `gs_on_clock_change`, `gs_on_dma_start`, `gs_on_dma_done`, `gs_on_gscfg0`, `gs_on_port_in(port)`,
`gs_on_port_out(port)` in Lua and Python): taps on the card CPU, the hit's `arg` the event's detail
([script-callbacks.md](../../../features/script-callbacks.md#the-sound-cards-cpu)).

**Time travel on the card's CPU** ([TTD on a sound card's CPU](../control-interfaces/command-interface.md#ttd-on-a-sound-cards-cpu),
[gs-debugger design §8](../../../inprogress/2026-09-27-gs-debugger/design.md)). In a recorded history the card's CPU
is stepped both ways, stepped over and out forward through the history (as a live card step would go: its own
breakpoints end the step first), stepped over back (past a whole card routine when the instruction before is its
return), seeked to an instruction count and reverse-continued to the previous hit of its own breakpoints (the list
`bp_list` with `cpu gs` shows). Every move is a replay from the nearest checkpoint; the main CPU
stands at its last completed instruction with the T-states into the next. The reverse search evaluates the card's
breakpoints during the replay without counting hits or firing taps.

| Plane | Seek | Step | Step over / out | Run to the cursor | Step over back | Reverse continue |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| CLI | `ttd seek --cpu gs <n>` | `ttd si-back --cpu gs [--count N]`, `ttd si-forward --cpu gs` | `ttd si-forward --cpu gs --over` / `--out` | `ttd si-forward --cpu gs --to <pc>` | `ttd reverse-step-over --cpu gs` | `ttd reverse-continue --cpu gs [--max-frames N]` |
| Lua | `ttd_card_seek("gs", n)` | `ttd_card_step("gs", -n)` | `ttd_card_step_over("gs")` / `ttd_card_step_out("gs")` | `ttd_card_run_to_cursor("gs", pc)` | `ttd_card_reverse_step_over("gs")` | `ttd_card_reverse_continue("gs")` |
| Python | `emu.ttd_card_seek("gs", n)` | `emu.ttd_card_step("gs", -n)` | `emu.ttd_card_step_over("gs")` / `emu.ttd_card_step_out("gs")` | `emu.ttd_card_run_to_cursor("gs", pc)` | `emu.ttd_card_reverse_step_over("gs")` | `emu.ttd_card_reverse_continue("gs")` |
| MCP | `time_travel` `card_seek` | `time_travel` `card_step` | `time_travel` `card_step_over` / `card_step_out` | `time_travel` `card_run_to_cursor` | `time_travel` `card_reverse_step_over` | `time_travel` `card_reverse_continue` |
| REST / WebSocket | `POST /ttd/seek {cpu, instruction}` | `POST /ttd/step-instruction {cpu, dir, count}` | `POST /ttd/step-instruction {cpu, kind}` | `POST /ttd/step-instruction {cpu, kind: "to", pc}` | `POST /ttd/reverse-step-over {cpu}` | `POST /ttd/reverse-continue {cpu, max_frames}` |

## 9. Sound chip registers

A chip register breakpoint (`BRK_CHIPREG`, `core/src/debugger/breakpoints/chipregister.h`) stops the main CPU after
its OUT wrote a sound chip's register: the chip, one unit of it or any, a register or a range, and a value filter
(`value` / `vmask`, as for NextREG and events). It is the semantic form of a port breakpoint: `ay 7` is "the mixer",
whatever port pair, latch order or board the program reaches it through.

| Chip | Registers | Where it is reported |
| :--- | :--- | :--- |
| `ay` | 0-15 | AY / YM2149: the 128K's and TurboSound's (units 0-1), the Next's three (0-2), the Fuller box; the SSG of a YM2203 (TS-FM, MultiSound) |
| `fm` | #10-#FF | the FM part of a YM2203 (TS-FM, MultiSound; units 0-1) |
| `saa` | 0-#1F | SAA1099 (MultiSound) |
| `opl4` | #000-#1FF | MoonSound OPL4 FM: bank 1 as #100-#1FF |
| `opl4wave` | 0-#FF | MoonSound OPL4 wave part (while NEW2 is set) |
| `dac` | 0-3 (the channel) | Covox / SounDrive, the MultiSound's SounDrive; the value is the sample |
| `cbl` | 0-1 | the Sprinter's Covox Blaster: 0 the data (code #88, ports #FB / #4F: the DAC with the ring off, the ring's next entry with it on; the accelerator's copies into page #FD), 1 the control (code #89, port #4E: bit 7 the ring, 6 stereo, 5 16-bit, 4 the INT, 3-0 the rate) |

- **Cost.** A chip reports only while `EmulatorContext::chipRegisterWatch` is set: the main CPU's breakpoint manager
  sets it while an active chip register breakpoint exists. Otherwise one predictable branch per OUT to a chip.
- **What is not a program's write.** A snapshot load, a reset or a tool's access (`toolAccessActive`) writes the
  registers without the port path and is not reported; nor is a write during a time travel replay.
- **The stop.** The access is `chip_register`, the address the register (`BreakpointHitKind::ChipRegister`).
- **Taps.** A script callback taps the same writes without stopping: `on_tap({chip = "ay", reg = 7})` (Lua),
  `emu.on_tap(fn, "chipreg", 7, chip="ay")` (Python), with `to`, `unit`, `value` / `vmask` and a condition. A tap
  hears the writes out of the debug mode too; the hit's `kind` is `chip_register`, `address` the register, `value` the
  byte, `arg` the unit, `event` the chip ([script callbacks](../../../features/script-callbacks.md#machine-events-and-chip-registers)).

| Plane | Chip register breakpoint |
| :--- | :--- |
| CLI | `bchip <chip> <reg>[-<end>] [--unit N] [--value V [--vmask M]] [--hits ...] [note]` |
| Lua | `bp_chipreg(chip, reg, {to=, unit=, value=, vmask=, hits=})` |
| Python | `emu.bp_chipreg(chip, reg, end=, unit=, value=, vmask=, hits=)` |
| MCP | `control_execution` `bp_add` `type` `chipreg`, `chip`, `address`, `address_end`, `unit`, `value`, `value_mask` |
| REST | `POST /breakpoints {type: "chipreg", chip, address, address_end, unit, value, value_mask}`; the listing has `chip`, `unit` |
| WebSocket | the REST route as a `call` |

### The ZX Next's machine (platform-debugging P5)

- **DMA.** The zxnDMA drives the CPU's address bus, so its memory reads and writes go through the main CPU's
  watchpoints on CPU addresses and on pages (`wp 0xE000 w`, `wp 0x0005 w --page bank8k33`), in debug mode with `breakpoints` on, as for the CPU. The stop's
  access is `dma_write` or `dma_read`, its address the CPU address. In the emulator's own run the machine parks after
  the DMA's byte, mid-transfer; a direct step ends after its instruction, the transfer going on (each byte counted).
  The DMA's port cycles are port accesses: port breakpoints see them as `port_out` / `port_in`.
- **Events.** On the main CPU, `bevent <kind>` and its plane forms (the table above): `cpu_int` (value: the source,
  0 line, 1-2 UART RX, 3-10 CTC 0-7, 11 ULA, 12-13 UART TX, #FE spurious; the detail the IM2 vector), `cpu_reti`,
  `cpu_nmi` (0 M1 button, 1 drive button, 2 I/O trap, 3 other; bit 7 when the machine refused it), `cpu_retn` (0 none,
  1 Multiface, 2 DivMMC), `machine_reset` (0 soft, 1 hard), `divmmc_map` (0 RST, 1 NMI, 2 #3Dxx, 3 ROM 3 routine; the
  detail the fetch address), `divmmc_unmap` (1 the #1FF8 exit, 2 RETN, 3 disabled), `esxdos_call` (the call byte; the
  detail the return address; the DivMMC entry at #0008 or the esxDOS mode's trap), `zxndma_start`, `zxndma_done`
  (1 the end of the block, 0 disabled or reset).
- **Cost.** The machine tells its events only while `EmulatorContext::machineEventWatch` is set (an active event
  breakpoint on the main CPU); the DMA checks the CPU's debug mode once per byte (and the `breakpoints` feature on the way to the manager).
- **DivMMC and Multiface pages.** Their memory sits in the system area of the Next's SRAM (ROM pages 0-15), and a
  page breakpoint names it by its device: `divmmcrom` (the DivMMC's 8K ROM, ROM page 4), `divmmc0`..`divmmc15` (its
  8K RAM banks, the halves of ROM pages 8-15), `mfrom` and `mfram` (the Multiface's 8K ROM and RAM, the halves of
  ROM page 5). The address gives the offset in the 8K bank (`& #1FFF`): `wp 0x2000-0x3FFF w --page divmmc3` stops
  on writes to bank 3 in slot 1, or in slot 0 with MAPRAM. The listing shows the same names; REST carries them as
  `{kind: divmmc, page: 3}` or `{kind: divmmcrom}`. Other machines refuse them. A write to a read-only view (the
  DivMMC ROM, bank 3 under MAPRAM, the Multiface ROM) still hits a write watchpoint on that page: the CPU wrote
  there, the memory kept its byte.
- **Taps.** A script callback taps the machine's events without stopping (every machine's: these, TS-Conf's,
  the Sprinter's, the floppy controller's): `on_tap({event = "cpu_int", value = 11})` (Lua),
  `emu.on_tap(fn, "event", event="cpu_int", value=11)` (Python). A tap hears them out of the debug mode too; the hit's
  `kind` is `machine_event`, `value` the event's byte, `arg` its detail ([script callbacks](../../../features/script-callbacks.md#machine-events-and-chip-registers)).

### TS-Conf (platform-debugging P6)

- **DMA.** The TS-Conf DMA works on physical RAM (word addresses, no CPU address), so only the watchpoints tied to a
  page see it: `wp 0x0005 w --page ram20` stops on the DMA's write of physical #50005. Reads of the source (and the
  blitters' reads of the destination) hit read watchpoints on the page. The stop's access is `dma_write` /
  `dma_read`, its address the offset in the 16 KB page. Checked once per byte while the CPU is in debug mode with `breakpoints` on, as the CPU's accesses are. CRAM,
  SFILE, SPI and IDE are not RAM: their side of a transfer has no watchpoint.
- **FMaps.** A write into the register part of the FMaps window (+#400+n) is `OUT (n << 8 | #AF)`: a port breakpoint
  on that port stops on it (`bport 0x0FAF o` sees `LD (#C40F),A` with FMaps at #C000) as on the OUT.
- **Beam.** `BRK_BEAM` works on TS-Conf: the line is 0..319 of the 320-line raster, `hc` the CPU tact in the 224-tact
  line (3.5 MHz, whatever the turbo). The engine looks after every step while a beam breakpoint is active
  (`EmulatorContext::beamWatch`); the stop is after the instruction that passed the place.
- **Events.** `cpu_int` (value: int_sel, 0 frame, 1 line, 2 DMA, 3 wait port, #FE none pending; the detail the vector
  #FF / #FD / #FB / #F9), `tsdma_start` (value: the device, DMA_CTRL bits 7 and 2-0), `tsdma_done` (1 the end with
  the DMA INT, 0 aborted by a new DMA_CTRL).

### The Sprinter (platform-debugging P7)

- **Accelerator.** The CPU's own access is the first one of a block operation; the PLD repeats it (`LD C,C` fill,
  `LD L,L` copy, the vertical modes, `LD H,H` double). The repeats go through the main CPU's watchpoints on the CPU
  address and on the page its window shows, in debug mode with `breakpoints` on: the stop's access is `accel_write` / `accel_read`, its
  address the CPU address. The operation runs to its end; the machine parks after the byte (a direct step ends
  after the instruction).
- **Z84C15.** `cpu_int` names the source of the chip's daisy chain, then the board: 0-3 CTC 0-3, 4-5 SIO A / B,
  6-7 PIO A / B, 8 the PLD's /INT (frame, keyboard); the detail is the vector. `cpu_reti` the source whose service
  ended (8: none on the chip).
- **PLD codes.** `pld_read` / `pld_write` stop on a port the PLD decodes, by its internal code from the port table
  (`bevent pld_write --value 0xC2` stops on every border write whatever port the table maps to it); the detail is the
  port. The Z84C15's own ports have no code.
- **Journal.** `pld_event` fires with the PLD journal's events, journal on or off: the value is the kind, in this
  order: 0 `reset`, 1 `ctrl_alt_del`, 2 `f12`, 3 `pld_load`, 4 `pld_configured`, 5 `clock`, 6 `port_7ffd`,
  7 `port_1ffd`, 8 `frame_lines`, 9 `all_mode`, 10 `hold`, 11 `rgmod`, 12 `cnf`, 13 `isa_stall`; the detail is the
  event's value.

### The floppy controller (platform-debugging P8)

Every machine with a WD1793 (the Beta 128 interface and the boards that carry one) reports these events on the main
CPU (the +3's uPD765 too: its differences follow the list):

- `fdc_command` when the controller accepts a command (a write to the command register while it is not busy, or a
  Force Interrupt): the value is the command byte, the detail `track << 8 | sector` from its registers. The stop comes
  after the CPU's OUT. `bevent fdc_command --value 0x80 --vmask 0xE0` stops on every Read Sector, so a TR-DOS boot
  stops on its first sector read with the track and sector in the detail.
- `fdc_done` when a command ends (BUSY cleared, INTRQ raised): the value is the status register, the detail the
  command byte. `--value 0x10 --vmask 0x10` stops on a Record Not Found.
- `fdc_step` on every step pulse that moves the head (RESTORE, SEEK, STEP, STEP IN / OUT; outward at cylinder 0 too,
  where the head knocks the stop): the value is the direction (1 in, toward higher cylinders; 0 out), the detail the
  drive in bits 8-9 and the head's physical cylinder after the pulse in bits 0-7. A SEEK from 0 to 3 is three of them.
- `fdc_crc_error` when a command ends with CRC ERROR (status bit 3: a Type I verify, READ ADDRESS, READ SECTOR, WRITE
  SECTOR), `fdc_rnf` when a READ ADDRESS / READ SECTOR / WRITE SECTOR ends with RECORD NOT FOUND (status bit 4; a Type I
  command's bit 4 is SEEK ERROR, not told here). Both come at the command's end, just before its `fdc_done`, once per
  command: the value is the command byte, the detail `track << 8 | sector` (for `fdc_rnf` the sector it looked for).
  `bevent fdc_rnf` stops on a protection's missing sector without filtering every `fdc_done`.

The +3's uPD765 reports the same kinds; where its values differ from the WD1793's:

| Kind | When (uPD765) | Value | Detail |
| :--- | :--- | :--- | :--- |
| `fdc_command` | the command's last byte came (the command runs) | the first command byte | HD US1 US0 (the second byte's bits 2-0) << 8 \| the third byte (C of a read / write / scan, NCN of SEEK, N of FORMAT TRACK; 0 for a two-byte command); -1 for SPECIFY and SENSE INTERRUPT STATUS, which have no unit byte |
| `fdc_done` | the result phase begins | ST0 (ST3 of SENSE DRIVE STATUS, #80 of an invalid command) | the first command byte |
| `fdc_step` | a SEEK or RECALIBRATE that moved the head ends | 1 in, 0 out | the unit the command named (bits 8-9; units 2 / 3 are drives 0 / 1 on the +3) and the drive's physical cylinder after the seek |
| `fdc_crc_error` | a data command's result has ST1 DE (a CRC error in the ID or the data field; ST2 DD: the data field) | the command byte | ST1 << 8 \| ST2 |
| `fdc_rnf` | a data command's result has ST1 ND (no such sector) or MA (no address mark; ST2 MD / WC / BC say more) | the command byte | ST1 << 8 \| ST2 |

- SPECIFY, SEEK and RECALIBRATE have no result phase and no `fdc_done`: a seek's end is the next SENSE INTERRUPT
  STATUS's `fdc_done` (ST0 with SE).
- The model moves the head in one jump when the seek's time is up, so a seek is one `fdc_step` (a SEEK from 0 to 3 is
  one, the WD1793's is three); a seek to the cylinder the head is on is none.
- The controller has no clock of its own in the emulator: it runs its deadlines when the CPU touches its ports
  (#2FFD, #3FFD) or the motor (#1FFD), so the step, the errors and the result phase are told at the CPU's first access
  after they happened, and a stop comes after that IN or OUT. +3DOS polls the main status register all the time, so
  that is at most a few T-states late.

### The tape

The tape deck reports its blocks on the main CPU, every model:

- `tape_block_start` when the head enters a block with a signal (its first pulse begins), `tape_block_end` when the
  block's last pulse, its trailing pause included, has gone under the head, or the deck parked in that pause because no
  loader listened. The value is the block's kind (0 header, 1 data, 2 custom, 3 tone, 4 pulse stream: the catalog's
  `kind`), the detail its index. Control entries (TZX `$20`-`$2B`) have no signal and are not told. A block the deck
  rewound to its pilot because the loader went quiet starts again when the loader listens again.
- `tape_end` when no block with a signal is left: the value 0 when the signal ran out, 1 when the fast load took the
  last block; the detail the tape's block count.
- The fast load (the ROM's LD-BYTES trap) takes a block whole: its `tape_block_start` and `tape_block_end` come at once,
  at the trap.
- The signal path queues the events while it moves the head and tells them when the head stands, so a stop never
  parks the machine in the middle of the deck's state.

### The border and the video mode

- `border_change` when a port write gives the border another color: #FE on every model, and the Scorpion's #FF
  alias. The value is the new color as the screen latches it (with the bright bit on a machine with a 16 color
  border, the Pentagon 2.666), the detail the old one. A write of the color the border already has is not told: beeper
  sound and tape saving write #FE thousands of times a frame with the same border, and a port breakpoint on #FE
  (`bport`) already stops on every write. A change is what "who turns the border red" asks.
- On TS-Conf the border is drawn from its BORDER register, an 8-bit palette (CRAM) index, and `border_change` follows
  that register whichever port wrote it: a register write through #nnAF (register #0F, `OUT (#0FAF)`) sets the index
  as written, a #FE write sets it to PAL_SEL << 4 | the color (PAL_SEL as latched at the line start). The value is the
  new index, the detail the old one; a write that leaves the index as it was is not told (a #FE write of the same
  color under another PAL_SEL is a change).
- `video_mode` when the screen switches its video mode, wherever the switch is decided (Screen::DetectRaster): a port
  write that re-detects at once (#EFF7 on the Pentagon 1024 and the ATM3, #xx77 on the ATM 7.10 and the ATM3, the
  #FE address latch on the ATM 4.50, #DFFD on the Profi, the GMX ports, TS-Conf's VConfig), or the frame start's
  re-detection. The value is the new mode, the detail the old one (VideoModeEnum, `core/src/emulator/video/screen.h`:
  3 Pentagon 128K, 4 Pentagon multicolor, 5 Pentagon 16 colors, ...). A TTD restore or a state transfer that
  re-detects the mode tells nothing: they are not the machine.
- The ZX Next and the Sprinter keep one VideoModeEnum (M_NEXT, M_SPRINTER) and tell `video_mode` by a code of their
  own, one meaning per machine, compared at each frame start (the screen's re-detection): a switch is told at the first
  frame start after it, and a switch and back inside one frame (a copper split, a raster effect) is none. The value is
  the new code, the detail the old one. A change made while nothing watched the machine's events is not told late.

  The Next's code is its layer setup (ScreenNext::ModeCode); scrolls, palettes, clip windows, the layer order and the
  sprites are not part of it:

  | Bits | Meaning |
  | :--- | :--- |
  | 1-0 | the ULA layer: 0 the standard screen (either display file), 1 Timex hi-colour, 2 Timex hi-res (port #FF / NR #69 bits 2:0; none on the shadow screen), 3 LoRes (NR #15 bit 7); 0 while the ULA is off |
  | 2 | the ULA off (NR #68 bit 7) |
  | 3, 4 | the tilemap on (NR #6B bit 7); its 80 x 32 mode (NR #6B bit 6), only with bit 3 |
  | 5, 7-6 | Layer 2 on (port #123B bit 1 / NR #69 bit 7); its resolution (NR #70 bits 5:4: 0 256 x 192, 1 320 x 256, 2 640 x 256), only with bit 5 |

  The Sprinter's code is the picture's kind (ScreenSprinter::ModeCode), the summary the GUI status bar shows
  (SprinterPicture): bits 2-0 the dominant kind of the 40 x 32 picture squares in the mode page RGMOD selects (0
  graphics 320, 1 graphics 640, 2 text 40, 3 text 80, 4 Spectrum, 5 border only, 6 blank), bit 7 more than one content
  kind. The mode bytes are video RAM, written by plain memory writes, so a change of a square's mode is seen at the
  frame start like an RGMOD write. The Game configuration's picture is graphics 320 (0). While the machine's events are
  watched the Sprinter classifies the 1280 squares once a frame.

### The CPU's interrupts (every model)

The CPU itself reports the interrupts it takes and the returns from them, on every model, apart from the interrupt
controllers' `cpu_int` / `cpu_reti` above (which name a source and exist where a controller does):

- `int_accept` after the acknowledge of an INT or an NMI: PC is the handler, SP the slot of the pushed return
  address. The value is the kind: the INT's mode 0-2, 3 an NMI; the detail the acknowledge's T-states (13 for IM 0 / 1,
  19 for IM 2, 11 for an NMI, plus any wait), so it began at the hit's T minus them.
- `int_return` at the end of the RET, RETI or RETN that pops that slot: the hit's T is the start of the interrupted
  instruction, the value the kind of the interrupt, the detail the return address. A return of a call inside the
  handler pops a lower slot and is not one. Nested interrupts pair innermost first.
- The CPU keeps the open interrupts (up to eight) only while an event breakpoint or tap is armed; a handler that leaves
  without a return (a new stack, a jump out) is dropped when the stack passes its slot. A machine on its own CPU
  engine (the ZX Next, the Sprinter) decodes the return after the engine ran it, as the profile analyzer does.

Exact section timing with interrupts excluded needs both: the time between them is the handler's, contention and
waits included. The section timer below uses them.

### The event-kind catalog

A front end or an agent discovers the kinds instead of knowing their names: core `EventKinds::Catalog`
(`core/src/debugger/breakpoints/eventkinds.h`) lists every `GSCardEvent` and every `SoundChipKind`, and whether each
can fire on this machine. An event row: `name`, `id`, `cpu` (the default CPU of `bevent`: `gs` for the card's kinds,
`main` for the others), `side` (`card`, `host`, `machine`), `fires`, `requires` (what it needs, for people),
`description`, `value` and `arg` (what the hit's value byte and arg carry; absent when nothing). A chip row: `name`,
`id`, `first` / `last` (the register range), `fitted`, `units`, `description`.

| A kind fires with | Kinds |
| :--- | :--- |
| a General Sound / NeoGS card running its Z80 (the GS slot; the ZX-MultiSound's: cpu `ms`) | `int`, `nmi`, `reset`, `page`, `card_command`, `card_data`, `card_reply`, `dac_fetch` |
| a NeoGS card | `clock_change`, `dma_start`, `dma_done`, `gscfg0` |
| any General Sound (the lightweight player too) | `host_command`, `host_data`, `host_reply` |
| the ZX Spectrum Next | `cpu_nmi`, `cpu_retn`, `machine_reset`, `divmmc_map`, `divmmc_unmap`, `esxdos_call`, `zxndma_start`, `zxndma_done` |
| the Next, TS-Conf or the Sprinter / the Next or the Sprinter | `cpu_int` / `cpu_reti` |
| TS-Conf | `tsdma_start`, `tsdma_done` |
| the Sprinter | `pld_read`, `pld_write`, `pld_event` |
| a floppy controller: a WD1793 / WD1772 (Beta Disk with TR-DOS, MGT +D / DISCiPLE) or the +3's uPD765 | `fdc_command`, `fdc_done`, `fdc_step`, `fdc_crc_error`, `fdc_rnf` |
| every model | `int_accept`, `int_return`, `tape_block_start`, `tape_block_end`, `tape_end`, `border_change`, `video_mode` |
| a bus analyzer with its checks on (the main CPU's buses) | `bus_finding` (value: the rule's number, 6 `dma_collision`, 10 `dma_register_while_busy`; at the instruction that did it) |

A chip is fitted as its report says: `ay` (an AY of the machine or TurboSound, the Next, a MultiSound), `fm` (TS-FM, a
MultiSound), `saa` (a MultiSound), `opl4` / `opl4wave` (MoonSound), `dac` (a Covox / SounDrive, a MultiSound; not the
machine's own DAC), `cbl` (the Sprinter). The table has one row per kind (`eventkinds.cpp`, `{kind, scope, description,
value, arg}`), in `GSCardEvent` order: a kind appended without its row fails `EventKindsTable.EveryKindHasARow`. The set
changes only with the machine's devices (a slot change makes a new instance, which the `instances` topic announces),
so the catalog has no topic of its own.

| Plane | The event-kind catalog |
| :--- | :--- |
| CLI | `bevent kinds` (`bevent list`): one kind a line, `+` / `-`, the default CPU, description, value, arg, then the chips |
| Lua | `event_kinds()` → `{available, events = {...}, chips = {...}}` |
| Python | `emu.event_kinds()` → `{available, events: [...], chips: [...]}` |
| MCP | `control_execution` `bp_event_kinds` (text: one line per kind, `+` / `-` and what it needs) |
| REST | `GET /api/v1/emulator/{id}/debug/event-kinds` |
| WebSocket | the REST route as a `call` |

## 10. Section timing

`SectionTimerAnalyzer` (`core/src/debugger/analyzers/sectiontimer/`, analyzer id `section-timer`) measures how long
code sections take while the machine runs at full speed: exec taps on the markers (an entry and one or more exits per
section) and on `int_accept` / `int_return`, no stop per marker, no script. The commands on every plane are in
[command-interface §5.5c](../control-interfaces/command-interface.md#55c-section-timer); a worked example with a
demo is `data/examples/01-section-timing` (`profile_sections.py --native`); the agent recipe is
[`.recipe/analysis/section-timer-markers.md`](../../../../.recipe/analysis/section-timer-markers.md).

- **On demand.** The feature `sectiontimer` (alias `st`, off by default, not saved in `features.ini`) gates the timer.
  Off: a start or a marker edit is refused on every plane naming the feature (REST 409), nothing is armed, the
  timer holds no memory. Switching it on starts the timer with the default markers and answers which opcode markers
  are on (or why none); switching it off stops the timer and frees its sections, passes, stack words and statistics.
- **Marker pairs.** Two kinds, side by side in one timer:
  - *Address pairs*: an entry address and one or more exits (labels or numbers).
  - *Opcode markers*: the code marks itself with an `LD r,r` of one register, a no-op on the Z80. By default
    `op1` = `LD B,B` (#40) start / `LD C,C` (#49) end and `op2` = `LD D,D` (#52) / `LD E,E` (#5B); a spec may name
    its own pairs from #40 #49 #52 #5B #64 #6D #7F (each opcode once) or leave them out (`opcodes: false`). They are
    on unless the spec turns them off. **Sprinter** (its PLD accelerator takes `LD r,r` of one register as commands)
    and **ZX Spectrum Next** never get them: asking for them there is refused with the reason; address pairs work.
  - Opcode detection: when opcode taps are armed (`BreakpointManager::SetOpcodeTaps`, bit `kExecOpcodeTaps` of
    `hasExec`), the instruction-start check the exec taps already run (`HandlePCChange` / `HandlePCTaps`, the
    `execTapHold` branch of both the native step and `EngineStep`) reads the opcode at PC side-effect-free from the
    current mapping and looks it up in a 256-entry table; silent in a TTD replay and a tool's access, on a halted CPU
    and on the step on from a stop at that instruction. Main Z80 only.
  - Where an opcode marker and an address marker meet on one instruction, both are applied in nesting order (the
    exits of the innermost open passes first, then the entries), so equal bounds of the two kinds nest cleanly.
- **Live edits.** The pairs can be listed, added, changed and removed one at a time, and the opcode markers switched
  off and on, also while the timer runs: the CPU is held, the taps re-armed. An unchanged section keeps its
  statistics and passes; a changed or removed one loses them. Switching the opcode markers off keeps their pairs for
  switching them on again.

- **Time.** Global CPU T-states: `EmulatorState::cpu_t_states` (the closed frames, each at the scaled length it ran
  at; `Core::AdjustFrameCounters` adds one frame at a time) + T in the frame, read at the start of the marker's
  instruction, so a pass may cross frames and a speed change (a turbo or host speed change kept the frame count x the
  frame length at start of the old clock wrong; `frame_t` brings that clock back). The counter is monotonic: a reset
  or a TTD restore does not move it back. Gross = exit minus entry; net = gross minus the interrupts accepted inside the pass, each
  from the start of its acknowledge to the end of the return that pops its slot (the acknowledge, a `JP` in the
  vector table, the handler, its `RETI`, contention and waits). An interrupt is charged to every pass open at its
  acceptance that is still open at its return.
- **Periods, budgets, percentiles** (inspeccy-borrowings F3). A section with no exit (`name=ENTRY:`) is a period:
  each visit of its entry closes the previous turn and opens the next. A period nests in nothing: another section's
  exit or re-entry does not end its turn (a section with the same entry, the ISR timed both ways, works in either
  order). Each section has a budget (`@T` in its text, else the frame as the machine runs it when the pass closes; a
  period's default adds the INT window, `intlen`, since a loop paced by the interrupt starts each turn somewhere
  inside the window); `over_budget` counts the passes over it (one compare
  per pass), `budget_t` is the budget the last pass met. The median and p95 (gross and net, nearest rank) are
  computed when the results are read: every kept pass's times are copied under the lock and ranked out of it with
  `std::nth_element` (O(capacity); the Qt pane's page reads skip it). `percentiles.basis` is `all` while the ring
  holds every pass of the section, else `last`. `max_tstate_abs` is the worst pass's start on the timer's clock. An
  Inspeccy span statistics file (`spans_file`) is translated into section texts (`SectionsFromInspeccySpans`); a
  page-qualified location is refused, and the result's `notes` says that a second visit to a span's start restarts
  the pass here where Inspeccy keeps it open.
- **Pairing.** An entry pushes a pass. An entry of a section still open drops the open pass and the passes above it
  (it left without its exit); `recursive` nests instead. An exit closes the innermost open pass of its section and
  drops the passes above it; an exit with no open pass is an orphan once the section was entered. An address that
  is both an exit and an entry closes first.
- **Results.** Per section count, min, max, average, net min / max / average, interrupted passes, the last pass and
  where the longest started; marker hits, orphans, dropped and open passes. Each pass records its section, start
  frame and T, gross, net, interrupts inside and SP at the start; `stack: true` adds the top 8 stack words at the
  start (a parallel buffer, nothing when off). The passes are a ring of the last `capacity` (100000 by default, at
  most 10000000), allocated as they come; the statistics count all of them, the answer says `passes_total`,
  `passes_kept` and `passes_overwritten`. A read pages them oldest first (`offset` / `limit`, 1000 by default, at most
  10000 a call). Read at any time, running or paused: the timer takes a lock per marker hit, a reader copies under
  it.
- **Stop on a slow pass.** A break condition `[net:]NAME<op>T` stops the machine at the exit of the pass that meets
  it, before the exit's instruction: the tap asks the breakpoint manager for a stop (`StopAtThisTap`), the hit then
  goes through `Emulator::OnBreakpointHit` as an execution breakpoint's would (a pause with the reason breakpoint on
  the emulator's run, the end of a direct run). Going on from there does not count the exit again. Like any breakpoint
  it stops the runs that honour breakpoints: the machine's own run, `steps`, `run_until` / `run_until_pc` with
  `breakpoints: true`; `run_frames` and the other runs that skip breakpoints measure and never stop, and record no
  stop (the tap asks `TapStopsHere` first).
- **Events.** `NC_SECTION_TIMER` (`SectionTimerPayload`): started, stopped, cleared, markers (a live edit), and
  break with the pass at a stop, posted out of the timer's lock; the WebSocket sends them as `section_timer_*` on
  `debug.events`.
- **Cost.** Off (the feature, or the timer stopped): nothing is armed, `execTapHold` is as without the timer, the
  instruction start has no extra work. With exec breakpoints and no opcode markers, one more bit test inside the
  branch already taken. With opcode markers on, every instruction start takes the tap branch and a side-effect-free
  read plus a table lookup. A marker hit is a tap: the instruction-start check the taps already need, a lock and a
  few stores. In
  POC 050 (`tools/poc/050-section-timing-taps`) the timer was within noise of no taps at all on the demo and on a
  marker hit 558 times a frame, 4.7x faster than the same timer in a Lua hook there; its passes matched the stepping
  reference exactly on the 48K and the Pentagon.
- **In the debuggers.** Both Qt debuggers have a **Section timer** side tab after Devices (unreal-qt's
  `SectionTimerPane` in `unreal-qt/src/debugger/`, eCat's `SectionTimerView`,
  [eCat README](../../../../debuggers/qt/README.md#section-timer)): the feature switch with Start / Stop / Clear and
  the state; the opcode markers' box and the core's explanation (off on a Sprinter or a Next); Stack words for the next
  Start; Add / Edit / Delete of pairs in an inline editor, a refusal in the core's words under it; the statistics a row
  a section (double click: the code where its passes start; the menu: the longest pass in time); the passes, the
  ring's newest 256, the page before when scrolled to the top, each with its start marker's address (double click:
  with a time-travel recording a `seek` to `frame` + `tinframe`, the moment the pass started, else the code at its
  start marker). Each section's start addresses get `; name: start, avg N T` in the main CPU's listing. A refresh reads the statistics and at most one page, only while the tab is in front (the stops, and at
  most five times a second while the machine runs), and again on `NC_SECTION_TIMER`; the reads never park the
  machine. eCat over the WebAPI uses `GET` / `POST section-timer` and `PUT feature/sectiontimer` without a session and
  never waits on the views' thread.
- **Limits.** The address markers are CPU addresses (a paged-out copy of the code at the same address counts too);
  an opcode marker counts wherever the code runs (also an `LD B,B` the program uses for its own ends); the main Z80
  only.

## 11. Import and export

`BreakpointIO` (`core/src/debugger/breakpoints/breakpointio.h`) writes the user's breakpoints of every CPU (the main
one and the sound card CPUs, `gs` / `ms`) to one JSON document and reads it back; every plane calls it, nothing else
parses the format.

```json
{"format": "unreal-ng-breakpoints", "version": 1, "breakpoints": [
  {"cpu": "main", "type": "memory", "access": ["exec"], "address": "0x8000", "condition": "A == 7", "group": "loop", "note": "main loop", "enabled": true},
  {"cpu": "main", "type": "memory", "access": ["read", "write"], "address": "0xC000", "address_end": "0xC0FF", "page": "ram5", "hit_mode": "at_least", "hit_target": 3, "enabled": true},
  {"cpu": "main", "type": "port", "access": ["in"], "address": "0x00FE", "port_mask": "0x00FF", "enabled": false},
  {"cpu": "main", "type": "keyboard", "key": "space", "on": "both", "enabled": true},
  {"cpu": "gs", "type": "memory", "access": ["exec"], "address": "0x0038", "stop": false, "hit_log": 10, "hit_log_keep": "last", "enabled": true}
]}
```

- **Entry.** `cpu`, `type` (`memory`, `port`, `nextreg`, `keyboard`, `beam`, `copper`, `magic`, `event`, `chipreg`)
  and what the kind needs: `access`, `address` / `address_end`, `page` (+ `page_offset`, `slot_only`), `port_mask`,
  `doors`, `value` / `value_mask`, `hc`, `opcode`, `key` / `on`, `event`, `chip` / `unit`; then `condition` (its
  canonical text), the hit policy (`hit_mode` + `hit_target`, left out for "every hit"), count-only (`stop: false`,
  `hit_log`, `hit_log_keep`), `group`, `note`, `enabled`. Addresses are written as hex text; an import takes a
  number or text (`0x8000`, `#8000`, `$8000`, `32768`). A field the format does not know is refused, so a misspelt
  one never drops silently.
- **Not kept.** Ids (an import gives new ones and answers them per entry), hit counts and hit records, the breakpoints
  the analyzers, adapters, step traps and taps own.
- **Scope.** `cpu` keeps to one CPU, `select` to a selection (§1; not an id: ids are not in the file). An export of a
  card CPU without its card is `cpu_unavailable`; an import skips the entries outside the scope (`skipped`).
- **All or nothing.** An import checks every entry in scope first (`BreakpointManager::ValidateSpec`, the checks of an
  add): a bad field or value, a range out of order, a condition that does not compile, a card CPU without its card
  (`cpu_unavailable`). One refusal and nothing changes; the answer lists each refused entry with its `index` and
  code (the shared code, or `invalid_argument` when they differ). Then, per CPU in one `Batch`, `replace` removes the
  scope's breakpoints first (`removed`) and each entry is added (`imported`, `ids: [{index, cpu, id}]`); an entry equal
  to an existing breakpoint merges into it (`merged`), as an add does.
- **TTD.** As `bp add`: an import while a recorded past is shown is not refused.

| Plane | Export | Import |
| :--- | :--- | :--- |
| CLI | `bp export <file> [--cpu C] [--select S]` | `bp import <file> [--replace] [--cpu C] [--select S]` |
| Lua | `bp_export([path][, {cpu=, select=}])`: no path answers the document as a table | `bp_import(table \| JSON text \| path[, {replace=, cpu=, select=}])` |
| Python | `emu.bp_export(path="", cpu="", select="")`: no path answers a dict | `emu.bp_import(dict \| JSON text \| path, replace=False, cpu="", select="")` |
| MCP | `control_execution` `bp_export` (`cpu`, `select`, `path`): the text carries the document | `bp_import` (`document` or `path`, `replace`, `cpu`, `select`): the text lists the ids or every refused entry |
| REST | `GET /breakpoints/export?cpu=&select=`; `POST /breakpoints/export {path, cpu, select}` writes a file | `POST /breakpoints/import`: the document, or `{document \| path, replace, cpu, select}`; 400 / 404 with `errors` |
| WebSocket | the REST routes as `call`s; an import is pushed as `breakpoints_changed` | the same |
