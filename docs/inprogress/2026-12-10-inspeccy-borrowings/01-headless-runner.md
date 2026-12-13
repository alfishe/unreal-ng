# F1. `unreal-run`: a Qt-free one-shot runner

Part of [Inspeccy borrowings](README.md). Deferred on 2026-12-10, then **built** on the owner's ask on 2026-12-12 as
`unreal-runner` in `apps/unreal-runner/`. Reference: [unreal-runner.md](../../emulator/tools/unreal-runner.md).
No hot-path change.

## Implementation (2026-12-12)

The owner asked for a headless client in `apps/`, optimized for memory and start-up speed, without breaking the core.

**What was built:**
- The runner's options and the run are a library (`unreal-runner-lib`); the binary and the tests link it.
- The budget becomes a test plan (F2): `run_frames`, `run` (with `until_pc`) or `run_until`. A budget past one
  step's limit becomes a `repeat`.
- A second plan reads the end state and writes the screenshot and the checkpoint. The plan engine does the work and
  its output policy, so the runner adds no run or output code of its own.

| Design item | State |
|:--|:--|
| Name and place | `unreal-runner` (the owner's name), `apps/unreal-runner/`, built by default (`UNREAL_RUNNER`), no Qt |
| Machine: `--model`, `--ram`, `--data-dir` | done; `--config-override` not done |
| Media: `--snapshot`, `--tape`, `--disk F[:drive]`, autostart | done (a disk boots TR-DOS, a tape gets `LOAD ""` through the command typer on the runner's thread); `--resume` with its sidecar not done |
| Budgets: `--tstates`, `--frames`, `--seconds`, `--until-pc ADDR[@page]`, `--until-text`, `--until-screen stable[:N]`, `--max-frames` | done; `--until-if` added (the frame-watch condition) |
| Input: `--keys` | done; `--type` not done |
| Symbols: `--labels` | done; `--sld`, `--listing` not done |
| Outputs: `--out-dir`, `--status`, `--screenshot`, `--checkpoint`, `--audio`, `--no-status` | done; `--video`, `--frames-out` not done |
| Analysis flags (`--spans`, `--profile`, `--irq`, `--peephole`, `--invariants`) | not done: a `--plan` reaches the invariants (its `invariants` root) and the metrics (`irq:`, `span:`) |
| Plans: `--plan`, `--plan-out` | done |
| Tooling: `--version`, `--help` | done; `--capabilities`, `--exit-codes inspeccy`, `--stop-on-reset` not done |
| Exit codes 0, 1, 2, 3, 4, 9 (§4) | done; 7 (an invariant violation) is not separate: a plan's `fail` rule gives 9 |
| Status document (§7) | done, without `cpu_load` and `screen`; adds `time.startup_ms` and `process.peak_rss_kb` |
| Determinism (§8) | done: the RAM starts zeroed; a test compares two runs' screenshots and snapshots |

**Start-up and memory** (measured; the table is in the reference):
- Against `unreal-qt --headless --plan`: 0.05-0.09 s instead of 1.6-3.4 s, and 40-45 MB peak RSS instead of 280 MB.
- One core change: `Screen::SetPresentRing(false)`, a process-wide opt-out that is on by default. It drops the
  window's 12-frame present ring and the copy into it at every frame end:
  - Pentagon start-up 56 to 42 ms;
  - 3000 frames 2.8 to 2.2 s;
  - peak RSS 45 to 40 MB.
- Tried and dropped:
  - **Sharing the OPL4 resampler tables between resamplers alike.** A MoonSound's four have four parameter sets,
    so nothing was shared and nothing was gained.
  - **A lazy MoonSound wave ROM fingerprint.** TTD reads it when the device registers, at machine creation.
- Left as they are:
  - The NeoGS flash hash. The persisted-flash path and the state report name it.
  - Switching the sound off without `--audio`. About 20 % of a run, but the feature switch writes `features.ini` and
    the cards still run.

## 0. Why deferred, and what is done instead

`unreal-qt --headless --script f.lua --exit-on-script` already runs a program without a window and ends with the
script's exit code (`unreal-qt/src/headless/`, `tools/verification/headless/test_headless_runner.py`). It also has:
- direct, deterministic runs (`run_frames`, `run_tstates`, `run_until`);
- muted sound;
- per-instance ports.

The value Inspeccy's CLI brings is in what such a run can *do*: plans ([F2](02-test-plans.md)), span figures
([F3](03-span-statistics.md)) and interrupt counts ([F4](04-interrupt-diagnostics.md)). All three are verbs on
every plane, Lua included, so the existing headless path gets them for free:

```lua
return plan_run("plan.json").ok and 0 or 9
```

Done instead of a new client:
- `unreal-qt --headless --plan plan.json [--plan-out result.json]` is sugar for the line above (exit 0 / 9, report
  written);
- the plan's `capture` / `checkpoint` steps give the screenshot and the saved state.

What only a separate Qt-free binary would add, and why it can wait:

| Gain | Weight now |
|:--|:--|
| CI hosts without Qt | the CI builds unreal-qt anyway |
| startup in milliseconds, not about 2 s an instance | matters for thousands of cases, not today's suites |
| no listening ports at all | `--port-base auto` already isolates instances |

The design below is kept for when one of these becomes real. Its parts that do not depend on a new binary are moved
into F2: the output-path policy (never write beside an input, refuse aliases), the checkpoint format choice (from
`SnapshotSaveFormats()`; SPG is load-only) and the determinism tests.

## 1. Goal

Run a program with one command, without a GUI, a server or a script language, and get files plus an exit code:

```sh
unreal-run --model PENTAGON --disk testdata/loaders/trd/across_the_edge_by_demarche.trd \
  --seconds 240 --out-dir scratch/ate --screenshot last.png --status status.json --checkpoint last.sna
echo $?   # 0: budget reached
```

The same binary runs [test plans](02-test-plans.md) (`--plan plan.json`). It is meant for:
- regression tests in CI;
- agents that want one tool call per experiment;
- bisecting a behaviour change between builds.

## 2. What exists and is reused

| Need | Existing API |
|:--|:--|
| Create a machine of a model, with config overrides | `EmulatorManager::CreateEmulatorWithModel(id, model, level, &err, configOverride)` (`configs/<model>/unreal.ini`) |
| Load media | `Emulator::LoadSnapshot`, `LoadTape`, `LoadDisk(path, drive)`, `.zxp` / RZX loaders |
| Run on the caller's thread, deterministically | `RunTStates`, `RunNFrames`, `RunFramesUntil` (frame watches: OCR text, screen stable / changed, condition), `RunUntilCondition` |
| Breakpoints / taps for `--until-pc` | `BreakpointManager` exec breakpoints, physical (page) breakpoints |
| Screenshot | `Screenshotter` (`ScreenshotSource::Live`: the frame as drawn, no present delay; PNG / GIF) |
| State report | `StateNode` / `devicestate.cpp` (the JSON the planes return) |
| Save state | `Emulator::SaveSnapshot` (format from the extension: SNA, Z80, SZX, NEX; `SaveFormat` in `snapshotcapture.h`) + `SnapshotSaveFormats()`, which lists what the current machine can be saved as and why not (behind `/snapshot/formats`) |
| WAV | `audiocapture` analyzer |
| Video | `core/recording` (ffmpeg / GIF) |
| Keyboard script | `keyboard-injection` / input sequences on the planes |

The runner adds:
- argument parsing;
- output path policy;
- the exit-code mapping;
- the status document;
- the driving loop (load → run → outputs).

No new emulation code.

## 3. Command line

| Group | Options |
|:--|:--|
| Machine | `--model NAME` (a `configs/` model; default: from the snapshot, else the config default), `--ram KB`, `--config-override key=value` (repeatable), `--data-dir DIR` (where `configs/`, `rom/`, `symbols/` are; default: beside the binary, then `UNREAL_DATA_DIR`) |
| Media | one or more of `--snapshot F`, `--tape F`, `--disk F[:drive]`, `--resume F` (a snapshot written by `--checkpoint`); `--autostart` (default on: the model's boot-to-media path, as the GUI's open) |
| Budget (one is required, except with `--plan`) | `--tstates N`, `--frames N`, `--seconds S` (emulated), `--until-pc ADDR[@page]`, `--until-text "TEXT"`, `--until-screen stable[:N]`; `--max-frames N` caps the `--until-*` ones (default 3000) |
| Input | `--keys FILE` (frame-stamped events, the planes' input script syntax), `--type "TEXT"` |
| Symbols | `--labels F` (repeatable, any format `LabelManager` loads), `--sld F`, `--listing F` |
| Outputs | `--out-dir DIR` (default `./unreal-run-out/`), `--status F` (default `status.json`), `--screenshot F`, `--checkpoint F`, `--audio F.wav`, `--video F` (mp4 / gif, through `core/recording`) or `--frames-out PATTERN --frames-every N`, `--no-status` |
| Analysis (each an existing or new analyzer, off unless asked) | `--spans F` ([F3](03-span-statistics.md)), `--profile F` (the CPU profile's `report` JSON), `--irq F` ([F4](04-interrupt-diagnostics.md)), `--peephole F` ([F5](05-peephole-hints.md)), `--invariants F` + `--exit-on-violation` ([F6](06-live-invariants.md)) |
| Plans | `--plan F` ([F2](02-test-plans.md)), `--plan-out F` |
| Tooling | `--version`, `--capabilities` (JSON: versions of the plan schema, the status schema and each analyzer's report, the models, the snapshot formats), `--help` |

Numbers accept `$8000`, `#8000`, `0x8000`, `8000h`, `32768`, as everywhere in unreal-ng. A model name is matched as
the planes match it (`GET /api/v1/emulator/models`).

## 4. Exit codes

| Code | Meaning |
|:--|:--|
| 0 | the budget was reached, or the `--until-*` condition held |
| 1 | the `--until-*` condition did not hold within `--max-frames` |
| 2 | the CPU stopped: HALT with interrupts off, an invalid opcode where the model rejects it, a reset trap if asked (`--stop-on-reset`) |
| 3 | an input could not be read or parsed, or an output could not be written |
| 4 | an invalid command line or incompatible options (refused before anything runs) |
| 7 | an invariant violation with `--exit-on-violation` ([F6](06-live-invariants.md)) |
| 9 | a plan step failed (an assertion, a missed `until_pc`, a call that did not return) ([F2](02-test-plans.md)) |

Only codes 0, 3, 4, 7 and 9 mean the same as in Inspeccy. Inspeccy's 1 (invalid opcode), 2 (HALT with DI),
5 (reset trap) and 6 (deliberate DI; HALT) are merged into 2 here, with the detail in `status.json`
`exit.reason`, and code 1 is reused for "the `--until-*` condition did not hold". Its 8 (until-pc reached) is
folded into 0, because reaching an asked-for stop is success. A script that checks Inspeccy's codes needs a mapping
for 1, 2, 5, 6 and 8; `--exit-codes inspeccy` provides it.

## 5. Output policy

- Every relative output path is relative to `--out-dir`.
- **Nothing is written beside an input** unless that is asked for explicitly (Inspeccy wrote `<image>.out.sna` next
  to the disk image).
- Before anything runs, the runner checks:
  - no output aliases an input, including through symlinks and hard links;
  - no two outputs share a path;
  - every output directory can be created.
- Outputs are written once, at the end (or at the plan steps that ask for them). A failure after the run still
  writes the status, so the failure state can be inspected.
- `--frames-every N` writes every N-th frame, and the printed / recorded frame rate is the real one (Inspeccy's
  `--video-fps` was silently ignored).

## 6. Checkpoints and resume

- `--checkpoint F` saves through `Emulator::SaveSnapshot`. The format comes from the extension. Without one, the
  runner picks the most complete format from `SnapshotSaveFormats()`: SZX for the classic machines, NEX for the
  Next. `SaveSnapshot` itself has no picker; it refuses a format the machine cannot take.
- The save formats are SNA, Z80, SZX and NEX. SPG is load-only, so TS-Conf, ATM, Sprinter and similar machines have
  no complete save format today.
- A machine with no complete format is refused before the run, with the reason `SnapshotSaveFormats()` gives. The
  run does not save a partial state silently.
- `--resume F` is `--snapshot F` plus the runner's own sidecar `F.run.json`. It holds:
  - the frame / T-state position;
  - the media paths and their SHA-1;
  - the input-script progress.
- A resumed `--frames N` therefore counts from the saved position. A changed medium is a warning, not a silent
  difference.
- Open question Q2 ([README §9](README.md#9-open-questions)): a single-checkpoint TTD container as the
  full-state format for every machine.

## 7. The status document

`status.json`, schema `unreal-run-status` version 1. Every field is produced at the end from existing state.

| Field | Content |
|:--|:--|
| `tool` | `{name, version, build, git}` |
| `inputs` | `{model, media [{kind, path, sha1}], rom [{slot, path, sha1}], options}` |
| `exit` | `{code, reason, pc, page, opcode}` |
| `time` | `{frames, tstates, emulated_ms, wall_ms}` (`wall_ms` is informative only, the one field excluded from determinism comparisons) |
| `cpu` | registers, IFF, IM, HALT, the current slot mapping (as the planes' state report) |
| `interrupts` | `{accepted, missed, by_reason}` ([F4](04-interrupt-diagnostics.md); `missed` is always present, the counters are always on) |
| `cpu_load` | `{busy_pct, halt_tstates, per_frame {median_busy_pct, max_busy}}` (from the profile's HALT accounting, when cheap; else omitted) |
| `screen` | `{digest, displayed_page, border}` (the frame watch's digest: a fast change check) |
| `outputs` | each written file with its kind and size |
| analyzer sections | `spans`, `irq`, `peephole`, `invariants`, `plan`: compact figures, with the full report in its own file |

## 8. Process model and determinism

- One `Emulator`, created and driven on the main thread. `StartAsync` is never called, so there is no emulation
  thread, no throttling and no audio device (sound is rendered into the capture buffer only).
- There are no automation servers in the process: the runner links `unrealng::core`, not the automation planes.
  The one exception is the header-only `core/automation/common/answerbudget.h`, used for the text form of plan
  reports. It moves to `core/src/common/` if that include proves awkward.
- With identical inputs, binary and options, two runs produce identical status files (except `wall_ms`) and
  identical screenshots, WAVs and checkpoints. A test enforces it (§10).
- Turbo / speed settings do not exist here: a direct run is as fast as the host allows.

## 9. Integration

- Location: `apps/unreal-run/` (Q1). Target `unreal-run`, built by default, with no Qt dependency. `tools/build/build.sh unreal-run`.
- Packaging: shipped with the release next to `unreal-qt`, with the same `data/` tree.
- The runner is a front end, not a plane: the verbs it drives (load, run, plan, analyzers) exist on all six planes.
  Anything the runner can do, a Lua / MCP client can do through `plan` ([F2](02-test-plans.md)).
- Docs:
  - `docs/emulator/tools/unreal-run.md` (reference);
  - a recipe `.recipe/run/one-shot-runner.md`;
  - a row in `command-interface.md` for each new verb (the runner itself adds none).

## 10. Tests

| Test | Where | What |
|:--|:--|:--|
| Argument parsing and validation | `core/tests/…/runner/` (the parser is a small library linked into both the runner and the tests) | every option; conflicting budgets; bad numbers; unknown model → code 4, before any run |
| Path policy | same | an output aliasing an input (path, symlink, hard link) → 4; two outputs on one path → 4; nothing written beside inputs by default |
| End to end | `tools/verification/runner/test_runner.py` (CTest) | each exit code with a tiny in-RAM program (no ROM): HALT + DI → 2; `--until-pc` hit → 0, miss → 1; I/O error → 3 |
| Determinism | same | two runs, byte-identical outputs except `wall_ms`; a split run (`--frames 100 --checkpoint`, then `--resume --frames 100`) against a straight `--frames 200`, compared on the machines whose format is complete (48K, 128K, Pentagon with SZX) |
| Real load | same, `TestTier::Long` equivalent (`UNREAL_LONG_TESTS=1`) | ATE from TRD on Pentagon 60 s: exit 0, a non-empty WAV, `interrupts.missed` recorded; the screenshot at a fixed frame compared by SSIM ([F7](07-compare-tools.md)) with an `unreal-qt --headless` screenshot of the same frame |

Cost: none for the emulator. The runner's own speed is reported (the ATE 240 s run against Inspeccy's 16 s on the
same Mac) but not gated, as the test guidelines ask.
