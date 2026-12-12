# Recipe: Section Timer and Marker Profiling (opcode and address markers)

Goal: measure how many T-states a piece of guest code takes, every pass, at full speed, net of the interrupts that
land inside it. Mark the code yourself with no-op opcodes, or put address pairs on code you did not write. You switch
it on when you need it and off afterwards to free its memory.

| Question | Use |
|:--|:--|
| How long does my routine take (min / avg / max, net of interrupts)? | Opcode markers in your own code: `LD B,B` .. `LD C,C` |
| Two routines at once, or one inside the other? | The second default pair `LD D,D` .. `LD E,E` (nests inside `op1`) |
| How long does a routine in someone else's code take? | An address pair `name=ENTRY:EXIT[,EXIT]` (labels or numbers) |
| Which call was the slow one, and from where? | The passes (frame, T, gross, net, SP), `stack: true` for the return addresses |
| Stop at the slow pass | `break_if` ([command-interface §5.5c](../../docs/emulator/design/control-interfaces/command-interface.md#55c-section-timer)) |

Design and semantics:
[breakpoints-and-traces §10](../../docs/emulator/design/debugger/breakpoints-and-traces.md#10-section-timing).
Every plane (CLI, Lua, Python) is listed in
[command-interface §5.5c](../../docs/emulator/design/control-interfaces/command-interface.md#55c-section-timer).

> **How to use the sections:** [MCP](#mcp-preferred) is preferred. Use [WebAPI](#webapi) inside host-side
> Python/bash pipelines or when MCP is unavailable (policy: [_common/transports.md](../_common/transports.md)).
> Every answer below was captured live from a Pentagon running the example loop of
> [step 3](#3-mark-your-own-code-with-opcode-markers).

## The rules in one place

- **The feature `sectiontimer`** (alias `st`) is off by default. While it is off, a start or a marker edit is
  refused with the feature's name in the text (REST 409). Switching it on starts the timer with the default markers
  and says which opcode markers are on. Switching it off stops the timer and frees all its memory (sections, passes,
  stack words, statistics).
- **Opcode markers** are no-op `LD r,r` of one register. By default:
  - `op1` = `LD B,B` (#40) start / `LD C,C` (#49) end;
  - `op2` = `LD D,D` (#52) start / `LD E,E` (#5B) end.

  Pick your own pairs from #40 #49 #52 #5B #64 #6D #7F (or the registers `b c d e h l a`), each opcode at most once.
- **No opcode markers on Sprinter** (its accelerator takes these opcodes as commands) **or on ZX Spectrum Next.** The
  feature's answer says so, and asking for them there is refused with the reason. Address pairs work on every
  machine.
- **Address pairs** time alongside the opcode markers.
- **Live edits** (add, update, remove a pair, switch the opcode markers) work while the timer runs:
  - a section you did not touch keeps its results;
  - a section you changed or removed loses them.
- **Passes** are kept in a ring of the last `capacity` (100000 by default). The statistics count every pass. Read the
  passes in pages: oldest first, `limit` 1000 by default, at most 10000 a call.

## MCP (preferred)

### 1. Switch the feature on and see which markers are on

```text
emulator_manage {"action":"feature","name":"sectiontimer","enabled":true}
```

```text
Feature sectiontimer: on
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end; the timer is running with 2 marker pair(s)
```

`structuredContent` has `active`, `pairs[]` and `opcode_markers` {enabled, allowed, reason, pairs, text}. While the
feature is off, any start is refused:

```text
analyze_performance {"action":"section_timer","op":"start"}
-> WebAPI returned HTTP 409: Conflict: the feature 'sectiontimer' is off: switch it on first (PUT /feature/sectiontimer {"enabled": true}; it starts the timer with the default markers) (code: refused)
```

### 2. Read the marker pairs at any time

```text
analyze_performance {"action":"section_timer","op":"markers"}
```

```text
Section timer markers
2 marker pair(s):
- op1=#40:#49 (opcode)
- op2=#52:#5B (opcode)
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
```

The names are the ones `update` and `remove` take.

### 3. Mark your own code with opcode markers

Put the start opcode before the code you want to time and the end opcode after it. Both are no-ops, so the program
runs the same with the timer off. The time is measured from the start marker's instruction to the end marker's
instruction: the start marker's 4 T count, the end marker's do not.

```asm
        di
loop:   ld b,b          ; op1 start  (#40)
        ; ... the code to time (here 10 NOPs = 40 T) ...
        ld c,c          ; op1 end    (#49)
        jr loop
```

Bytes for a quick test (`F3 40 00x10 49 18 F2` at #8000, PC = #8000). op1 is 4 + 40 = 44 T:

```text
control_execution {"action":"pause"}
memory_access     {"action":"write","address":"0x8000","hex":"F3 40 00 00 00 00 00 00 00 00 00 00 49 18 F2"}
invoke_api        {"method":"PUT","path":"/api/v1/emulator/{id}/registers/pc","body":{"value":32768}}
control_execution {"action":"run_frames","frames":1}
analyze_performance {"action":"section_timer","op":"status"}
```

```text
Section timer
section-timer on, 1194 passes, 2389 marker hits, frame 71680 T
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
section          entry..exit      count      min   median      p95      avg      max  net max    int   max %     over
op1              #40..#49 op       1194       44       44       44       44       44       44      0    0.1%        0
op2              #52..#5B op          0        0        0        0        0        0        0      0    0.0%        0
op1: budget 71680 T (the frame), 0 over
unpaired: 0 exits with no entry, 0 passes left without their exit, 1 open now
```

Nest a second section with `LD D,D` .. `LD E,E` (op2) inside op1. An exit closes the innermost open pass of its
section, so keep the pairs properly nested. An `LD B,B` that the program uses for its own purposes counts as a
marker too. If that happens, choose other pairs at the start (`opcode_pairs`) or turn the markers off.

The columns: `median` / `p95` are ranks of the kept passes (computed when read), `max %` is the worst pass against
the section's budget, `over` counts the passes over it ([3a](#3a-budgets-percentiles-periods-a-games-frame-handler)).

### 3a. Budgets, percentiles, periods: a game's frame handler

Code you did not write: find the handler from the profile (`cpuprofile` names `sub_B2B2 ... interrupt`), read its
entry and its `EI : RET` from the disassembly, and time it with a budget (`@T`). A pair with no exit
(`name=ENTRY:`) is a **period**: each visit of the entry closes one turn of the loop and opens the next, so it
measures the loop's rate. Dizzy X (128K), 500 frames; the handler jumps to `#5F9B`, its `EI` is at `#5FE1`:

```text
analyze_performance {"action":"section_timer","op":"start","opcodes":false,"sections":["isr=#5F9B:#5FE1@20000","tick=#5F9B:"]}
control_execution   {"action":"run_frames","frames":500}
analyze_performance {"action":"section_timer","op":"status"}
```

```text
section          entry..exit      count      min   median      p95      avg      max  net max    int   max %     over
isr              #5F9B..#5FE1       500    11294    11854    15065    12266    18431    18431      0   92.2%        0
tick             #5F9B..loop        499    70897    70908    70918    70908    70919    70919    499  100.0%        0
isr: budget 20000 T, 0 over
tick: budget 70944 T (the frame + the INT window), 0 over
unpaired: 0 exits with no entry, 0 passes left without their exit, 1 open now
```

- The handler takes 11.9k T in the median and 18.4k at worst (26 % of the frame), inside its 20000 T budget.
- `tick` runs once a frame, 70897..70919 T around the 70908 T frame: the acceptance moves inside the INT window. A
  period's default budget is the frame plus that window, so `over` counts only turns that lost a frame.
- Without `@T` a section's budget is the frame. `@frame` says so explicitly.
- `int` counts the acknowledges inside a pass. A turn that starts in the handler ends at the next acknowledge, before
  that interrupt returns, so its time stays in `net` too: net time leaves out only interrupts that return inside the
  pass.

### 4. Add, change and remove address pairs (also while it runs)

```text
analyze_performance {"action":"section_timer","op":"add","kind":"address","pair":"nops=0x8002:0x800C"}
analyze_performance {"action":"section_timer","op":"update","name":"nops","pair":"nops=0x8003:0x800C"}
analyze_performance {"action":"section_timer","op":"remove","name":"nops"}
```

An edit answers the pairs now and the results:

```text
Section timer: update
3 marker pair(s):
- op1=#40:#49 (opcode)
- op2=#52:#5B (opcode)
- nops=#8003:#800C (address)
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
section-timer on, 1194 passes, 2389 marker hits, frame 71680 T
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
section          entry..exit      count      min   median      p95      avg      max  net max    int   max %     over
op1              #40..#49 op       1194       44       44       44       44       44       44      0    0.1%        0
op2              #52..#5B op          0        0        0        0        0        0        0      0    0.0%        0
nops             #8003..#800C         0        0        0        0        0        0        0      0    0.0%        0
unpaired: 0 exits with no entry, 0 passes left without their exit, 1 open now

# one frame later:
Section timer
section-timer on, 3583 passes, 5974 marker hits, frame 71680 T
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
section          entry..exit      count      min   median      p95      avg      max  net max    int   max %     over
op1              #40..#49 op       2389       44       44       44       44       44       44      0    0.1%        0
op2              #52..#5B op          0        0        0        0        0        0        0      0    0.0%        0
nops             #8003..#800C      1194       36       36       36       36       36       36      0    0.1%        0
op1: budget 71680 T (the frame), 0 over
nops: budget 71680 T (the frame), 0 over
unpaired: 0 exits with no entry, 0 passes left without their exit, 2 open now
```

- `kind: "opcode"` adds an opcode pair: `{"pair":"inner=h:l"}`, or `"#64:#6D"` (named `opN`).
- `update` keeps the kind of the pair.
- `update` drops the results of that section only. Here `op1` kept its count; `nops` started from zero.

### 5. Switch the opcode markers off and on

```text
analyze_performance {"action":"section_timer","op":"opcodes","opcodes":false}
analyze_performance {"action":"section_timer","op":"opcodes","opcodes":true}
```

Off keeps their pairs, and on brings the same pairs back. To choose the markers when you start:

```text
analyze_performance {"action":"section_timer","op":"start","opcode_pairs":["frame=#40:#49"],"stack":true,"capacity":1000}
analyze_performance {"action":"section_timer","op":"start","sections":["nops=0x8002:0x800C"],"opcodes":false}
```

A start replaces the running timer and starts its results afresh.

### 6. Read the passes (paging, SP, stack words)

```text
analyze_performance {"action":"section_timer","op":"status","offset":0,"limit":2}
```

```text
Section timer
section-timer on, 1194 passes, 2389 marker hits, frame 71680 T
opcode markers on: frame = LD B,B (#40) start / LD C,C (#49) end
section          entry..exit      count      min   median      p95      avg      max  net max    int   max %     over
frame            #40..#49 op       1194       44       44       44       44       44       44      0    0.1%        0
passes 194..195 of 1194 (section frame t gross net int sp pc stack):
frame 104 11691 44 44 0 #5BF5 #8001 #0048 #5C3B #3683 #5B66 #265C #FF00 #0000 #FF00
frame 104 11751 44 44 0 #5BF5 #8001 #0048 #5C3B #3683 #5B66 #265C #FF00 #0000 #FF00
kept the last 1000 of 1194 passes (a ring of 1000, 194 overwritten); the statistics count them all
```

- The text lists the page one pass a line (`section frame t gross net int sp pc [stack words]`). In
  `structuredContent` a pass row is `[name, frame, t, gross, net, interrupts, sp, pc, tinframe]`, plus the 8 stack words at the
  start when the timer was started with `stack: true`. `pc` is the start marker's address (an opcode pair may sit in
  several places; a section's `starts` lists the first 8). `tinframe` is `t` in TTD time: with a time-travel
  recording, `ttd seek` to `frame` + `tinframe` puts the machine at the start of that pass (the debuggers do it on a
  double click). With `stack` the first word is the return address of the routine (when it was
  called).
- `passes_total` counts every pass. `passes_kept` is the ring (the last `capacity`).
- `passes_overwritten` = total - kept. `first` is the number of `passes[0]` since the start.
- Page with `offset += len(passes)` until a page is shorter than `limit`.
- `limit` is capped at 10000 per call. Without `offset` / `limit`, `status` answers the table only.

### 7. Switch it off: free the memory

```text
emulator_manage {"action":"feature","name":"sectiontimer","enabled":false}
```

```text
Feature sectiontimer: off
opcode markers off: the feature 'sectiontimer' is off
```

Read the results you need **before** this. Switching the feature off drops them.

### Sprinter and Next

```text
emulator_manage {"action":"feature","name":"st","enabled":true}
-> Feature st: on
   opcode markers off: Sprinter: its PLD accelerator takes LD r,r of one register as commands; the timer is running with 0 marker pair(s)
analyze_performance {"action":"section_timer","op":"start","opcodes":true}
-> WebAPI returned HTTP 400: Bad Request: opcode markers are not available on this machine: Sprinter: its PLD accelerator takes LD r,r of one register as commands (code: invalid_argument)
```

Use address pairs there (`op: add`, `kind: address`).

### In the debuggers

A human sees the same timer in the **Section timer** side tab of both Qt debuggers (unreal-qt's embedded debugger
and eCat, after Devices): the feature switch, the opcode markers and why not, the pairs, the statistics and the
passes. What an agent changes over MCP or the WebAPI shows there at the next refresh, and what is changed there shows
in the agent's next read. It is for people: agents keep using the tools above
([breakpoints-and-traces §10](../../docs/emulator/design/debugger/breakpoints-and-traces.md#10-section-timing)).

## WebAPI

`$BASE` is `http://localhost:8090/api/v1` and `$EMU_ID` is the instance id
([_common/setup.md](../_common/setup.md)). The MCP tools above forward to these routes. Once another client holds
run control (an MCP agent does as soon as it changes something), a changing call needs the run-control session: take
it with `POST $BASE/emulator/$EMU_ID/control/session` (`{"client":"me"}`), send its `session` as the
`X-Unreal-Session` header and release it with `DELETE .../control/session` at the end. Reads need no session.

```bash
# 1. on (the answer: detail + opcode_markers + pairs); off: every action but stop / clear is a 409
curl -s -X PUT "$BASE/emulator/$EMU_ID/feature/sectiontimer" -H 'Content-Type: application/json' \
     -d '{"enabled":true}' | jq '.detail, .opcode_markers'
curl -s "$BASE/emulator/$EMU_ID/feature/sectiontimer" | jq .detail

# 2. the pairs
curl -s "$BASE/emulator/$EMU_ID/section-timer/markers" | jq '.pairs[] | {name, kind, text}'

# 4. edit the pairs (also while it runs)
curl -s -X POST "$BASE/emulator/$EMU_ID/section-timer" -H 'Content-Type: application/json' \
     -d '{"action":"add","kind":"address","pair":"nops=0x8002:0x800C"}' | jq -r .text
curl -s -X POST "$BASE/emulator/$EMU_ID/section-timer" -H 'Content-Type: application/json' \
     -d '{"action":"update","name":"nops","pair":"nops=0x8003:0x800C"}' | jq -r .text
curl -s -X POST "$BASE/emulator/$EMU_ID/section-timer" -H 'Content-Type: application/json' \
     -d '{"action":"remove","name":"nops"}' | jq -r .text

# 5. opcode markers off / on, or a start of your own
curl -s -X POST "$BASE/emulator/$EMU_ID/section-timer" -H 'Content-Type: application/json' \
     -d '{"action":"opcodes","enabled":false}' | jq .opcode_markers.text
curl -s -X POST "$BASE/emulator/$EMU_ID/section-timer" -H 'Content-Type: application/json' \
     -d '{"action":"start","stack":true,"capacity":100,"opcode_pairs":["frame=b:c"]}' | jq -r .text

# 6. the passes, a page at a time (limit at most 10000; the answer says the limit it used)
curl -s "$BASE/emulator/$EMU_ID/section-timer?offset=0&limit=2" \
     | jq '{passes, first, passes_total, passes_kept, passes_overwritten, limit}'
curl -s "$BASE/emulator/$EMU_ID/section-timer?limit=0&text=true" | jq -r .text

# 7. off: everything freed
curl -s -X PUT "$BASE/emulator/$EMU_ID/feature/sectiontimer" -H 'Content-Type: application/json' \
     -d '{"enabled":false}' | jq .message
```

Live answers:

```text
# POST /section-timer -> 409
the feature 'sectiontimer' is off: switch it on first (PUT /feature/sectiontimer {"enabled": true}; it starts the timer with the default markers)
# PUT /feature/sectiontimer -> 200
detail: opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end; the timer is running with 2 marker pair(s)
message: Feature 'sectiontimer' enabled: opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end; the timer is running with 2 marker pair(s)
# GET /section-timer/markers -> 200
{"name": "op1", "kind": "opcode", "text": "op1=#40:#49"}
{"name": "op2", "kind": "opcode", "text": "op2=#52:#5B"}
# POST /section-timer -> 200 (add)
3 marker pair(s):
- op1=#40:#49 (opcode)
- op2=#52:#5B (opcode)
- nops=#8002:#800C (address)
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
# POST /section-timer -> 200 (update)
3 marker pair(s):
- op1=#40:#49 (opcode)
- op2=#52:#5B (opcode)
- nops=#8003:#800C (address)
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
# GET /section-timer?offset=0&limit=2 -> 200
{"passes": [["nops", 105, 19, 36, 36, 0, 23541, 32770, 19], ["op1", 105, 11, 44, 44, 0, 23541, 32769, 11]], "first": 0, "passes_total": 2388, "passes_kept": 2388, "passes_overwritten": 0, "limit": 2}
# POST /section-timer -> 200 (remove)
2 marker pair(s):
- op1=#40:#49 (opcode)
- op2=#52:#5B (opcode)
opcode markers on: op1 = LD B,B (#40) start / LD C,C (#49) end; op2 = LD D,D (#52) start / LD E,E (#5B) end
# POST /section-timer -> 200 (opcodes)
0 marker pair(s):
opcode markers off: turned off (opcode markers off)
# POST /section-timer -> 200 (start)
opcode markers on: frame = LD B,B (#40) start / LD C,C (#49) end
# GET /section-timer?offset=0&limit=2&text=true -> 200
{"passes": [["frame", 106, 65671, 44, 44, 0, 23541, 32769, 65671, [72, 23611, 13955, 23398, 9820, 65280, 0, 65280]], ["frame", 106, 65731, 44, 44, 0, 23541, 32769, 65731, [72, 23611, 13955, 23398, 9820, 65280, 0, 65280]]], "first": 1094, "passes_total": 1194, "passes_kept": 100, "passes_overwritten": 1094, "limit": 2}
section-timer on, 1194 passes, 2390 marker hits, frame 71680 T
opcode markers on: frame = LD B,B (#40) start / LD C,C (#49) end
section          entry..exit      count      min   median      p95      avg      max  net max    int   max %     over
frame            #40..#49 op       1194       44       44       44       44       44       44      0    0.1%        0
unpaired: 0 exits with no entry, 0 passes left without their exit, 1 open now
passes 1094..1095 of 1194 (section frame t gross net int sp pc stack):
frame 106 65671 44 44 0 #5BF5 #8001 #0048 #5C3B #3683 #5B66 #265C #FF00 #0000 #FF00
frame 106 65731 44 44 0 #5BF5 #8001 #0048 #5C3B #3683 #5B66 #265C #FF00 #0000 #FF00
kept the last 100 of 1194 passes (a ring of 100, 1094 overwritten); the statistics count them all
# PUT /feature/sectiontimer -> 200
detail: opcode markers off: the feature 'sectiontimer' is off
message: Feature 'sectiontimer' disabled: opcode markers off: the feature 'sectiontimer' is off
```

Page through all the passes in Python:

```python
offset, rows = 0, []
while True:
    page = emu.get(f"/section-timer?offset={offset}&limit=10000")
    rows += page["passes"]
    offset += len(page["passes"])
    if len(page["passes"]) < 10000:
        break
for name, frame, t, gross, net, interrupts, sp, pc, tinframe, *stack in rows:
    ...
```

## Pitfalls

- **Forgot the feature.** `the feature 'sectiontimer' is off: switch it on first`: switch it on (step 1). Switching it
  on also starts the timer with the default markers.
- **Turned it off too early.** Off frees the results. Read the passes first.
- **`run_frames` and `break_if`.** `run_frames` measures but never stops at a `break_if`. Use `run_until` with
  `breakpoints: true` for the stop.
- **Address and opcode marker on one instruction.** Both are applied in nesting order: the exits of the innermost
  open passes first, then the entries. Equal bounds of the two kinds therefore both count.
- **A pass that crosses an interrupt.** `gross` includes the handler and `net` does not. `interrupts` says how many
  landed inside.
- **Opcode markers in a program that uses `LD B,B` itself** (some do, as padding or as a debugger hook): use
  `opcodes: false` and address pairs, or other `opcode_pairs`.
