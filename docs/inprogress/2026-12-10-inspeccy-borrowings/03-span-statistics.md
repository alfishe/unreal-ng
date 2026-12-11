# F3. Span statistics: percentiles, budgets, periods; folded call paths

Part of [Inspeccy borrowings](README.md). Priority P1. Extends two existing analyzers; no new per-instruction work
when they are off, and none added to the profile unless paths are asked for.

## 1. Goal

Answer "does this routine fit its budget **every** frame, and how bad is its worst frame?" with figures a person
or an agent can act on:
- count, min, **median**, **p95**, max, mean;
- the budget (the frame or an explicit limit), the share of it used, and how many passes overran;
- where the worst pass started, so a second run can stop just before it.

Today the section timer gives count / min / max / mean (gross and net of interrupts) and the worst pass's location.
Median, p95, budget and overrun counts are missing, and a loop period (start-only span) has to be faked with a
second marker.

## 2. What exists

`SectionTimerAnalyzer` (`core/src/debugger/analyzers/sectiontimer/`):
- address pairs (entry, exits) and opcode marker pairs; execution taps on the markers;
- gross and net time (net = minus the interrupts inside the pass); recursion handling;
- a ring of the last `capacity` passes (default 100,000), `Stats` per section (`count`, `min`, `max`, `sum`, the net
  triple, `interrupted`, `maxFrame` / `maxT` / `maxPc`);
- `BreakIf` stops at a pass meeting a condition; planes, Qt pane, `NC_SECTION_TIMER`.

Inspeccy's span report has nothing the timer cannot hold. The timer already does more than Inspeccy here (net time,
opcode markers, break on budget).

## 3. Additions to the section timer

| Addition | Design |
|:--|:--|
| **Percentiles** | median and p95 of gross and net time, per section, computed **at read time** from the kept passes: copy the section's elapsed values out of the ring, `std::nth_element` twice. The report says what they cover: `percentiles: {basis: "all" \| "last", passes: N}`. `last` when the ring overwrote passes of that section. Cost at read: O(capacity): about 1 ms for the default 100,000, up to about 0.1 s at `kMaxCapacity` (10 M). The copy is taken under the timer's lock and sorted outside it, so marker hits wait only for the copy. |
| **Exact percentiles past the ring** (option `histogram: true`) | a per-section log-linear histogram, 64 sub-buckets per power of two: ≤ 1.6 % relative error, about 64 × 32 × 4 bytes = 8 KiB per section. One index computation and increment per closed pass. Basis `all`. Off by default ("naive first"); taken when a real case needs passes beyond the ring. |
| **A clock that survives a speed change** (prerequisite) | today the timer's clock is `frame_counter * _frameT + t`, with `_frameT` fixed at `Start` (`sectiontimeranalyzer.cpp`). After a mid-run clock-multiplier change, a pass that crosses a frame end gets the wrong length. The timer moves to an accumulated clock: a base advanced by each frame's actual scaled length at the frame end (`onFrameEnd`), plus `t`. One add per frame; the per-hit cost is unchanged. |
| **Budget** | per section `budget` (T-states) or `budget: "frame"` (default when the spec does not say): the machine's scaled frame length when the pass closed, so turbo changes are followed. Report `budget_t`, `max_pct`, `median_pct`, `p95_pct`, `over_budget` (passes over it). `over_budget` is counted per pass (one compare); the shares are computed at read time. |
| **Period sections** | a section with an entry and no exit: each visit closes the previous pass and opens the next. Measures one turn of a main loop, interrupts included. Spec text `name=ENTRY:` (empty exit list) or `{"name":..., "start":...}` in JSON. |
| **Worst pass, resumable** | already kept (`maxFrame`, `maxT`, `maxPc`). Add `max_tstate_abs` (absolute T-state since power-on / the run's start, the clock `--tstates` and `run_tstates` count in). a plan `run` of `<it - margin>` T-states followed by `checkpoint` then stops just before it. |
| **Open at end** | the open passes at read time are reported (`open: N`), not counted. Inspeccy's `open_at_end` and `reentered` map to the existing orphan / drop counters; the report names them the same way. |

The JSON keeps every existing field. New fields are added, nothing is renamed. Text form: one line per section,
for example `handler n=5008 min=812 med=1904 p95=2210 max=6120 (8.5% of 71680) over=0`.

## 4. Cost

| State | Cost |
|:--|:--|
| Timer off | unchanged: nothing |
| On, without histogram | per closed pass: the existing stats update + one compare for `over_budget`. Percentiles at read time: O(n) per section, n ≤ capacity (100,000 values: well under a millisecond) |
| On, with histogram | + one `std::countl_zero`, shift and increment per closed pass |

Passes are rare compared with instructions: a frame handler closes 50 times a second, a tight inner loop marker at
most a few thousand. The marker hits themselves go through the existing tap path, which is unchanged.

Proof: `BM_Prof_*` with the timer on and a handler section, before / after (expect noise); one row with a marker
inside an inner loop (worst case: one pass per few dozen T-states), reported.

## 5. Planes

No new verb: the section timer's verbs get the fields.
- `start` / `add` take `budget`, `histogram`, period sections.
- `result` returns the new figures.
- [F2](02-test-plans.md) plans read them as `span:<name>.<field>` metrics.
- headless: the section timer's existing Lua verbs (or a plan), the result read at the end.

The spec file uses the same JSON as the REST body. An Inspeccy `spans` file (`{"version":1,"spans":[{name, start,
end?, budget_cycles?}]}`) is accepted and translated, with two documented differences:
- **Re-entry.** Inspeccy keeps the open span on a second visit to `start` (`reentered`). The timer drops the open
  pass and restarts it, unless `recursive` is set. The import sets neither; it reports the difference, and the
  figures can differ for a span whose start is visited twice before its end.
- **Page qualification.** Inspeccy markers may carry a physical `page`. `Section` has Z80 addresses only, so a
  page-qualified marker is refused with a message.
- Later: page-qualified sections (the taps already support physical addresses), which lifts the refusal.

## 6. Folded call paths for flame graphs

The CPU profile has the shadow call stack and attributes self T-states per routine with callers. A flame graph
needs **self T-states per call path**, which it does not keep.

**Design: a path trie, only with `paths: true`.**
- Each shadow-stack frame keeps a node id in a trie of paths (`node = child(parent, routine)`). A push looks the
  child up in a small open-addressed table keyed by (parent, routine); a pop restores the parent id kept in the
  frame.
- Self T-states are booked to the top frame's node in `CloseSelf`, where the routine's self time is booked now
  (lazily): one extra add.
- Limits: `kMaxPathNodes` (default 262,144). Past it, new paths go to an `[overflow]` child of the parent, counted.
- **Stack repairs.**
  - When the shadow stack drops its oldest frame at `kMaxDepth` (`DropFrame(0)`), the remaining frames' node ids
    describe paths that no longer start at the root. They keep their ids, and the export marks those lines with a
    `[truncated]` root.
  - When a middle frame is dropped (an SP resync, an abandoned frame), the frames above it are re-parented: their
    node ids are recomputed from the new parent, a walk up to `kMaxDepth` lookups on a rare event, counted as
    `path_repairs`.
- The trie and its table are preallocated at start, so the existing lock-free readers never see a reallocation.
- Export: `export format=folded` writes Brendan Gregg's collapsed-stack text (`main;update;draw_sprite 123456`).
  Speedscope, `flamegraph.pl`, Perfetto and TTD Studio read it. `format=speedscope` writes the JSON form with
  frame names.
- Names: labels where known, else `sub_<page>_<addr>`, as the profile names them now.

**Cost.**
- Off (default): the per-instruction `Step` is templated and picked at start (`PickStep`), so it gains nothing.
  The flow handler `OnFlow` is one static function that already tests `_settings.beam` at run time; `paths` adds a
  second such test there and in `CloseSelf`. That is one predictable branch per flow event (CALL / RST / RET /
  interrupt), not per instruction.
- On: one hash lookup per flow event, one add per booking.

Proof: `BM_Prof_*` "profiling" profile, paths off / on, reported in this document. The no-paths profile must stay
within noise of master.

**Planes.** The profile's `start` takes `paths`; `export` takes `folded` / `speedscope` on every plane;
Headless: the profile's existing Lua verbs, with `export` format `folded`.

### 6.1 Implementation (step 10, 2026-12-11)

- `Settings::paths` (`start paths=true`, needs `stack`; another `paths` value starts a fresh window). The trie
  (`PathNode{parent, routine, self}` x 262,144, 4 MiB) and its open-addressed table (524,288 slots, at most half full,
  2 MiB) are allocated at the first activation that asks for them and kept, so the lock-free readers never see a
  reallocation. Node 0 is the root (code outside any call), node 1 `[overflow]`.
- `Push` computes `PathChild(TopNode(), rid)` and keeps the node in the `Frame`; `CloseSelf` adds the stretch to the
  top frame's node beside the routine's self; `PublishTop` publishes the top node, so a read adds its open stretch as
  `SelfNow` does for routines. Marks copy the paths' selves, so `since` works for both flame formats.
- **No repairs needed, unlike the design above.** Frames leave the shadow stack only from the top (`PopTop`,
  `AbandonAt`, the dispatch replacement) or, at `kMaxDepth`, from the bottom (`DropFrame(0)`). A middle frame is never
  dropped, so no frame's path changes and there is nothing to re-parent (no `path_repairs`). When the oldest frame is
  dropped, the frames above keep their full paths: the dropped frames are still their callers, so the lines stay true
  and no `[truncated]` root is needed.
- Exports in `profilecontrol.cpp` (`FlameExport`): `folded` names each node once in id order (a parent is always made
  before its children), one sorted line per path with self T-states; `speedscope` is a `sampled` profile, one sample
  per path, the T-states as the weight. Both refuse with 409 when the profile has no paths.
- Planes: the `paths` option and the formats go through `profile::Execute`; the lists that name them were updated
  (CLI word `paths` and usage, MCP schema and pass-through, OpenAPI, the Python and Lua help).
- `ProfilePaths_Test` (6 cases, `core/tests/debugger/analyzers/profile/profileanalyzer_test.cpp`): A->B->C, A->C and C
  from the root with every line exact, the speedscope form equal to it; recursion D->D to depth 5 (one node per
  depth); an IM 2 handler under the halted routine it interrupted; a dropped return address (the path does not
  deepen); a trie capped by `SetPathCapacityForTest` overflowing into `[overflow]` while the stack passes
  `kMaxDepth`; the checks, a mark and the CLI word. Each checks that the paths add up to the total and, without
  overflow, a routine's paths to its self.

**Cost (measured 2026-12-11).** A = step 9 (`d6ba8663b`), B = A + step 10; gcc 13, Release, LTO, the Linux build
host (load 26-114). Instructions of the whole benchmark process (`perf stat -e instructions:u`, 3 runs a side
interleaved, median; run spread under 40 k). `BM_CpuProfileFrame_*` (`core/benchmarks/debugger/cpuprofile_frame_benchmark.cpp`,
605 frames) gained `/3`: the defaults plus `paths=true`.

| Benchmark | A | B | B - A |
|:--|--:|--:|--:|
| `BM_CpuProfileFrame_48K/0` (profile off) | 6,022.08 M | 6,021.94 M | -0.14 M (code layout: nothing on this path changed) |
| `BM_CpuProfileFrame_48K/1` (on, no paths) | 6,659.34 M | 6,659.22 M | -0.12 M: the same as off, so paths off cost nothing measurable |
| `BM_CpuProfileFrame_48K/3` (on, paths; B only) | | 6,680.17 M | +20.95 M over `/1`: +0.31 %, about 35 k instructions a frame (the ROM's key scan: ~1,000 calls a frame) |
| `BM_CpuProfileFrame_Dizzy/0` (profile off) | 6,513.57 M | 6,513.21 M | -0.36 M (code layout) |
| `BM_CpuProfileFrame_Dizzy/1` (on, no paths) | 7,042.74 M | 7,042.38 M | -0.36 M: the same as off |
| `BM_CpuProfileFrame_Dizzy/3` (on, paths; B only) | | 7,045.57 M | +3.18 M over `/1`: +0.045 % |

A first build published the top node in `PublishTop` unconditionally: +2.9 M on `48K/1` (0.044 %, about 5
instructions a flow event). The store now runs only with paths, and `/1` matches A. `BM_Prof_*` rows are not used here:
they run for a minimum time, so their instruction counts follow the iteration count, not the cost (they swung
35-48 G between runs of the same binary), and the profile is off in all of them.

## 7. Tests

| Test | What |
|:--|:--|
| `SectionTimerPercentiles_Test` | a routine with known pass lengths (a counted loop, length varied per pass by a table in RAM): median / p95 exact against the table; basis `last` after the ring wraps; histogram within 1.6 % |
| `SectionTimerBudget_Test` | `over_budget` counts with `budget: "frame"` on 48K and Pentagon (different frame lengths); budget follows a turbo change mid-run (Pentagon turbo, or a model with a clock switch) |
| `SectionTimerClock_Test` | a pass that crosses a frame end after a clock-multiplier change has the right length (fails on the current `frame * _frameT` clock) |
| `SectionTimerPeriod_Test` | a main loop with HALT: period = frame length ± jitter; interrupts included |
| `SectionTimerWorst_Test` | `max_tstate_abs` → a second run stopped at it minus N lands inside the worst pass's frame |
| `ProfilePaths_Test` | a hand-built call tree (A→B→C, A→C, recursion D→D up to depth 5, an interrupt handler): folded lines and totals exact; self T-states sum equals the profile's total; trie overflow counted; a stack deeper than `kMaxDepth` keeps full paths; a dropped return address does not deepen the path (§6.1: no repairs needed) |
| Existing section timer and profile tests | unchanged results with the new options off |
| Cross-check (one-off) | the same 48K program in Inspeccy `--span-stats` and here: same count; min / median / max within the models' timing difference (expected equal on uncontended code) |

## 8. Implementation (step 3, section timer)

Where the build differs from §3-§5:

- **The clock** is a core counter, not the timer's own: `EmulatorState::cpu_t_states`, the CPU T-states of the
  closed frames, each at its scaled length, added in `Core::AdjustFrameCounters` (one add per frame on every machine).
  The analyzer's `onFrameEnd` was not used: it does not run during TTD replay passes, and the main loop's
  `t_states` counts base T (`+= config.frame`), not CPU T. The counter is not machine state (not in snapshots, TTD
  checkpoints or the state hash) and is monotonic: a reset or a TTD restore does not move it back, which also
  removes the old clock's jump backwards on a restore. `frame_t` set explicitly keeps the old clock.
- **Budgets and periods are part of the section text**, so every plane and the live edits (`add`, `update`) take them
  with no new parameter: `name=ENTRY:EXIT@T`, `NAME@frame`, `name=ENTRY:` (period). `PairText` writes the budget back.
  JSON: `budget` (T or `"frame"`), `period`, and per section `budget_t`, `over_budget`, `max_pct`, `median_pct`,
  `p95_pct`.
- **Percentiles**: nearest rank, gross and net, from the kept passes at read time; `GetResult(offset, limit,
  withPercentiles = true)`. The Qt pane's page reads pass `false`. The histogram option is not built (no case needs
  passes beyond the ring yet).
- **`max_tstate_abs`** is the worst pass's start on the timer's clock (`cpu_t_states` + T): CPU T-states since the
  emulator was created, the same clock on both runs of a plan that starts from the same state.
- **Inspeccy import**: `Spec::spansFile` (CLI `spans FILE`, Lua `spans_file`, Python `spans_file=`, REST / MCP
  `spans_file`); `SectionsFromInspeccySpans` turns the file into section texts. `page` is refused; the result's
  `notes` names the re-entry difference. Inspeccy's `max_samples` is ignored (the ring's `capacity` plays its role).
- **Text table** gained median, p95, max % of the budget and the passes over it, then one line per section with its
  budget and, when the ring dropped passes, what the percentiles cover.

Tests: `core/tests/debugger/analyzers/sectiontimer/sectiontimer_stats_test.cpp` (percentiles exact against the kept
passes, a wrapped ring, read without percentiles, budgets in T and the frame, a bad budget, a period, a host speed
change x1 → x2 read right by the new clock, `max_tstate_abs` on the clock, the import and an imported period run).
The existing section timer, Qt pane and plane tests pass unchanged.

### 8.1 Cost of step 3 (measured 2026-12-10)

A = step 1 (`56423546c`), B = A + step 3; gcc 13, Release, LTO, the Linux build host. Instructions of the whole
benchmark process (`perf stat -e instructions:u`, 3 runs a side, median; time is not resolvable on that shared host,
see [04 §7.1](04-interrupt-diagnostics.md#71-cost-of-step-1-measured-2026-12-10)). New benchmark
`BM_SectionTimerFrame_Pentagon` (`core/benchmarks/debugger/sectiontimer_frame_benchmark.cpp`): a Pentagon in a tight
loop, 1000 frames, about 84 passes a frame.

| Benchmark | A | B | B - A |
|:--|--:|--:|--:|
| `BM_SectionTimerFrame_Pentagon/0` (timer off) | 8,646.3 M | 8,646.3 M | -4 k (run spread 14 k) |
| `BM_SectionTimerFrame_Pentagon/1` (one section, 84 passes a frame) | 8,901.4 M | 8,904.6 M | +3.2 M: about 38 instructions a pass |
| `BM_SectionTimerFrame_Pentagon/2` (+ a period section; B only) | | 8,918.7 M | |
| `BM_HostFrame_Pentagon_Fast` (the `cpu_t_states` add) | 9,069.1 M | 9,069.2 M | +0.002 % |
| `BM_HostFrame_48K_Fast` | 9,103.4 M | 9,103.4 M | -0.000 % |

A pass costs about 3,000 instructions of the timer already (two taps, the lock, the ring); the budget compare, the
frame budget (`BaseToCpuT`), the period test and `maxStart` add about 38 (1.3 % of the timer, 0.036 % of the frame in
this worst case). Off, nothing. A first count with the benchmark reading the results at the end showed +15 M: the
read-time percentiles over the 84,000 kept passes, outside the timed loop; the benchmark no longer reads them.

