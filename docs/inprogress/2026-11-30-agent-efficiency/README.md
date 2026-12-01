# Agent efficiency: post-mortem of the A/B against a minimal plugin and zx-vibes

Status: R1-R6 done and the one-call proof (R7) done, 2026-11-30. Measurements: [POC 057](../../../tools/poc/057-agent-tool-surface-ab/README.md)
(runs, transcripts and summaries in the POC's worktree scratch `scratch/agent-ab/`).

## 1. What was measured

One model (Claude Opus via `claude -p`), one task, three tool surfaces:

- `full`: unreal-ng's MCP server (42 tools) + `.recipe/`.
- `minimal`: the same emulator behind 13 plugin primitives (`minimal_plugin.py`: load, run / pause / step, registers,
  memory read / write, breakpoints, screenshot, key).
- `zxvibes`: zx-vibes 0.8.0, a third-party 48K emulator built for agents (7 MCP tools + CLI + knowledge pack).

Act 1: `game.asm` given; add a paddle and find (in the emulator, not by reading the source), fix and prove an
intermittent defect (a bounce log overflow that overwrites `ball_dx` / `ball_dy` about 14 s in). Act 2: the same
defect, only a `game.z80` snapshot. Three runs a contender and act; every run solved its task, every fix correct.

Means of three runs:

| | Act 1 calls | Act 1 cost | Act 1 time | Act 2 calls | Act 2 model requests | Act 2 cost | Act 2 time |
|:--|--:|--:|--:|--:|--:|--:|--:|
| full | 83 | $2.34 | 240 s | **21** | **14** | $0.91 | **56 s** |
| minimal | 89 | **$1.09** | **187 s** | 34 | 23 | **$0.46** | 71 s |
| zxvibes | 77 | $1.43 | 269 s | 40 | 24 | $0.64 | 100 s |

Scores (owner's rule: a cause read from the source scores 0 for the cause; an independent judge over the
transcripts, `scores.json`): Act 1 every run 5 / 5 on every surface; Act 2 full 15 / 15, zxvibes 15 / 15, minimal
14 / 15 (one report gave the patch one byte off). The pilot round, before the task said "in the emulator", scored
3 / 5 on every surface: all three read the cause from the source first. Quality does not separate the surfaces on
this task; cost, steps and time do.

unreal-ng wins on steps and time when it debugs (Act 2: 20-21 calls in every run, the others 24-48), and loses on
money everywhere. On a task where a few write breakpoints are enough, its reserve (time travel, cause chains, analysis)
does not show; what shows is its weight.

## 2. Where the money went

| Per run | full | minimal | zxvibes |
|:--|--:|--:|--:|
| Tool schemas loaded through tool search (Act 1 / Act 2) | 148 KB / 127 KB | 3 KB | 4 KB |
| Cache writes, tokens (Act 1 / Act 2) | 133k / 77k | 49k / 24k | 70k / 40k |
| Cache reads, tokens (Act 1 / Act 2) | 4.0M / 1.0M | 1.6M / 0.68M | 2.2M / 0.88M |
| Mean tool answer, chars (Act 1 / Act 2) | 1009 / 1232 | 504 / 501 | 1120 / 1322 |
| Recipe text read (Act 1) | 0-10 KB (see point 2) | - | 1 KB |
| Model requests (Act 1 / Act 2) | 38 / 14 | 38 / 23 | 43 / 24 |

1. **Schemas.** Claude Code defers MCP schemas and loads a tool's schema on first use; it then stays in the prompt
   for the rest of the session. The core tools are heavy: `time_travel` 40 KB, `inspect_state` 31 KB,
   `emulator_manage` 21 KB, `control_execution` 19 KB, `capture_media` 17 KB. A run loads 7-12 of them: 127-148 KB,
   35-40k tokens. They are paid once as a cache write (the dearest input price) and again, as a cache read, on every
   later request: about 40k x 38 requests = 1.5M of the 4.0M cache-read tokens of an Act 1 run (the minimal plugin's
   whole run reads 1.6M). With the recipe text (point 2) and the longer answers (point 3) it explains the cost gap.
2. **Agent entry.** The run's `CLAUDE.md` pointed at `.recipe/README.md` (41 KB). In Acts 1 and 2 the agents did
   not open it (a recount of the transcripts: 0-10 KB read a run, mostly `game.asm`; an earlier "33 KB" figure here
   was wrong). In tasks that need emulator know-how (typing BASIC, a disk catalog) they read all 41 KB, which then
   sits in every later request (R2 below).
3. **Answers.** Our answers are twice the minimal plugin's: `run_frames` repeats the full register set,
   `time_travel` answers carry long `limits` / `moment` blocks, errors list every argument of the tool (200 names for
   `time_travel`).
4. **Verification is most of the run, on every surface.** Act 1 calls after the fix was in: full 37 / 65 / 82,
   minimal 66 / 55 / 67, zxvibes 51 / 32 / 59, of 61-102 calls a run. No surface gives the agent a one-call
   "prove it": each builds its own (autoplay builds, key schedules computed in Lua, TTD branches, long soaks with
   memory reads). With unreal-ng the proof is also the dearest per call (heavier context, longer answers).
5. **Small frictions.** `manage_symbols load_listing` read 0 code lines from a sjasmplus `.lst` (the run fell back to
   grep); an unknown argument (`text` on `cause_chain`) cost a retry; key input while paused needed press / run /
   release round trips.

What won: `time_travel find_event` + `cause_chain` (Act 1 full-r1: from recording to the faulting store in 6 calls,
no stepping over legitimate writes), `bp_condition` (Act 2: one conditional write breakpoint instead of 8-16
`continue`s past legitimate bounces).

## 3. Recommendations

Ordered by expected gain. Targets are for this benchmark (re-run POC 057 after each item) so a change is proven by
numbers, not by argument.

### R1. Schema diet (largest gain)

Goal: the tools an agent loads for a debugging session weigh at most 20 KB together (now 127-148 KB), no single tool
over 6 KB.

- Descriptions say what a tool is for and list its actions in one line each; per-action detail (argument meanings,
  ranges, examples) moves behind an action `help` (`{"action":"help","topic":"find_event"}`) and MCP resources. A
  parameter description is one short sentence; no history, no cross-references, no notes about other planes.
- Arguments shared by every tool (`target`, `response_format`, `max_chars`) get one line each and stay out of enum
  prose.
- Split the giants by use, not by subsystem, so a session loads only what it uses: `time_travel` -> `ttd` (start /
  stop / seek / step back / find / cause_chain / memory_at / memory_series) and `ttd_manage` (bookmarks, branches,
  dump / load, limits, journals); `inspect_state` -> core aspects (registers, memory, disasm, stack, screen text) and
  `inspect_device` (the long tail: GS, Next, Sprinter, VDAC, FM, MIDI...); `emulator_manage` -> lifecycle vs boards /
  slots / GS actions; `capture_media` -> screenshot vs recording.
- A test in `core-tests` (`*Mcp*`): the schema size per tool and for the core set stays under budget, so the diet
  holds.

Expected: cache writes about -55k tokens a run, cache reads about -35k a request; Act 2 cost from $0.91 to about $0.40.

Tried and rejected: listing only `search_api` + `invoke_api` and leaving everything else to discovery (contender
`lean`, Act 2, three runs, all solved):

| Act 2, means | calls | model requests | cache writes | cost | time |
|:--|--:|--:|--:|--:|--:|
| full (42 tools) | 21 | 14 | 77k | $0.91 | 56 s |
| lean (search + invoke) | 39 | 34 | 43k | $0.80 | 113 s |
| minimal | 34 | 23 | 24k | $0.46 | 71 s |

The schema weight halves, but the agent pays it back in discovery (5-8 `search_api` a run) and raw REST answers:
twice the steps and the time for 12 % less money. The smart verbs save steps; what costs is their weight, not their
number. Keep them listed, make them light.

**Done (uncommitted, 2026-11-30): `core/automation/mcp/src/mcp-compact.cpp`.** `tools/list` is built compact from
the full schemas: the description cut to its first sentences, argument descriptions replaced by the actions that
take them, types / enums / defaults kept; every tool takes `help` (`true` or an action / argument name), answered by
the dispatcher without running the tool. Every argument stays listed except on `time_travel`, which lists those of its
debugging actions only (a first try hid the arguments few actions take on every tool: agents lost `frames`,
`address`, `pc` of `control_execution`, never asked `help`, and Act 2 took 31 calls instead of 21). Tests:
`ToolsList_CompactSchemasStayInBudget` (each tool at most 7 KB, the core seven at most 32 KB),
`ToolsCall_HelpAnswersAnActionWithoutRunning`, `ToolsCall_HelpUnknownTopicNamesTheNearest`,
`ToolsCall_UnlistedArgumentIsAccepted`. `UNREAL_MCP_SCHEMAS=full` lists the full schemas.

| Listing | before | after |
|:--|--:|--:|
| `time_travel` | 40.8 KB | 6.7 KB |
| the core seven (time_travel, inspect_state, control_execution, emulator_manage, memory_access, load_software, debug_code) | 145 KB | 33 KB |
| all 42 tools | 268 KB | 104 KB |

Re-run, `full` only, three runs an act (means; the other contenders as in section 1):

| | Act 1 calls | Act 1 cost | Act 1 time | Act 2 calls | Act 2 requests | Act 2 cost | Act 2 time |
|:--|--:|--:|--:|--:|--:|--:|--:|
| full before R1 | 83 | $2.34 | 240 s | 21 | 14 | $0.91 | 56 s |
| **full after R1** | **75** | **$1.61** | **178 s** | 26 | 20 | **$0.61** | 90 s (median 67 s) |
| minimal | 89 | $1.09 | 187 s | 34 | 23 | $0.46 | 71 s |
| zxvibes | 77 | $1.43 | 269 s | 40 | 24 | $0.64 | 100 s |

Every run solved its task. Cost -31 % (Act 1) and -33 % (Act 2): unreal-ng is now cheaper than zx-vibes on Act 2 and
the fastest on Act 1, still 1.5 x the minimal plugin. Agents called `help` in 2 of 6 runs. What remains of the gap is
R2 (the agent entry) and R3 (answers twice as long).

**Defect found by the re-run, fixed:** `time_travel cause_chain` with `depth: "5"` (a string) wedged the whole MCP
server: the handler read `asUInt64()` of the string in an answer callback, jsoncpp threw on the WebAPI client's
event loop, outside the dispatcher's `try`, and every later call of every client timed out (one run lost 36 minutes).
The dispatcher now hands each handler a `GuardedCaller` that runs its answer callbacks inside a `try` and ends the call
with an error (test `McpDispatcher_Guard_Test.ExceptionInAnAnswerCallbackIsAToolError`); `cause_chain` passes number
strings through to the WebAPI, which parses them.

### R2. A short agent entry instead of the recipe library

- The MCP `initialize` answer carries `instructions` (about 1.5 KB): the ten verbs that solve most tasks, the
  bug-hunt loop in five lines (record -> find_event / find_last -> cause_chain -> fix -> one proof), the rule "prove
  with the minimum: one run past the failure point, one look at the result".
- `.recipe/README.md` gets an agent index of at most 3 KB (task -> one recipe file); the long conventions move to
  `_common/`. Recipes are read one at a time.

Expected (before measuring): -30 KB read a run and the context that follows it.

**Done (uncommitted, 2026-11-30).**

- `.recipe/README.md` is the agent entry, 5.5 KB (was 41 KB): the dozen calls most tasks need, the debugging loop,
  one recipe per task, the rules agents forget. The full catalog and the long task table moved to
  `.recipe/INDEX.md` (rows with swapped columns fixed), the conventions to `.recipe/_common/conventions.md`.
- The MCP `initialize` instructions (`kServerInstructions`, 1.7 KB) carry the same start: paused preset, autostart,
  `run_frames` vs `resume`, `inspect_state` defaults, BASIC by `basic/inject`, the debugging loop, `help`.
- Defect found on the way, fixed: `BasicEncoder::detectState` assumed the Pentagon's ROM pages (TR-DOS page 1, 48K
  BASIC page 3). A 48K (BASIC in page 0) was taken for the 128K menu, so `basic/inject` on a 48K always failed
  ("Failed to navigate from menu to BASIC"); a 128K in 48 BASIC (page 1) was taken for TR-DOS. The pages now come
  from the model's ROM roles (`base_sos_rom`, `base_dos_rom`), and an inject into a machine that has not booted (a
  preset paused at frame 0) runs it until the ROM has set up BASIC. Tests `BasicEncoder_RomRoles_Test.*`.
- `help` answers an aspect from the text that names it (`screen: ...`) before a bare word (`board.screen` once gave
  `help='screen'` a General Sound paragraph); test `ToolsCall_HelpPrefersTheNamedMention`.

**Measured.** The bug-hunt acts do not exercise the entry, so four scenarios were added to POC 057
(`scratch/agent-ab/run.py --task basic|tape|disk|ay`, each with a check of the report): type a BASIC program and read
its output; list a tape's blocks and load the game; a TR-DOS disk's catalog and boot; an AY test's menu and the
chip's registers. R1 = the R1 binary and the old recipes, R2 = both changed; full contender, three runs each, means:

| Task | R1 cost | R2 cost | R1 / R2 requests | R1 / R2 time | R1 / R2 cache read | solved R1 / R2 |
|:--|--:|--:|--:|--:|--:|--:|
| BASIC | $0.59 | **$0.37** (-37 %) | 18 / 17 | 30 / 26 s | 901k / 595k | 3/3 / 3/3 |
| Tape | $0.55 | **$0.44** (-20 %) | 18 / 9 | 52 / 36 s | 708k / 327k | 3/3 / 3/3 |
| Disk | $0.61 | **$0.43** (-30 %) | 16 / 13 | 41 / 37 s | 805k / 464k | 3/3 / 3/3 |
| AY | $0.35 | $0.34 (=) | 9 / 9 | 23 / 22 s | 303k / 296k | 3/3 / 3/3 |
| Act 2 (bug, binary) | $0.61 | **$0.51** (-16 %) | 20 / 13 | 90 / 49 s | 859k / 518k | 3/3 / 3/3 |
| Act 1 (paddle + bug, source) | $1.61 | **$1.25** (-22 %) | 42 / 30 | 178 / 144 s | 2.8M / 1.8M | 3/3 / 3/3 |

No task got worse; five of six got cheaper and faster. The entry is read once (5 KB) instead of 41-55 KB; a
task that needs more opens its one recipe (tape: `run/tape-fastload.md`, AY: `peripherals/turbosound.md`). Seen in
the runs, left for R3: `run_frames` refuses `frames: "150"` (a string), and Act 1 still spends most calls on
verification.

### R3. Terse answers by default

- Every answer's `content[]` text states the result in one or two lines (`stopped at bp #2 write $816B by
  PC=$80A8 (log_bounce+14), frame 694`), not the full state; the full state stays in `structuredContent` and in
  `response_format: json`. `run_frames` / `step` / `continue`-style answers name PC, the stop reason and what
  changed, not every register.
- Errors are short: what was wrong, the nearest valid name, the valid arguments of that action only.
- Unknown harmless arguments that other tools accept (`text`, `format`) are ignored with a one-line note instead of
  refused.
- Target: mean answer at most 500 chars (now 1000-1200).

**Finding that changed the plan.** The R2 transcripts showed what the model actually reads: Claude Code (2.1.332),
like Claude Desktop and ChatGPT, hands the model `structuredContent` instead of the `content[]` text when an answer
carries both. Every answer the text budgets of R1 shaped reached the agent as the larger JSON. The owner chose
"text by default" (2026-11-30).

**Done (committed on `agent-ab`, 5350beba5).**

- `tools/call` answers carry the text only. `structuredContent` comes with `_meta: {"unreal/structured": true}` in
  the request or with `response_format: "json"` (the server is stateless: the opt-in is per request). Our programs
  ask for it (`mcplib.py`, `guicontrol.py`, `disasmcheck.py`, `scripts/mcp-smoke-test.sh`); hints in answers and 18
  recipes point at `response_format "json"` instead of "the structured result".
- Texts filled in where agents went to the JSON: the AY registers R0-R15 in hex on one line, OCR rows without
  trailing blanks; `memory_at` / `memory_series` take `addr` (+ `length`), as `find_last` does (6 refusals in R2).
- Loading a file that is not there names it and, for a relative path, the folder it is taken from (agents give paths
  relative to their own folder; the answer was "failed to load (the log has the loader's reason)").
- Two keyboard defects found by the BASIC scenario, fixed with tests (`CommandTyper_Test.QueuedTapIsPressedBeforeTheNextLine`,
  `TapRightAfterTypingIsTaken`): a tokenized `type` right after a queued `tap ENTER` failed `keyboard_busy` (it now
  waits up to 250 frames for the queue); and the ENTER itself was lost - the ROM keeps the last two keys in KSTATE for
  5 interrupts after their release and takes a new key only into a free slot, so a 2-frame ENTER pressed right after
  typed text never entered the line, and the next `type` cleared it. The key queue now waits for a free slot. Before
  the fix a five-line program typed as `type` + `tap ENTER` lost lines every time; after it, 3 of 3 runs whole.

**Measured.** R2 = the committed R2 binary, R3 = the final R3 binary, same recipes; three runs each, means:

| Task | R2 cost | R3 cost | R2 / R3 calls | R2 / R3 time | R2 / R3 cache read | solved R2 / R3 |
|:--|--:|--:|--:|--:|--:|--:|
| BASIC | $0.37 | $0.36 | 21 / 21 | 26 / 27 s | 595k / 652k | 3/3 / 3/3 |
| Tape | $0.44 | $0.48 | 13 / 19 | 36 / 49 s | 327k / 608k | 3/3 / 3/3 |
| Disk | $0.43 | **$0.37** (-14 %) | 17 / 15 | 37 / 34 s | 464k / 431k | 3/3 / 3/3 |
| AY | $0.34 | **$0.30** (-12 %) | 13 / 12 | 22 / 22 s | 296k / 275k | 3/3 / 3/3 |
| Act 2 (bug, binary) | $0.51 | **$0.46** (-10 %) | 21 / 23 | 49 / 47 s | 518k / 482k | 3/3 / 3/3 |
| Act 1 (paddle + bug, source) | $1.25 | **$1.13** (-10 %) | 64 / 64 | 144 / 132 s | 1.8M / 1.6M | 3/3 / 3/3 |

Tape is within the noise (R2 $0.43-0.44, R3 $0.42-0.55; an earlier R3 batch on the binary before the keyboard fix
had $0.40): the dear run went looking for the loader's entry point, which the task does not ask for. It also lost a
call to a relative tape path that answered a bare "file not found": fixed in R4 below. Fresh input (cache writes) fell
on every task; cache reads follow the number of requests.

### R4. One-call verbs for the loops agents repeat

The transcripts show the same multi-call loops in every run; each becomes a verb with an explicit request (no
implicit recording):

- **Who breaks this value**: `ttd hunt {addr, expect: [1, 255] | "in 1..3", frames: 3000}`: records (explicitly, as
  its own action), finds the first write that leaves the expected set, answers the writer's PC, the instruction, its
  label, the frame, the registers and the cause chain in one answer. Act 1's debug phase becomes 1-2 calls.
- **Run with input**: `run_frames {frames, keys: "60:P*30,120:O*20"}`, a key schedule in emulated frames (as
  zx-vibes), instead of press / run / release round trips.
- **Prove it**: `check {frames, keys, expect: ["byte $816B in {1,255}", "byte $8150 <= 7"], every_frame: true,
  screenshot: "end"}`: runs, checks the conditions every frame, answers pass or the first frame that failed. Replaces
  the 40-60 verification calls of Act 1 with one or two; this is what zx-vibes's `zxs verify` gives its agents.
- **Build and load**: `load_software` takes an `.asm` (sjasmplus dialect through unreal-asm) and loads its symbols, so
  labels work in breakpoints and answers at once (zx-vibes's `zx_build`).

**Done (uncommitted, 2026-11-30): the input schedule, the proof, the frictions of R3.**

- `check` needed no new verb: `control_execution run_until` already checks a frame-end condition every frame and
  answers the first frame where it holds or "not met in N frames". Agents did not know it as the proof: the agent
  entry (`.recipe/README.md`, the MCP `instructions`) now names it as step 4 of the debugging loop.
- **Key schedule** on every plane: CLI `key schedule 10:p*20 40:o*30`, WebAPI `POST /keyboard/schedule`
  `{"keys": "10:p*20, 40:o*30"}`, MCP `type_input schedule`, Lua / Python `key_schedule`. Each item presses the
  key(s) F frames from the start and holds them H frames; the next `run_frames` / `run_until` / `resume` plays it
  (`DebugKeyboardManager::QueueSchedule`, a sequence of the existing press / release / wait events). A bad item is
  named and nothing is queued. Tests `DebugKeyboardManagerSchedule_Test.*` (every key down on exactly its frames),
  `TypeInput_ScheduleForwardsKeys`.
- A relative path that is not there names the folder it is taken from for tapes and disks too
  (`FileHelper::RelativePathHint`), and the entry says "absolute path": every Act 2 run of R3 lost a call to it.
- Presentation flags other tools take (`text`, `format`, `verbose`, `pretty`) are dropped with a one-line note instead
  of refused (`cause_chain` with `text: "true"` twice in R3).
- `hunt` and `.asm` loading are left out: Act 1's agents already find the writer in 2-3 calls (`find_last`,
  `cause_chain`); the cost left is reading the source and the verification runs.

**Measured** (R3 = the committed R3 binary, R4 = this; three runs each, means; R2 for reference):

| Task | R2 | R3 | R4 | R3 / R4 calls | R3 / R4 requests | solved R4 |
|:--|--:|--:|--:|--:|--:|--:|
| BASIC | $0.37 | $0.36 | **$0.31** | 21 / 20 | 19 / 12 | 3/3 |
| Tape | $0.44 | $0.48 | **$0.39** | 19 / 14 | 15 / 11 | 3/3 |
| Disk | $0.43 | $0.37 | **$0.32** | 15 / 12 | 12 / 10 | 3/3 |
| AY | $0.34 | $0.30 | $0.30 | 12 / 11 | 8 / 7 | 3/3 |
| Act 2 (bug, binary) | $0.51 | $0.46 | $0.44 | 23 / 17 | 13 / 13 | 3/3 |
| Act 1 (paddle + bug, source) | $1.25 | $1.13 | $1.15 | 64 / 59 | 29 / 30 | 3/3 |

Against R2 every task is cheaper (-10 % to -26 %). Against R3 three scenarios are cheaper and the rest within the
noise (Act 1: R3 $1.05-1.20, R4 $0.94-1.35). All three Act 1 runs used `schedule` and `run_until` for the proof: no
press / run / release loop is left. What Act 1 still spends: TTD `start` / `stop` pairs around each run (2-4 a run) and
`memory_series` reads (4-6).

### R5. Fix the frictions found

- `manage_symbols load_listing` must read sjasmplus listings of included files: on a 285-line `game.lst` of a
  wrapper that `INCLUDE`s the program it read 4 lines and 0 code lines (it stops at `# file opened:` and the `1+`
  line-number marker of included lines), so the agent fell back to grep.
- Breakpoint answers name the label of the PC when symbols are loaded (`log_bounce+14`).
- Key actions on a paused machine say so in one line ("queued; runs with the next frames").

**Done (uncommitted, 2026-11-30).**

- The listing parser reads what sjasmplus writes (`sjasmplus --lst`): line numbers with the INCLUDE level (`22+`),
  addresses without a colon, a 13-column bytes field (`...` when cut), `# file opened:` / `# file closed:` rows. It
  knew only a synthetic `8000: C3 05 80` form; a real listing loaded "successfully" with 4 lines and no code, so
  `source_at` / `step_line` / `run_to_line` found nothing. Line numbers are per file; lookups by number take the main
  file (the most code, not the wrapper that INCLUDEs it). Tests `ListingParser_Test.SjasmplusListing_*` on rows of a
  real listing.
- The listing's labels (`name:` or a word in the first column, locals as `parent.local`, `equ` of a plain number as a
  constant, `db` / `ds` ... as data) join the label manager as the set `listing:<path>`: disassembly, breakpoints and
  `resolve` name them; they go with the listing (`ListingParserLabels_Test`). `load_listing` lists them in its text:
  "game.asm, 289 lines, code 0x8000-0x81D2 (449 bytes); 47 labels / code: start 0x8000, ... / data: ball_x 0x81B1, ...".
- `source_at`, `step_line`, `run_to_line` answered a bare "Source line" since R3 made answers text only: they now show
  the line(s) as `game.asm:102 0x8094  jr nz,move_y_ok`. A missing listing file is named with the relative-path hint.
- The PC label and the paused-key note are left out: the R4 transcripts show no call lost to them (the stops are at
  `main_loop`, and `schedule` + `run_until` replaced key presses on a paused machine).
- Found on the way, outside the series: `TwinTimelineView_Test.ACardStopSplitsMainsInstructionInBusCycles` failed on a
  loaded host - a stop at the card's first instruction of a frame never parks inside main's run, and the test waited
  for that; it now passes such a stop over (200 of 200 runs in 8 parallel copies).

**Measured** (R4 vs R5, three runs each, means):

| Task | R2 | R4 | R5 | R4 / R5 calls | R4 / R5 requests | R4 / R5 time | solved R5 |
|:--|--:|--:|--:|--:|--:|--:|--:|
| Act 2 (bug, binary) | $0.51 | $0.44 | **$0.41** | 17 / 16 | 13 / 12 | 48 / 41 s | 3/3 |
| Act 1 (paddle + bug, source) | $1.25 | $1.15 | **$0.92** (-20 %) | 59 / 47 | 30 / 24 | 144 / 118 s | 3/3 |

Act 1 is under the R6 target of $1.00 in every run ($0.87, $0.96, $0.94). The greps left are of the listing rebuilt
after an edit (the addresses moved); the agents read the new `.lst` instead of loading it again.

### R6. Make the benchmark a standing gate, and add the tasks where the reserve shows

- Keep POC 057's harness (`run.py`, `minimal_plugin.py`) as a benchmark in `tools/verification/agent-ab/`; re-run it
  after R1-R5 and before releases. Targets: Act 2 at most $0.40 and 20 calls; Act 1 at most $1.00 and 50 calls; every
  run solved.
- The 400-byte task is too small to show time travel, analysis or device debugging: a few breakpoints find its
  defect. Add acts where they decide the outcome and a primitives-only plugin cannot keep up:
  - a real 40 KB game, no source: "lives sometimes go down without a hit" (a write from one of many sites, once in
    thousands of frames);
  - a defect that destroys its own evidence (a stack overflow that overwrites a return address, then crashes far
    away): only a backwards look finds it;
  - 128K paging (the write lands in the wrong bank), AY / beeper sound ("a note is wrong"), a disk loader;
  - a timing defect (a race with the interrupt, contention): only an emulator with exact timing shows it.
- Every act scored by the owner's rule: a cause read from the source scores 0 for the cause.

**Done:**

- The harness is the gate `tools/verification/agent-ab/` ([README](../../../tools/verification/agent-ab/README.md)):
  `gate.py` runs every task three rounds (each run its own `unreal-qt`, isolated from the repository's rules),
  compares the means with limits (a regression fails, exit code 1) and the plan's targets (reported), and prints a
  baseline beside them; `show.py` lists one run call by call. The acts' snapshots are built from their source at run
  time, so the tasks are one file each. The guidelines name it as the fourth layer of MCP testing (run after a change
  to tools, answers or recipes, and before a release).
- Act 3 (`crash`, [`ticker.asm`](../../../tools/verification/agent-ab/ticker.asm)): a message ticker, no source;
  "after a while it resets to the copyright screen". An 18-character message overruns `show_msg`'s 16-byte stack
  buffer, its RET jumps into the ROM, which resets the machine and clears the RAM 18 s in (48K, 128K and Pentagon
  alike). The first design (the RET into the blank screen) only restarted the program silently, so the overwriting
  bytes were picked from 13 candidates run on the three models.

**Measured** (Act 3, means):

| Contender | runs | solved | cost | calls | time | per run |
|:--|--:|--:|--:|--:|--:|:--|
| unreal-ng MCP + recipes | 3 | 3/3 | $0.70 | 39 | 120 s | $0.94 $0.54 $0.62 |
| primitives-only plugin | 2 | 2/2 | $0.54 | 40 | 121 s | $0.52 $0.57 |

With time travel the cause takes about ten calls (record, `run_until PC < #4000`, `find_last` of the last execute in
RAM: the RET at #80F1, `seek`, look at the buffer); the dear run spent the rest on a patch written one byte off and
its re-check. But Act 3 is no contrast: the primitives-only agent solves it as well and cheaper. The crash is
deterministic and comes at the same frame every run, and the program is 600 bytes: the agent reads it whole, puts a
breakpoint on the one RET after the copy and runs again. A look back wins only where running again does not help (a
trigger that depends on input or timing) or reading the program is out of reach (tens of kilobytes). Act 3 stays in
the gate as the check of the time-travel path (limit $0.85 / 46 calls); the contrast is the next act.

- Act 4 (`convoy`, [`convoy.asm`](../../../tools/verification/agent-ab/convoy.asm)): a 37 KB shoot-'em-up demo that
  plays itself (deterministic, no input), no source; "now and then the ship loses a life when nothing rammed it".
  The bullet's hit test runs over the eight enemies and the bonus, whose entry has no hit points: its third byte is
  `lives`. The demo loses lives the right way about once a second, the status line writes `lives` every frame (a
  clamp), the stray decrement comes at 48 s and a few times more in three minutes.

**Measured** (Act 4, means):

| Contender | runs | solved | cost | calls | time | per run |
|:--|--:|--:|--:|--:|--:|:--|
| unreal-ng MCP + recipes | 3 | 3/3 | **$0.62** | **24** | **87 s** | $0.58 $0.62 $0.65 |
| primitives-only plugin | 2 | 2/2 | $0.95 | 72 | 246 s | $0.76 $1.15 |

Here the look back decides: the agents record three minutes, list the writes to `lives` with their PCs
(`find_last all`, filtered by PC), see the odd writer `#613C` among dozens of rams at `#617C`, seek to one of its
hits (IX on the bonus record, B = 1: the ninth pass), patch `#6127` 09 -> 08 and prove it on a second three-minute
recording (every decrement from the ram path). The primitives-only agents get there too, the run being
deterministic, but by write watches that stop every frame, reloads and stepping: three times the calls and time,
half as dear again. Limit $0.75 / 29 calls.

- Act 5 (`hiscore`, [`hiscore.asm`](../../../tools/verification/agent-ab/hiscore.asm)): a high-score table with
  name entry and the tester's RZX recording (`bug.rzx`, written by unreal-ng's RZX recorder, `make_bug_rzx.py`);
  "an entry of 21482 points, no round can score more than 5000". DELETE on an empty name underflows into the
  per-frame time bonus; only the recorded input reaches it, so running again without the recording does not help.

**Measured** (Act 5, means of three, and a headless retest of all five acts on one binary):

| Act | full: calls / cost / time | minimal: calls / cost / time | solved |
|:--|:--|:--|--:|
| 1 (source) | 59 / $1.22 / 204 s | 86 / $1.10 / 216 s | 6/6 |
| 2 (binary) | 17 / $0.49 / 56 s | 45 / $0.55 / 122 s | 6/6 |
| 3 (crash) | 31 / $0.66 / 91 s | 49 / $0.59 / 128 s | 6/6 |
| 4 (convoy) | 34 / $0.74 / 130 s | 63 / $0.79 / 222 s | 6/6 |
| 5 (hiscore) | 25 / $0.54 / 95 s | 81 / $0.92 / 205 s | 6/6 |

### R7. The proof in one call, a schedule that never outlives its program

Act 1's spread in the retest ($0.84-1.68) came from the proof loop: TTD `start` / `stop` around every run (up to five
pairs a run), and a key schedule queued for one program that played in the next run: `release_all` kept it, so one
agent spent about ten calls (`status`, `release_all`, `search_api`, `keyboard/abort`) to find out why keys pressed
themselves.

**Done (uncommitted, 2026-11-30).**

- `run_until` takes `keys` (a schedule played from the run's first frame; it replaces a queued one, the rest the run
  did not reach is dropped: `keys played` or `cut` in the answer) and `record` (a TTD recording started first, left
  on). After `load_software` the whole load, record, input, run, check cycle is two calls. Every plane: CLI
  `run_until record=true keys=10:p*20,40:o*30 if=...`, WebAPI / WebSocket `POST /run_until` `{keys, record}`, MCP
  `control_execution run_until`, Lua `run_until{keys=..., record=true}`, Python `emu.run_until(keys=..., record=True)`.
- `release_all` drops a queued sequence and says so (CLI text, WebAPI `sequence_dropped`, MCP text, Lua / Python
  `true`); a reset asked for by the host (`Emulator::ResetFromHost`: every plane and the GUI) and a snapshot load drop
  it too. A machine's own reset keeps it: the ATM3's AVR resets the machine on the key combo a queued tap presses.
- An aborted sequence lets its held keys go (a schedule cut mid-hold left them down); a macro's own `RELEASE_ALL`
  no longer drops the rest of the macro.
- The short agent entry (`.recipe/README.md`, R1/R2/R4) was lost in a merge to master: restored, with the debugging
  loop on `run_until record keys`; the section-timer rows master added went to `INDEX.md`.
- Tests: `DebugKeyboardManagerSchedule_Test.ReleaseAllResetAndLoadDropAQueuedSchedule`,
  `FrameWatch_Test.RunUntilPlaysKeysAndRecordsInOneCall`, `McpTools_Test.ControlExecution_RunUntil_SendsKeysAndRecord`,
  `McpTools_Test.TypeInput_ReleaseAllNamesADroppedSchedule`.

**Measured** (acts 1-2, three runs each, before / after on the same harness):

| Task | calls | cost | time | per run (after) | `time_travel start` (3 runs) |
|:--|--:|--:|--:|:--|--:|
| Act 1 full | 59 / **45** | $1.22 / **$1.08** | 204 / **164 s** | $1.14 $1.19 $0.93 | 11 / 0 |
| Act 1 minimal | 86 / 85 | $1.10 / $1.01 | 216 / 189 s | $1.23 $0.94 $0.86 | - |
| Act 2 full | 17 / 18 | $0.49 / $0.47 | 56 / 56 s | $0.49 $0.51 $0.42 | 3 / 0 |
| Act 2 minimal | 45 / 39 | $0.55 / $0.47 | 122 / 95 s | $0.45 $0.57 $0.38 | - |

Every run solved. Act 1 full: a quarter fewer calls, the spread down from $0.84 to $0.26, every run recorded and
proved with `run_until record keys`; no agent touched the keyboard state. The minimal plugin moved by 8-15 % with no
change of its own: that is the noise of three runs. Agents run a recording without a stop rule as `condition: "0"`
(not met in N frames): it works, the answer says so.

## 4. Order of work

1. R1 schema diet with the size test, then re-run POC 057 (expect the money gap closed).
2. R2 + R3 (entry and terse answers), re-run.
3. R4 verbs `hunt`, `check`, `run_frames keys`, `.asm` loading; R5 frictions; re-run.
4. R6 harder acts; then film the video on the final numbers.
