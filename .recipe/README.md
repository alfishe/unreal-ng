# Unreal-NG for agents: start here

Recipes for driving the Unreal-NG emulator through its MCP server (preferred) or the WebAPI. This page is the whole
entry: the calls most tasks need, then one recipe per task. Read only the recipe of your task;
[INDEX.md](INDEX.md) lists every recipe, [_common/conventions.md](_common/conventions.md) the notation and session rules.

## The calls most tasks need

Any tool answers its own documentation without running: `help:true`, or `help:"<action>"` for one action and the
arguments it takes. `target:"auto"` picks the only machine.

```text
emulator_manage   {"action":"preset","model":"48k","replace":true}   # a clean machine, PAUSED at frame 0
load_software     {"path":"/abs/path/game.z80"}                        # absolute: .sna .z80 .szx .tap .tzx .trd .scl ...
load_software     {"path":"game.tap","autostart":true}                 # tape: types LOAD "" and plays
emulator_manage   {"action":"feature","name":"fasttape","enabled":true}   # before it: ROM-loader blocks load fast
load_software     {"path":"disk.trd","autostart":true}                 # disk: boots drive A
control_execution {"action":"run_frames","frames":250}                 # 50 frames = 1 s of machine time, then paused
control_execution {"action":"resume"}                                  # needed before typing in real time
inspect_state     {}                                                   # registers + disassembly + screen text (OCR)
inspect_state     {"aspects":["audio_ay"]}                             # also fdc, video, memory_map, ttd, ...
type_input        {"action":"type","text":"PRINT 2+2","tokenized":true}   # one BASIC line, ENTER not pressed
type_input        {"action":"tap","key":"ENTER"}
type_input        {"action":"schedule","keys":["10:p*20","40:o*30"]}   # game input: the next run plays it
control_execution {"action":"run_until","keys":"10:p*20","record":true,"condition":"M(#816B) = 0"}   # input + TTD + run + check
capture_media     {"action":"screenshot","include_image":true}         # when the OCR text is not enough
invoke_api        {"method":"GET","path":"/api/v1/emulator/{id}/tape"}   # anything else: search_api finds the route
```

Whole BASIC programs go in as a listing, not keystrokes: `invoke_api` POST `/api/v1/emulator/{id}/basic/inject`
`{"program":"10 ...\n20 ..."}` (a paused machine is fine), then `resume` and POST `/basic/run`
`{"command":"RUN","wait_report":true}`.

## Debugging a program: the loop

1. Record a run past the failure: `control_execution {"action":"run_until","record":true,"keys":"10:p*20, 40:o*30",
   "condition":"M(#816B) = 0","max_frames":3000}` starts the recording, plays the input and stops where the condition
   first holds, in one call (or `time_travel start`, `run_frames`, `time_travel stop`).
2. Find the moment: `find_event` (a condition over memory / registers) or `find_last` (who last wrote an address).
3. Ask why: `cause_chain` (`addr` or `reg`), `backtrace`, `memory_at`; `seek` there to look around.
4. Patch with `memory_access`, then prove it with the minimum: one run past the failure point, one look at the
   result. `control_execution {"action":"run_until","condition":"M(#816B) != 1 && M(#816B) != 255","max_frames":3000}`
   checks a condition at every frame end: it stops at the first frame where it holds, or says it never did. With
   input: `keys` in the same call (it replaces a queued schedule; what the run did not reach is dropped). After a
   `load_software` that is two calls. `release_all`, a reset and a load drop a queued schedule. Do not re-verify what
   a call already answered.

## One recipe per task

| Task | Recipe |
|:--|:--|
| A machine: models, presets, several instances | [_common/setup.md](_common/setup.md), [_common/machines.md](_common/machines.md) |
| Tape: blocks, `LOAD ""`, fast load, seeking | [run/tape-fastload.md](run/tape-fastload.md), [media/insert-tape.md](media/insert-tape.md) |
| Disk: boot, catalog, sectors, `RUN "name"` | [run/autostart-disk.md](run/autostart-disk.md), [media/disk-sector-and-catalog-inspection.md](media/disk-sector-and-catalog-inspection.md), [run/manual-trdos-run.md](run/manual-trdos-run.md) |
| Snapshots, RZX (play, record) | [media/load-snapshot.md](media/load-snapshot.md), [media/play-rzx.md](media/play-rzx.md) |
| BASIC: type, inject, run, read back | [run/basic-inject-extract.md](run/basic-inject-extract.md) |
| Keyboard, joystick, mouse | [input/keyboard.md](input/keyboard.md), [input/joystick.md](input/joystick.md), [input/mouse.md](input/mouse.md) |
| Starting a game from its title screen | [analysis/game-start-input.md](analysis/game-start-input.md) |
| Waiting for something instead of sleeping | [analysis/waiting-and-watching.md](analysis/waiting-and-watching.md) |
| Breakpoints, conditions, stepping | [analysis/breakpoints-and-events.md](analysis/breakpoints-and-events.md), [analysis/conditional-breakpoints.md](analysis/conditional-breakpoints.md), [analysis/execution-control-and-stepping.md](analysis/execution-control-and-stepping.md) |
| A bug: who wrote this byte, time travel | [articles/bug-hunt-ttd.md](articles/bug-hunt-ttd.md), [analysis/ttd-reverse-debugging.md](analysis/ttd-reverse-debugging.md) |
| Memory search, regions, writes, paging | [analysis/memory-search-map-and-regions.md](analysis/memory-search-map-and-regions.md) |
| Port I/O, sound chips, cards | [analysis/port-trace.md](analysis/port-trace.md), [peripherals/turbosound.md](peripherals/turbosound.md), [peripherals/audio-mixer-and-capture.md](peripherals/audio-mixer-and-capture.md) |
| Screenshots, video | [media/agent-screenshot-view.md](media/agent-screenshot-view.md), [media/video-recording.md](media/video-recording.md) |
| Symbols, listings, assembling | [analysis/symbols-listings-and-source-stepping.md](analysis/symbols-listings-and-source-stepping.md) |
| Reverse engineering a whole program | [articles/game-reverse-pipeline.md](articles/game-reverse-pipeline.md) |
| One command per case, no session: boot / reach / plan verdicts, mass runs, CI, bisect (`unreal-runner`) | [testing/one-shot-runner.md](testing/one-shot-runner.md) |
| A specific model (Pentagon, Scorpion, Next, TS-Conf, Sprinter, ATM, Profi) | its file in [machines/](machines/) |
| Anything else | [INDEX.md](INDEX.md) |

## Rules agents forget

- A preset machine is paused: `run_frames` runs it; real-time input (`type_input`) needs `resume` first.
- If the user takes control back, calls answer `revoked_by_user`: stop, do not retry, ask the user.
- Disk autostart works on drive A only. Loading media into a stopped TTD session wipes its history.
- Test artifacts go to `scratch/`.
