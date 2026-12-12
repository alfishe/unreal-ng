# unreal-runner: the one-shot runner

`unreal-runner` runs a ZX Spectrum program with one command and writes files plus an exit code. It does not need a
window, a server or a script. It links the core only: no Qt, no automation planes, no listening ports. One machine
runs on the process's own thread (direct runs, never the emulation thread), so a run is deterministic and as fast as
the host allows. Sources: [`apps/unreal-runner/`](../../../apps/unreal-runner/). Design:
[F1](../../inprogress/2026-12-10-inspeccy-borrowings/01-headless-runner.md).

```sh
unreal-runner --disk testdata/loaders/trd/across_the_edge_by_demarche.trd --seconds 240 \
  --out-dir scratch/ate --screenshot last.png --checkpoint last --audio ate.wav
echo $?   # 0: the budget was reached
```

It is meant for:
- regression runs in CI and mass runs: thousands of cases, one process each;
- agents that want one tool call per experiment;
- bisecting a behaviour change between builds.

A running emulator (unreal-qt, its planes) does the same through the `plan` verb, with
`unreal-qt --headless --plan` as the scripted form.

## Command line

| Group | Options |
|:--|:--|
| Machine | `--model NAME` (a model or machine variant as the planes take it: `48K`, `128K`, `PENTAGON`, ...). Default: the snapshot's model, `PENTAGON` for a disk, else the config default. `--ram KB`; `--data-dir DIR` (where `configs/` and `rom/` are when they are not beside the binary; also `UNREAL_DATA_DIR`) |
| Media | any number of `--snapshot F` (at most one), `--tape F`, `--disk F[:A-D]`. A bare file argument is one of these by its extension. They load in the order given. `--no-autostart`: only insert |
| Budget (one is required, except with `--plan`) | `--frames N`, `--seconds S` (emulated: frames at the model's INT rate), `--tstates N`, or the conditions `--until-pc ADDR[@PAGE]`, `--until-text TEXT`, `--until-screen stable[:N]`, `--until-if EXPR`, capped by `--max-frames N` (default 3000, at most 200,000). `--until-text`, `--until-screen` and `--until-if` combine (any of them ends the run); `--until-pc` stands alone |
| Input | `--keys LIST`: `frame:KEY[+KEY][*hold],...` (hold in frames, default 2), counted from the budget's start, as the planes' key schedules |
| Symbols | `--labels F` (repeatable, any format the label manager loads) |
| Outputs | `--out-dir DIR` (default `unreal-runner-out`; relative output paths are under it), `--status F` (default `status.json`), `--no-status`, `--screenshot F` (PNG of the frame where the run stopped), `--checkpoint F` (a snapshot: the format by the extension; without one, the most complete format the machine has), `--audio F` (WAV of the master mix of the whole run) |
| Plans | `--plan F` (a [test plan](../design/control-interfaces/command-interface.md#test-plans-plan) instead of a budget), `--plan-out F` (its report as JSON) |
| Other | `-v` / `--verbose` (the machine's warnings; twice: info), `--version`, `--help` |

Numbers take `$8000`, `#8000`, `0x8000`, `8000h` or decimal, as everywhere in unreal-ng. Every option takes its value
as the next argument or after `=` (`--frames=100`).

### Autostart

- **A disk in drive A** boots TR-DOS and runs it, as the GUI's open does (`Emulator::AutostartDisk`; an MGT disk on
  the +D follows its own plan).
- **A tape** gets `LOAD ""` typed into the ROM editor by the command typer, which proves every key. A 128K-family
  machine leaves its menu for 48 BASIC first. The frames this takes are run before the budget and are counted in
  `time.frames`. A typing failure does not stop the run: it is in `inputs.media[].autostart_message`.
- **A snapshot** starts where it was saved.

## Exit codes

| Code | Meaning |
|:--|:--|
| 0 | the budget was reached, the condition held, or the plan passed |
| 1 | the condition did not hold within `--max-frames` (`--until-pc` not reached) |
| 2 | the CPU stopped: HALT with interrupts off at the end of a budget run (a plan judges its own end) |
| 3 | an input could not be read or loaded, or an output could not be written |
| 4 | an invalid command line, an unknown model, incompatible options, an output on an input (refused before anything runs); an invalid plan (refused when the machine has started, before the plan runs) |
| 9 | a plan step failed (`--plan`), or a run step stopped for another reason (an invariant's `stop`) |

The codes are the design's ([F1 §4](../../inprogress/2026-12-10-inspeccy-borrowings/01-headless-runner.md#4-exit-codes));
Inspeccy's own codes 1, 2, 5, 6 and 8 have no counterpart here.

## Outputs and the status document

- **Nothing is written beside an input.** Before anything runs, the runner refuses an output that is an input (by
  path, symlink or hard link) and two outputs on one path; it creates the outputs' folders.
- **A failure still writes the status**, so the state where it failed can be inspected.
- **stdout** holds one summary line (`unreal-runner: budget (exit 0), 12000 frames, startup 43 ms, wall 22124 ms`),
  and with `--plan` the plan's text report before it, written when the run ends. Everything the core prints during
  the run (its log, `-v`) goes to stderr.

`status.json` (schema `unreal-runner-status`, version 1):

| Field | Content |
|:--|:--|
| `tool` | `name`, `version`, `git` (branch@commit) |
| `inputs` | `model`, `ram_kb`, `media [{kind, path, sha1, drive?, autostarted?, autostart_message?}]`, `plan?` |
| `exit` | `code`, `reason` (`budget`, `condition`, `not_met`, `halt_di`, `plan_passed`, `plan_failed`, `stopped`, `invalid`, `io`), `message?` |
| `time` | `frames`, `tstates` (since the machine was created), `emulated_ms`, `startup_ms` (process start to a created machine), `wall_ms` (the last two vary from run to run) |
| `interrupts` | `accepted`, `missed` (INT pulses the CPU did not take, as `state interrupts` counts them) |
| `state` | the end state as the plan's `read_state` gives it: `pc`, `sp`, `page`, `halted`, registers, 8 stack words |
| `plan` | with `--plan`: the plan's report |
| `outputs` | each file written: `kind` (`screenshot`, `checkpoint`, `audio`, `plan_out`; a plan's own captures and checkpoints too), `path` (absolute; a checkpoint without an extension has the format's), `size` |
| `process` | `peak_rss_kb` |

## Determinism

The RAM starts zeroed (the shipped configs fill the screen pages with noise at power-on), and the machine runs only
when the runner runs it. Two runs with the same inputs, binary and options write the same screenshots, checkpoints
and WAVs, and the same status except `startup_ms`, `wall_ms` and `peak_rss_kb` (a test enforces it for pictures
and snapshots).

## Startup and memory

The runner keeps to what a one-shot run needs:
- **No Qt, no planes, no ports.** Only the core and its data are linked.
- **No present ring.** The window's present ring is 12 frame copies, about 4.9 MB for a 352 x 288 machine, and every
  frame end copies the finished frame into it. The runner turns it off with `Screen::SetPresentRing(false)` before
  creating its machine. The captures read the frame as drawn, which at a direct run's frame-end stop is the
  finished frame.
- **No symbol bundles** unless a plan or a condition may name ROM symbols: about 0.7 MB of label files and the ROM
  hashing they need.
- **Logging muted** unless `-v` is given.

Measured on the Linux build host (2 x Xeon E5-2696 v4, release build, 2026-12-12). Startup is from process start to
a created machine; peak RSS is the process's high-water mark.

| Run | Startup | Wall | Peak RSS |
|:--|--:|--:|--:|
| `unreal-qt --headless --plan` (run_frames 50, Pentagon) | | 1.6-3.4 s | 280 MB |
| `unreal-runner --frames 50` (Pentagon), before the ring change | 55 ms | 0.09 s | 45 MB |
| `unreal-runner --model 48K --frames 1` | 15 ms | 0.02 s | 34 MB |
| `unreal-runner --model PENTAGON --frames 1` | 42 ms | 0.05 s | 40 MB |
| `unreal-runner --model PENTAGON --frames 3000` (60 s emulated) | 42 ms | 2.2 s | 42 MB |
| the same with the present ring (before) | 56 ms | 2.8 s | 45 MB |
| Across the Edge from TRD, 240 s emulated, screenshot + SZX + WAV | 43 ms | 22 s | 44 MB |

Where the rest goes:
- **Pentagon starts slower than 48K** (42 ms against 15 ms) because of the sound cards its config fits: NeoGS (2 MB
  of RAM, a 512 KB flash read and hashed), MoonSound (a 2 MB wave ROM read and fingerprinted, four polyphase
  resampler tables designed) and the TSFM.
- **About 20 MB of the RSS are the binary's own code pages.** They are file-backed and clean, so the processes of a
  mass run share them. A process's own memory is about 14 MB: the framebuffer, the machine's pages, the sound cards.

## Tests

- **`unreal-runner-tests`** (`apps/unreal-runner/tests`; it runs beside the `core-tests` shards in `test.sh`). It
  covers:
  - the options and their refusals;
  - the output policy (an alias, a hard link, two outputs on one path);
  - whole runs in the process on a 48K program the test writes as an SNA: exit codes 0, 1, 2, 3, 4 and 9, the
    status, the screenshot, the checkpoint, two runs giving identical files;
  - a plan's verdict over the HALT check, a plan's capture on the runner's `--screenshot` path refused, the
    process-wide switches (the present ring, `UNREAL_SYMBOL_BUNDLES`) put back after a run.
- **`PresentRingOff_Test`** (`core/tests/emulator/video/present_latch_test.cpp`): the readers without the ring, and
  the default coming back.
