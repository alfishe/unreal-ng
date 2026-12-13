# 10. Field trials and recipes

Every feature of the plan passed its unit and plane tests, and two ran on real software (ATE: plan, capture, `irq`;
Dizzy X: peephole). That shows the features work, not that they answer real questions about real programs. This step
runs each feature on real games and demos in the way an agent would use it (MCP first), hunts real faults with them,
fixes what the trials find in the emulator, and writes the recipes from the answers captured live.

| | |
|:--|:--|
| **Depends on** | steps 1-13 |
| **Output** | trial log (§3), emulator fixes found on the way, recipes (§4), skill links |
| **Rule** | a recipe shows answers captured from a real run, never invented ones (the `.recipe/` convention) |

## 1. Questions the trials must answer

For every feature:
1. Does it answer a real question on a program nobody prepared for it, in a few calls?
2. Are the defaults right (sizes, thresholds, what is on), the texts readable, the refusals helpful?
3. What did it find: a guest fault, an emulator fault, a timing property worth knowing?
4. What is the shortest effective way to use it: the recipe's core.

## 2. Matrix

Programs from `testdata/loaders` (the license notes in `testdata/NOTICE.md`).

| Feature | Programs | The question |
|:--|:--|:--|
| `irq` capture, guards, `late` (step 2) | IntTest+ (an interrupt test), Satisfaction, Eye Ache, Insult (multicolour demos that hold DI over the frame), Dizzy X, Green Beret RZX (tracking `rzx`) | which frames lose INT and where; does the IntTest+ verdict match the counters; does a demo's frame-perfect effect lose INT on Pentagon vs 128K |
| Section timer budgets, percentiles, periods (step 3) | Dizzy X main loop, an Eye Ache effect, ATE parts | does the game's frame fit its budget (p95, over); which demo part runs over a frame |
| Profile paths, folded / speedscope (step 10) | Dizzy X, ATE | where the frame time goes by call path; does the flame graph read |
| Invariants (step 11) | the 7 Dizzy X competition entries (TAP), Dizzy X / Y snapshots, Binary Love | stack overflow, writes into code, reads of never-written RAM (`write_before_read`), the screen written outside a band: real guest bugs |
| Peephole (step 12) | Dizzy X entries, Binary Love, an ATE part | which hints are real, which are noise; adjacent pairs |
| Test plans, headless, compare (steps 5-9) | a Dizzy X entry (load, input schedule, screen `similar`), an AY tune on 128K vs Pentagon (`unreal-wavcmp`) | a regression plan for a game in one file; how two machines' sound differs |
| Skills (step 13) | the trials themselves through the installed skills | do the skills lead an agent to the right tool (recorded, no A/B spend) |

## 3. Trial log

Run 2026-12-11 against `unreal-qt -platform offscreen` through MCP (a small client sending one tool call per line),
the headless plans through `unreal-qt --headless --plan`. Answers trimmed.

### 3.1 `irq` (step 2)

| Program, machine | Answer | Verdict |
|:--|:--|:--|
| IntTest+ (Pentagon), 500 frames | 500 raised, 500 accepted, 0 missed; latency 1..4 T. The program's own bar puts the INT length in its "norm" zone | agrees |
| Insult part 1, Eye Ache part 1, ATEbit (Pentagon), 1500 frames | 0 missed each; latency up to 21 T | clean on the machine they were written for |
| Vibrations (Pentagon / 128K) | 120 / 151 missed, all `missed_di` in the first 120-150 frames (an intro with DI), at `$5B90`, `$5ED7`, `$6237`; none after | the start-up part holds DI over the frame; the demo proper loses nothing |
| **Eye Ache part 1 (128K)** | 92 missed in 1500 frames, **every second frame, all at `$7E82`**, T 1883 | a Pentagon demo on a shorter frame (70908 vs 71680 T): the effect's DI section reaches the next pulse every other frame. A compatibility fact found in two calls |
| Green Beret RZX (48K) | `tracking: rzx`, 0 raised, 500 masked | as designed |
| Across the Edge (step 2's run) | 91 missed, 58 in the ROM's `MASK-INT` | see 04 §7.2 |

Lessons for the recipe: the T of a miss is where the window ended (`T 1883` on the 128K: INT at 1846 + 36 T); a place
in RAM 5 at `$5B00-$5BFF` carried a 128K ROM system label (`STRIP2+12`, `STOO+3`) that means nothing in a program
that put its own code there (fixed after step 16: data labels no longer name a code address; the ROM's paging
routines there, `STOO` among them, are code labels and still name it). Guards were not exercised on a real program (none of these has a known busy flag); the
unit tests cover them.

### 3.2 Section timer (step 3)

Dizzy X (128K), the ISR found from the profile (`$B2B2` -> `JP $5F9B`, `EI : RET` at `$5FE1`):

```
section          entry..exit      count      min   median      p95      avg      max  net max    int   max %     over
isr              #5F9B..#5FE1       500    11395    11854    14974    12268    18587    18587      0   92.9%        0
isr: budget 20000 T, 0 over
```

Two faults found and fixed:
- **A period sharing its entry with a closed section got nothing** when the closed section came first in the list
  (`isr=#5F9B:#5FE1`, `tick=#5F9B:`): the open passes were a nesting stack, the period opened above the ISR pass at
  the same instruction, and the ISR's exit dropped it ("500 passes left without their exit"). A period now nests in
  nothing: other sections' exits and re-entries keep it, and closing it ends nothing else
  (`SectionTimerStats_Test.PeriodSurvivesTheExitOfASectionWithTheSameEntry`).
- **A period's default budget was the frame**, so an INT-paced loop (turns 70897..70919 T on a 70908 T frame) counted
  32-39 % of its turns over without losing a frame. The default for a period is now the frame plus the INT window
  (`PeriodBudgetAllowsTheInterruptWindow`); after the fix: 99 turns, 0 over.
- `tools/verification/mcp/test_section_timer.py` still expected the table before step 3's columns (found by the
  pre-landing `run_all.py`); updated.

### 3.3 Profile paths (step 10)

Dizzy X (128K), `cpuprofile start paths=true`, 500 frames, `export format=folded`: 31 lines, the ISR's tree
`sub_72CC;sub_B2B2;sub_D72B;sub_DA7B;sub_DAF4 880993` reads at once. Fault: the MCP schema's `format` enum lacked
`folded` and `speedscope` (the description named them), so a client that checks arguments against the schema could
not ask for a flame graph. Fixed with a test (`AnalyzePerformance_FormatEnumOffersTheFlameGraphExports`).

### 3.4 Invariants (step 11)

Dizzy X (Pentagon, `Dizzy X.sna`, Sinclair keys 7 / 9 / 6 scheduled over 1100 frames: walks, jumps, falls in the water
and loses a life). The code ranges from `coverage_read` (2473 addresses executed), merged across gaps under 64 bytes;
rules `readonly` over them, `sp_within $5E00..$5F9A`, `exec_only_in $0000-$3FFF, $5F9B-$C3FF`:

```
42295 violation(s) (40295 past max_violations, counted only)
Places (rule, address, instruction), most first:
     17568  code (code_overwritten): address $72B1 (RAM 5) at PC $72A2, first #0, last frame 1099
     17568  code (code_overwritten): address $72B5 (RAM 5) at PC $72AD, first #1, last frame 1099
       710  code (code_overwritten): address $82D2 (RAM 2) at PC $8311, first #9818, last frame 908
  ... 85 more place(s)
```

- `code`: two self-modifying operands at `$72B1` / `$72B5` written about 16 times a frame (the inner loop of
  `sub_72CC`), then the game's variables at `$82A7-$8310`, which the gap merging pulled into "code".
- `stack`: 208, all from PC `$76D5`, SP `$6068..$6BA8`: the sprite output pops the graphics through SP
  (`LD SP,nn` / `POP`), a technique, not a fault.
- `exec`: 0.

Fault: before the fix `violations` listed records only, and the first 2000 were all the two SMC bytes; the other 86
places were invisible. **Places** now count every violation by (rule, address, instruction) with the first record
and the last frame, most first, in `violations` (`top`, default 10) on every plane
(`InvariantRules_Test.PlacesCountEveryViolationMostFirst`). Recipe lessons: take `readonly` ranges from the executed
ranges without merging gaps, read the places first, and expect `sp_within` to flag stack-pointer graphics.

### 3.5 Peephole (step 12)

Binary Love I (Pentagon), 1000 frames: 234 findings over 866 sites, 66 self-modifying sites left out; the top ones are
`LD BC,$0000` / `LD HL,$0000` / `LD A,$00` repeated at three addresses each in RAM 6 (an unrolled routine loaded three
times), `ld b,h` at `$5B13` 3340 times. Readable and ranked; the RAM 5 `$5B00` labels (`STOO+3`, `OLDAF+1`) are the
128K ROM's and mislead here (fixed after step 16: the data label `OLDAF` no longer names a site, see TODO).

### 3.6 Plans, headless, compare (steps 5-9)

- **A regression plan for Dizzy X** (`--headless --plan`, the snapshot as the start): `input` (right 120 frames, jump,
  right), `run_frames 500`, `expect_screen similar` against a reference captured by the same plan's first version,
  `expect irq:missed = 0`, `expect irq:accepted = 500`, the plan's own `exec_only_in` rule with `fail`. Exit 0, SSIM
  1.0. Without the jump: exit 9, `the screen check 'similar' does not hold (actual 0.6322, expected 0.98); pc $5F9D`,
  the state in the report. Fault: the line printed the fractions in 17 digits; now 4 (`PlanReport_Test.
  FractionsInTheFailureLineAreShort`).
- **Sound on two machines** (Across the Edge part 2, 20 s of the master mix, `audio_capture to_file`):
  `unreal-wavcmp` Pentagon vs 128K: spectral 0.376, envelope 0.292, **drift +8.7 ms/s**, RMS ratio 1.36: FAIL, and
  the drift is the frame rates' ratio (50.08 / 49.65 Hz). Pentagon vs Pentagon: byte-identical WAVs, 1.000, PASS.
- Found outside this plan: `analyze_performance coverage_read` and `capture_media audio_status` answered a header
  line and nothing else in text, the data only in `structuredContent`, which agents do not get by default. Fixed
  after step 16 for every MCP read that forwarded a headline only (13 sites), see TODO.

### 3.7 Skills (step 13)

The trials used the tools the skills name (`irq`, `invariants`, `peephole`, `analyze_performance`,
`capture_media`, plans); every call above is one a skill points to. No agent A/B (it costs model use; the owner's
call).

## 4. Recipes

New, in `.recipe/analysis/` (the style of `section-timer-markers.md`: a question table, the rules, MCP first, the
answers captured live in §3):

| Recipe | Feature |
|:--|:--|
| `interrupt-diagnostics.md` | `irq` status, capture, guards, `late`, plan metrics; reading a miss (DI vs HALT vs the frame end) |
| `invariants.md` | the rule file, the four rule kinds, `fail` in a plan, chasing a record back with TTD |
| `peephole-hints.md` | the report, rule meanings, what to ignore (SMC, data-dependent sites) |
| `profile-paths.md` | path trie, folded / speedscope export, reading a flame graph of a frame |

New in `.recipe/testing/`: `test-plans.md` (a plan for a game or demo: start, input, run, expect, metrics, headless
exit codes, determinism) and `compare-screens-and-sound.md` (`unreal-ssim`, `unreal-wavcmp`, `expect_screen
similar`).

Updated: `section-timer-markers.md` (budgets, percentiles, periods, Inspeccy spans), `INDEX.md` (task rows), the
`README.md` entry table where a call belongs there, the skills (each links its recipe instead of the reference doc
where a recipe now exists), `articles/` one case study if a trial finds a real bug worth telling end to end.

### 4.1 Written (2026-12-11)

`.recipe/analysis/interrupt-diagnostics.md`, `invariants.md`, `profile-paths.md`, `peephole-hints.md`,
`.recipe/testing/test-plans.md`, `compare-screens-and-sound.md`; `section-timer-markers.md` re-captured with the step 3
columns and a new section 3a (budgets, percentiles, a period on Dizzy X's handler); `INDEX.md` rows; the skills link
the recipes. Every answer quoted is from §3's runs or re-captured on the final build. The trials also fixed the MCP
`plan` tool's description (it named neither `expect_screen similar`, the `irq:` metrics, nor the plan's `start` and
`invariants`; `McpTools_Test.Plan_DescriptionNamesEveryOperationAndMetric`) and a stale anchor in 04.

## 5. Done when

- every row of §2 has a §3 entry with a verdict;
- every emulator fault found is fixed with a test, or filed in TODO with its reproduction;
- the recipes exist, every answer in them is from §3's runs, and `tools/verification/skills/test_skills.py` plus the
  recipe link check pass.
