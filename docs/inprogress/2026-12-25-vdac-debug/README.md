# VDAC2 / VDAC4 debugging and profiling

Status 2026-12-27, finished (checklist [DONE.md](DONE.md), PLAN.md #130 retired): items 1, 2, 3, 4, 5, 6, 7, the callers of 1b,
`eve-replay --display-log` (1c) and the R-Type port's requests R1-R6 landed on master (eve-emu `gpu-render` `1af1410`
vendored on top of master's GPU drawing).
Owner's order: all seven items, one at a time, each with tests, quality and regression checks, committed
to the branch after a successful iteration.

## Why

A game port for VDAC2 / VDAC4 (R-Type) was profiled with what the core has: the CPU profile by instruction
([cpu-profile.md](../../emulator/analysis/cpu-profile.md)), the FT812 bus capture (`.evr`), the line budget, frame
stepping and memory reads. That covered about 80 % of the work. The agent wrote the rest as scripts of its own on top
of `.evr` files and screenshots. This plan moves that rest into the core, on every automation plane, so the next
port needs none of it:

| # | Missing | The agent's workaround | Value |
|---|---|---|---|
| 1 | FT812 display log: which list each scan shows, how long it was held, when its swap was asked for | `.evr` parsers (`evr.py`, `held.py`) | very high: every finding on stutter and waves came from it |
| 2 | The shown list's contents: commands, vertices, translations, CALL expanded | `scroll.py`, `wave.py` | very high |
| 3 | Waits apart from work: DMA polling, `REG_DLSWAP`, the coprocessor FIFO. `frame_cost` sees only HALT | by hand from markers | high: a wait looks like work |
| 4 | Two builds compared at equal game progress, not equal time: `run_until` cannot read a physical page | `rate.py`, `ratecmp.py` | high |
| 5 | A write into `RAM_G` under the list being shown | `hazard.py` | medium |
| 6 | TS-Conf cache misses per instruction | from average T-states | medium |
| 7 | The picture of frame N of an `.evr` (eve-replay gives hashes only) | screenshots frame by frame | convenience |

## Where it goes

Both boards host the chip through `EveHostCard` (`core/src/emulator/platforms/tsconf/evehostcard.h`): VDAC2 directly
on the Z-Controller SPI, VDAC4 through the ESP's job (`Vdac4Board`). `Vdac2Control` finds the card on either
(`PortDecoder_TSConf::GetEveCard`), so the FT812 items live there and serve both. The library (eve-emu) is the
owner's separate repository, vendored as is except the VDAC4 profile
([VENDORED.md](../../../core/src/3rdparty/eve-emu/VENDORED.md)): library API changes are made in eve-emu by its own
session and vendored here, never patched in the copy.

## Items

### 1. Display log

A ring of the FT812's display events while the log is on (off by default, a null observer when off):

- **swap requested**: clock, the machine frame and T, the Z80 PC, mode (line / frame), source (host write of
  `REG_DLSWAP` or the coprocessor's `CMD_SWAP`);
- **swap applied**: clock, the FT812 frame and line it landed at, whether the list changed, the list's id;
- **scan**: per FT812 frame, the list(s) it showed (two when a line swap landed mid-frame) and how many frames the
  list has been held.

Needs a swap observer in eve-emu (asked of the eve-emu session 2026-12-25: `EveSetSwapObserver`, events at
`RequestSwap` / `ApplySwap`). The same log from an `.evr` offline in eve-replay (`--display-log`).

Done (eve-emu b98ed81 vendored, the VDAC4 `ApplySwap` merged by hand): `EveDisplayLog`
(`core/src/emulator/platforms/tsconf/evedisplaylog.h`), a ring with totals the card fills from the observer while
`displaylog start` has it on; the verb on every plane ([display-log.md](../../emulator/analysis/display-log.md)).
Instead of an entry per scanned frame, each changed apply says how many FT812 frames the list before was shown
(`held`, a histogram in the totals) and a line swap inside the visible lines is `mid_frame`: the same facts without
60 entries a second. The machine's time of an event comes from the card's clock-to-raster anchor (set at each
advance chunk while on); `Vdac2DisplayLog_Test.TheApplyIsAtTheTactOfTheSwapInterrupt` checks it against the SWAP
interrupt's tact. R-Type VDAC2: 117 frame swaps in 300 machine frames, all changed, held 3.09 FT812 frames on average
(1..7), the request waiting up to one FT812 frame for the frame event.

1b. The callers: the request's PC is the game's shared SPI routine (`#C17B`). Done: the shadow call stack of `waits`
moved into `ShadowCallStack` (`core/src/debugger/shadowcallstack.h`, `PollMonitor` keeps its API over it); the card
hooks one to the Z80 while the log is on (a flow listener: nothing while off) and keeps the innermost three calls
with a request's PC and with each `RAM_G` writer's (`callers` in the report, ` < #C0F9 < #069F RAM 8` in the text).
R-Type: all 104 requests with a PC come from `#C0F9` < `#069F`; the hazard writers `#2D1E` from `#29E7` < `#C03E`
< `#0685` (the DMA bursts' path too) and from `#2805` < `#2760` < `#C905`. Tests: the request and the hazard tests
of `Vdac2DisplayLog_Test` drive the calls through the Z80's flow events. 1c: `eve-replay --display-log` (the same
log from an `.evr` offline), eve-emu `17f681c`, landed.
A/B with the log off (R-Type VDAC2, the wall time of `run_frames 1500` after a 200-frame warm-up, 12 runs ABAB BABA,
macOS build host at load 59 -> 41; base cc50b60aa): minimum -1.0 %, B slower in 6 of 12 pairs: noise (the advance
gained two tests of a flag, the chip a null observer test per swap).

### 2. Display list contents

- **2a**: the active or pending list as the chip walks it: from word 0, `CALL` / `RETURN` / `JUMP` and `MACRO`
  followed, up to `DISPLAY`; per step the index, the word, its text (`EveDisassemble`), the call depth and the state
  in effect: for a vertex its final position (format and translation applied), the handle, the cell, the bitmap
  transform and the handle's source, layout and size (a vertex inside a CALLed subroutine is where the scroll analysis
  needs it). The walk is the library's own (`EveWalkDisplayList` over its state-only line executor, asked of the
  eve-emu session), not a second state machine on the host that could drift from it. Every plane:
  `Vdac2Control::GetDisplayList`, WebAPI `GET /vdac2/display_list`, MCP, CLI, Lua, Python.
  Done as the `list` operation of `displaylog` (every plane at once, and 2b lands in the same log): `EveHostCard::
  WalkDisplayList` (eve-emu 88cb56c vendored with b01ea45), the chip and the TS-Conf engine brought up to the CPU
  first (the card's "now" is the engine's accounted position, a port access behind otherwise);
  `Vdac2DisplayLog_Test.TheWalkFollowsCallsAndPlacesTheVertices` (a translate inside a CALL moves the vertices
  there and after the RETURN). R-Type's shown list: 193 steps, 102 vertices, a JUMP over words 5..120.
- **2b (after 1)**: the list of any logged scan: the log keeps each distinct list once (by content hash), so the list
  shown in frame N decodes as in 2a.
  Done: each apply copies `RAM_DL` (trailing `DISPLAY` words cut) and `REG_MACRO_0` / `1` into the log, once per
  distinct contents, kept while an event in the ring refers to it (256 MB cap); `displaylog list frame=N` /
  `event=N` walk it with eve-emu's `EveWalkDisplayListWords` (`3ff6dbf`, vendored with the `gpu-render` tip `b602dad`
  on top of master's GPU drawing). The copy,
  not a walk, at the swap: a walk there waits for the renderer thread at every swap. The handles a kept list's vertex
  reports are the drawing's current ones. `EveDisplayLog_Test.EachDistinctListIsKeptOnceWhileTheRingRefersToIt`,
  `Vdac2DisplayLog_Test.AnEarlierFramesListWalksAsItWasShown`. R-Type VDAC2, 300 frames logged: 135 distinct lists
  kept (115.5 KB); `list frame=1879` found the apply that showed it (event 118) and walked its 219 words to 168
  steps, 87 vertices.

### 3. Wait accounting

`frame_cost` splits the active time into work and waits. A wait is one poll loop: reads of one status by the same
instruction (PC and page), no further apart than twice the loop's period (learned as the shortest interval) and
`max_gap`, that did not change, up to the read that sees the change. The first rule (any two close reads of a status)
counted the work between two R-Type DMAs as wait, since the next transfer's setup reads the idle `DMA_STATUS` again:
7.1 % at `max_gap` 4096, 3.3 % at 1024; with the loop rule 3.5 % and 3.3 % (the 41 T loops at three PCs). The
statuses: the FT812 registers (`REG_DLSWAP`, `REG_CMD_READ`,
`REG_CMDB_SPACE`, `REG_INT_FLAGS`, ...: decoded from the card's SPI transactions), the TS-Conf registers (`DMA_STATUS`
#27AF), on VDAC4 the ESP link's RDBUF markers, ports the user names. Per frame and per status, with the PCs
([waits.md](../../emulator/analysis/waits.md)). `PollMonitor` (`core/src/debugger/waits/`), owned by DebugManager, in
`EmulatorContext::pPollMonitor` only while on; the `waits` verb on every plane. The report gives each PC with its
physical page and a label of that page only (`LabelManager::CodeWhereOnPage`): R-Type's loops in RAM at #0000 had
been named after the 48K ROM's labels there.

Found on the way: `frame_cost` counted no HALT time at all since the frame rollup went missing (the plain HALT path
never added to `tstates_halted_current`, and nothing rolled it up per frame): restored in `Z80` (the halted fetch and
the idle fetches run in one go) and `Core::AdjustFrameCounters`; `HaltedIdle_Test` checks per step = in one go. The benchmarks build was broken on master
(`scorpionpagingbenchmark.cpp` lost `PortDecoder` with an include cleanup): fixed.

Follow-ups after the landing (the three gaps the item 3 / 6 report named):

- `frame_cost` on the instruction engines (Sprinter's Z84C15, the Next's Z80N) counted no HALT time: the halted step
  went through the engine, past the native HALT path. Now `Z80::EngineStep` books a halted step's T-states (the
  engine's idle cycles in one go included); `Z84C15Engine_Test` / `Z80NEngine_Test` `HaltedCyclesCountAsIdleTime`, and
  the long `SprinterIdleCycles_Test` checks per step = in one go.
- The callers of a status read: `waits` keeps a shadow call stack from the CPU's CALL / RST / RET while on, and each
  reading instruction is kept with its innermost three open calls. `Z80::AddFlowHook` / `RemoveFlowHook` let the CPU
  time profile and the wait accounting listen at once (one listener: its own hook, more: a fan-out; the storage last
  in `Z80`, see the A/B). R-Type: the FT812 coprocessor wait is one loop called from #2DE5 (RAM 8); the other reads of
  `REG_CMD_READ` / `REG_CMDB_SPACE` come from a dozen call sites once each, which the PC-only site had counted as
  wait (83 456 T, now 19 430 T).
- Labels by page in `irq` (events and the places pulses were lost), `peephole` and the profile's instruction table:
  `LabelManager::CodeWhereOnPhysPage`, the same rule as `waits` (`IntDiagnostics_Test.ReportLabelsGoByThePage`).

A/B (`BM_HostFrame_` + `BM_NextFrame_Plain`, LTO, macOS build host, base d3dbba052): 20 rounds of all, then 40 of
Pentagon / 48K / Sprinter / Next. The first build put the listener array in the middle of `Z80`: Pentagon_Fast
+3.3 % minimum, 15 of 20 pairs slower (no code of its path changed: the members after it moved). With the array last
(load 99 -> 39): minima -1.1 .. +1.0 %, paired -1.1 .. +2.0 %, pairs slower 6..14 of 20 (Pentagon_Fast +0.8 %,
Sprinter +1.0 %, the Next 0.0 .. -0.7 %): noise. The benchmarks build was broken on master again
(`sprintervideoram_benchmark.cpp`: the INT mode listener takes a `uint32_t` now): fixed.

### 4. Physical memory in conditions

`PM(page, offset)` and `PW(page, offset)` in the condition language (`breakpointcondition.cpp`): `run_until`,
breakpoint conditions, watches, on every machine. Then `tools/profiling/progress/progress.py`: records the counters a user names
(page, offset, size) while a build runs and compares builds over the span of progress they share; machine time from
`frame_cost`'s new `frame_seconds` (the frame's length at any turbo: `frame_tstates` counts the current clock's
T-states, 4 times as many at 14 MHz).

### 5. RAM_G write hazard

An event when the host (SPI) or the coprocessor writes `RAM_G` bytes the shown list reads while it is shown, with the
Z80 PC. Needs the ranges a list reads from eve-emu (asked as the second request, feasibility first).

Done: `displaylog start hazards=true` ([display-log.md](../../emulator/analysis/display-log.md#ram_g-hazards)). eve-emu's
`RAM_G` access tracking (`77a5050`, vendored with the `gpu-render` tip `1bd0912`) gives per frame the 256-byte blocks
the drawing read and the host and the coprocessor wrote; the card reads them at each frame event and follows the
host's `RAM_G` writes over SPI (address, length, the Z80 PC of the first data byte, an SPI DMA running) to name the
writes into a hazard block. While on: every frame drawn, on the CPU, the renderer waited for once a frame, the SPI
transfers byte by byte; off: one flag test in the byte path (the handlers out of line, their state at the end of
the card). A/B on .20, R-Type VDAC2 1500 frames, the emulator's CPU time, 32 runs ABAB BABA: eve-emu `1bd0912` alone
+0.00% (paired median), the check's code off +0.26% (22 of 32 pairs slower, load about 24: at the noise). `Vdac2DisplayLog_Test.AHostWriteUnderTheShownBitmapIsAHazard`
(a write under the shown bitmap is one, a write nowhere drawn is not). R-Type VDAC2, 300 machine frames: 362 FT812
frames checked, 87 with a hazard (host 844 blocks, coprocessor 42); the host writes are 8 bytes every 512 by `#2D1E`
and DMA bursts started at `#2D11` (RAM 8), to be told apart from block neighbors against the drawn rectangle.

### 6. TS-Conf cache misses

Per executed byte in the CPU profile on TS-Conf: the DRAM reads (misses and windows with the cache off), the DRAM
writes and the cache hits of its executions, next to the T-states. `TsConfMemory` counts them on every CPU RAM
access (`Memory::GetCpuDramCounters`, monotonic; the idle fetches a halted CPU runs as time through
`CountIdleFetches`); the profile books their deltas per instruction as it books the T-states, in a second array of
cells per page, marks included. Out: `report` / `status` totals and a `DRAM:` line, the `json` export's three more
columns (`instruction_columns`), and a new export format `instructions` (a text table per instruction, most T-states
first, with the DRAM columns per execution and the page's label) on every plane
([cpu-profile.md](../../emulator/analysis/cpu-profile.md#dram-and-the-cache-ts-conf)). R-Type at 14 MHz: 70.8 % of
the RAM reads come from the cache. Idea, not done: per-routine DRAM self totals (the stack's self booking with a
second counter).

Cost of the counting (always on in TS-Conf's memory model, one add an access): A/B `BM_HostFrame_` with LTO on the
macOS build host, the item 3 commit against this one, 20 rounds of all machines, then 40 rounds of TS-Conf only
(ABAB..BABA, load 57 -> 23):

| Benchmark | min B/A | median B/A | paired | pairs B > A |
|---|---|---|---|---|
| TSConf_Fast | +2.1 % | -0.9 % | -0.4 % | 11/20 |
| TSConf_Debug | -0.5 % | +0.7 % | -0.4 % | 9/20 |
| TSConf35_Fast | -0.9 % | -0.6 % | +1.1 % | 8/20 |
| TSConf14_256C_Fast | +1.1 % | +5.2 % | +3.5 % | 11/20 (rounds 1730..2640 on both sides) |

No shift whose sign holds; the other machines are within the noise.

### 7. A picture of frame N

eve-replay writes frame N of an `.evr` as PNG (`--png N file`), next to `--scene`.

Done: eve-emu `b01ea45` (with `b602dad`); unreal-ng builds `eve-replay` into `bin/` from the vendored
`tools/replay/eve-replay.cpp` and miniz (its own targets in `core/src/CMakeLists.txt`: `EVE_BUILD_TOOLS` also wants
eve-emu's tools the copy leaves out); [display-log.md](../../emulator/analysis/display-log.md#a-picture-of-frame-n)
shows the capture and the `--png` call. Owner's choice 2026-12-26: build the tool, not a replay inside the core.
R-Type VDAC2: a 61-frame capture, `bin/eve-replay --png 30` and `--png 40 45 DIR` wrote 1024 x 768 RGB pictures of
the game, the replay with 0 answer, frame-count and picture mismatches.

## Status

| # | State |
|---|---|
| 1 | landed: `displaylog` ([display-log.md](../../emulator/analysis/display-log.md)), eve-emu b98ed81 vendored; 1b: the callers; 1c: `eve-replay --display-log` ([display-log.md](../../emulator/analysis/display-log.md#the-log-and-the-hazards-from-a-capture)) |
| 2a | landed: `displaylog list` ([display-log.md](../../emulator/analysis/display-log.md#the-list-walked)), eve-emu 88cb56c vendored |
| 2b | landed: `displaylog list frame=` / `event=` ([display-log.md](../../emulator/analysis/display-log.md#an-earlier-frames-list)) |
| 3 | landed: `waits` ([waits.md](../../emulator/analysis/waits.md)), `frame_cost` wait / work and its HALT time restored |
| 4 | landed: `PM` / `PW` ([conditional-breakpoints.md](../../features/conditional-breakpoints.md#operands)), `frame_cost` `frame_seconds`, [tools/profiling/progress](../../../tools/profiling/progress/README.md) (R-Type VDAC2 base vs light checked against the port's own `rate.py`) |
| 5 | landed: `displaylog start hazards=true` ([display-log.md](../../emulator/analysis/display-log.md#ram_g-hazards)), eve-emu `1bd0912` vendored |
| 6 | landed: the DRAM reads / writes / cache hits per instruction in `cpuprofile` ([cpu-profile.md](../../emulator/analysis/cpu-profile.md#dram-and-the-cache-ts-conf)), export `instructions` |
| 7 | landed: `bin/eve-replay --png` ([display-log.md](../../emulator/analysis/display-log.md#a-picture-of-frame-n)) |
