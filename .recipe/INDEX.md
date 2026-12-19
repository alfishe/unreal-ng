# Recipe library index

Every recipe, by category, and the long task table. Agents start at the short [entry](README.md) and come here when
its table has no row for the task. Conventions every recipe uses: [_common/conventions.md](_common/conventions.md).

## Picking recipes for a task

Most tasks need 2-3 recipe files, not the library. Don't read a whole
category folder "just in case" — each recipe states its own scope in its
first paragraph; if that doesn't match your task, go back to the index
below instead of skimming further.

**Step 1 — machine model, only if the task depends on it.** If the task
names or implies a specific model (Pentagon/Scorpion/Profi/ATM/TS-Conf/Sprinter/Spectrum),
read that one `machines/<model>.md` file for its port map and known
gotchas. The other machine files document different hardware and won't help — skip
them entirely. Don't know the model yet? `_common/machines.md` is the
comparison table. Sound-card work (GS/MoonSound/TurboSound/Covox) is the
same idea one level down: read the one matching `peripherals/*.md` file,
skip the others.

**Step 2 — what are you actually doing?** Pick the one row below that
matches; it names the recipe(s) for that action.

| If the task is... | Read... | Skip |
|:--|:--|:--|
| First call of the session / no instance yet | [_common/setup.md](_common/setup.md) | everything else until the instance exists |
| Loading a disk/tape/snapshot | the matching [media/](media/) file for that format | the other media files |
| Making loaded software actually run (autostart/`RUN`/tape play) | the matching [run/](run/) file for the load path you used | machines/peripherals, unless the model itself matters |
| Reverse engineering a game into a reviewed disassembly (capture, coverage, review queue, experiments, export, rebuild gates, score) | [analysis/reverse-engineering.md](analysis/reverse-engineering.md) | the other analysis recipes until a sheet asks for more |
| Recording/replaying/seeking machine state | [analysis/ttd-recording.md](analysis/ttd-recording.md) (+ [ttd-reverse-debugging.md](analysis/ttd-reverse-debugging.md) for `find-last`/`reverse-continue`) | port-trace, memory-counters |
| Typing, key presses, key combos, macros, the host-keyboard gate | [input/keyboard.md](input/keyboard.md) | joystick, mouse |
| Pressing joystick buttons / checking what the guest reads at `IN #1F` | [input/joystick.md](input/joystick.md) | everything else |
| Moving the mouse, clicking, the wheel / checking what the guest reads at `#FADF` / `#FBDF` / `#FFDF` | [input/mouse.md](input/mouse.md) | keyboard, joystick |
| Making a game's controller vibrate on its events: finding the trigger code, writing and testing its profile | [input/game-haptics.md](input/game-haptics.md) (+ [code-coverage-and-analyzers.md](analysis/code-coverage-and-analyzers.md)) | keyboard, joystick, mouse |
| Breakpoints, stepping, being told about pauses (WebSocket events) | [analysis/breakpoints-and-events.md](analysis/breakpoints-and-events.md) | ttd-* |
| Stop only when an expression holds (`A == 7`, `VAL == 0`, the border turning red) | [analysis/conditional-breakpoints.md](analysis/conditional-breakpoints.md) | breakpoints-and-events |
| Run a Lua / Python function on every hit of a tap, a breakpoint stop or a game event, without stopping | [analysis/script-callbacks.md](analysis/script-callbacks.md) | conditional-breakpoints |
| How a running program keeps its state: its buffers, pointers, flags and the code that changes them | [articles/program-state-reverse.md](articles/program-state-reverse.md) | trying keys and diffing screenshots |
| Reverse-engineering a whole program into annotated sources that rebuild byte for byte (coverage, code/data split, naming, relocation proof, SkoolKit / zx-reaper interop) | [articles/game-reverse-pipeline.md](articles/game-reverse-pipeline.md) | reading the code to answer what a run can show |
| A game reversed into a case (sjasmplus sources bit for bit, editable resources, documents, routine animations, code vs screen) over MCP, with each question's cheapest call | [articles/game-reverse-case.md](articles/game-reverse-case.md) | an MCP call per frame where a script or an access trace answers |
| Waiting until something happens (PC, a write, a port, a prompt on screen) instead of `sleep`; who writes an address | [analysis/waiting-and-watching.md](analysis/waiting-and-watching.md) | profilers |
| Running to a scanline / pixel / interrupt, frame and T-state stepping, step over / out | [analysis/execution-control-and-stepping.md](analysis/execution-control-and-stepping.md) | ttd-*, profilers |
| Who calls a routine, hot opcodes, per-frame cost | [analysis/calltrace-and-opcode-profiler.md](analysis/calltrace-and-opcode-profiler.md) | port-trace |
| How many T-states a routine takes, every pass, net of interrupts: opcode markers (`LD B,B` .. `LD C,C`) in your own code or address pairs, live edits, paged passes; budgets, median / p95, a loop's period (does it hold the frame) | [analysis/section-timer-markers.md](analysis/section-timer-markers.md) | calltrace-and-opcode-profiler (counts, not durations) |
| Does the program lose frame interrupts, where was the CPU each time (DI sections, a demo on the wrong machine's frame), a "busy" flag set at the interrupt, late acknowledges | [analysis/interrupt-diagnostics.md](analysis/interrupt-diagnostics.md) | section-timer-markers (durations, not losses) |
| Rules a program must keep while it runs: writes into code or tables, the stack out of bounds, code run outside the code, reads of unset RAM; the places they break | [analysis/invariants.md](analysis/invariants.md) | breakpoints-and-events (one stop, not a whole run checked) |
| Where a frame's time goes by call path; a flame graph (folded / speedscope) | [analysis/profile-paths.md](analysis/profile-paths.md) | section-timer-markers |
| Instructions that did work the code did not need (redundant loads, `OR A` with no carry, `CALL : RET`), ranked by T-states | [analysis/peephole-hints.md](analysis/peephole-hints.md) | calltrace-and-opcode-profiler |
| A regression check of a game, demo or routine in one JSON plan: input, runs, screen / memory / metric checks, its own invariants; headless in CI (exit 0 / 9 / 2) | [testing/test-plans.md](testing/test-plans.md) | step-by-step MCP calls per check |
| One shell command per case with no emulator session (`unreal-runner`): boot a file, run a budget or until a PC / text / stable screen / condition, keys, screenshot / snapshot / WAV, a plan as the verdict; exit codes and status JSON; mass runs, CI, bisect | [testing/one-shot-runner.md](testing/one-shot-runner.md) | MCP / WebAPI recipes: no server is involved |
| Do two runs look / sound the same (two machines, emulators, builds): SSIM of frames, the WAV comparator | [testing/compare-screens-and-sound.md](testing/compare-screens-and-sound.md) | screen digests when equality is the question |
| Labels, symbols, sjasmplus listings, stepping by source line, assembling | [analysis/symbols-listings-and-source-stepping.md](analysis/symbols-listings-and-source-stepping.md) | everything else |
| Symbol files in every format (import / export / detect), symbol sets and priorities | [analysis/symbols-import-export.md](analysis/symbols-import-export.md) | everything else |
| Assembler sources: the files of a disk with their formats, decode, encode (onto the disk too), convert to sjasmplus / pasmo / z88dk | [analysis/asm-sources.md](analysis/asm-sources.md) | everything else |
| Running a Spectrum assembler (TASM, ALASM, STORM, ZX-ASM, GENS, MASM, ZEUS, XAS, PROMETHEUS, Laser Genius, Power Assembler, Primus; the PC cross assembler ASM80) in the machine; its sources, code and labels to and from the host | [assemblers/README.md](assemblers/README.md), then the one assembler's recipe | the other assemblers' recipes |
| Which code ran / never ran, TR-DOS analyzer events | [analysis/code-coverage-and-analyzers.md](analysis/code-coverage-and-analyzers.md) | port-trace |
| Searching, mapping or writing memory; named regions; ROM protect; writing a port (paging) | [analysis/memory-search-map-and-regions.md](analysis/memory-search-map-and-regions.md) | memory-counters unless you need access counts |
| A debugger front end's redraw in one call; raw (binary) memory dumps | [analysis/debugger-snapshot.md](analysis/debugger-snapshot.md) | separate /registers + /disasm + /memory calls per redraw |
| Typing or reading back a BASIC program | [run/basic-inject-extract.md](run/basic-inject-extract.md) | media files |
| Reading raw sectors, tracks, catalog of a loaded disk | [media/disk-sector-and-catalog-inspection.md](media/disk-sector-and-catalog-inspection.md) | tape, snapshot |
| Per-device volume, mute, solo, recording a sound source | [peripherals/audio-mixer-and-capture.md](peripherals/audio-mixer-and-capture.md) | the card recipes unless the card matters |
| Watching port I/O | [analysis/port-trace.md](analysis/port-trace.md) | ttd-*, memory-counters |
| SD / SPI bus traffic, driver races, a driver that fails on real cards | [analysis/bus-analyzer.md](analysis/bus-analyzer.md) (+ [sd-driver-debugging.md](analysis/sd-driver-debugging.md) for the whole driver workflow) | port-trace (bytes only) |
| Capturing the VDAC2 card's FT812 bus (an .evr replay stream) | [machines/tsconf-vdac2.md](machines/tsconf-vdac2.md) | port-trace |
| VDAC4 board: running DOOM / R-Type VDAC4, the ESP app's state, log and memory; VDAC2 or VDAC4 for a program | [machines/tsconf-vdac4.md](machines/tsconf-vdac4.md) | tsconf-vdac2 (FT812 picture, capture, line budget) |
| Counting/mapping memory access | [analysis/memory-counters.md](analysis/memory-counters.md) | port-trace, ttd-* |
| Starting a game from its title screen (which keys / joystick) | [analysis/game-start-input.md](analysis/game-start-input.md) | memory-counters, port-trace, input/joystick |
| Building, installing or driving Unreal NG on a Steam Deck (the bundle, Game Mode, the Steam library, a Stream Deck on its USB-C, screenshots with gamescopectl) | [testing/steamdeck.md](testing/steamdeck.md) | everything else |
| Finding where the emulator itself (the host process) spends its CPU time | [testing/host-profiling.md](testing/host-profiling.md) | analysis/* (they profile the guest) |
| Landing a finished task on master and cleaning up after it (processes, worktree, branch, host copies) | [testing/landing-and-cleanup.md](testing/landing-and-cleanup.md) | everything else |
| Starting the GitHub release build (rolling snapshot `continuous`), following it, a failed build job or a 403 at publishing | [testing/release-build.md](testing/release-build.md) | everything else |
| A test that crashes or fails only in CI's gcc job (`build-gcc-latest`): which test, the job's conditions, the `gcc:16` container repro, gdb, checking the fix | [testing/ci-gcc-crash.md](testing/ci-gcc-crash.md) | everything else |
| A `-Werror` (`stringop-overflow`, `free-nonheap-object`, `array-bounds`) on one gcc or one target only (a board's gcc, the mingw cross build): false positive or defect, every unit it breaks, turning it off for that compiler only | [testing/gcc-false-positives.md](testing/gcc-false-positives.md) | everything else |
| Building without recording (`-DENABLE_RECORDING=OFF`): the periodic check CI does not do, after work on recording code or its `#ifdef ENABLE_RECORDING` sites, or a break only that build shows | [testing/recording-off-build.md](testing/recording-off-build.md) | everything else |
| Which video mode a machine is in, putting it into another, finding where frame / window / tile / recording disagree | [testing/video-modes.md](testing/video-modes.md) | media/agent-screenshot-view.md (it only shows a frame) |
| A Sprinter boot straight into a program (tests, benchmarks, a GUI session) | [media/sprinter-test-images.md](media/sprinter-test-images.md) | demo-runner, Flex Navigator walking |
| Showing the border in the window ("режим с бордюром"), overscan and its crops (full / horizontally centred) | [media/window-view-border.md](media/window-view-border.md) | crt-effects.md |
| Recording a video (with sound) of a run | [media/video-recording.md](media/video-recording.md) | everything else |
| A demo video of the GUI window (CRT effects, on-screen keyboard), every frame, 4K for YouTube | [media/window-recording.md](media/window-recording.md) | video-recording.md (the emulated frame only) |
| Smooth motion, VRR or the refresh grid, the display rate switch; the presenter's report (late presents, timing error, GPU time per pass) and its `video.present` topic | [media/frame-presenter.md](media/frame-presenter.md) | crt-effects.md (the picture's effects, not its timing) |
| Debugging a visual/screen bug | [analysis/ttd-visual-inspection.md](analysis/ttd-visual-inspection.md) + [media/agent-screenshot-view.md](media/agent-screenshot-view.md) | everything else until you have a reproducible frame |
| Detecting a custom loader / triaging a hang | [analysis/nonstandard-loader.md](analysis/nonstandard-loader.md) | port-trace (it's composed in already) |
| A full multi-step investigation (memory corruption, boot verification, disk protection) | check [articles/](articles/) first — it may already compose the recipes you'd otherwise assemble by hand | the individual recipes it cites; open those only if the article sends you there |

**Step 3 — transport, only if a command isn't working.**
[_common/transports.md](_common/transports.md) explains MCP vs WebAPI —
read it once per session if you're unsure which to use, not before every
call.

## Library index

### `_common/` — read these first

| Recipe | What it covers |
|:--|:--|
| [_common/setup.md](_common/setup.md) | Build, launch, kill stale instances, port discipline (`--port-base auto`, `--ports-file`), model choice, a lab machine in one call (`preset`), instance lifecycle |
| [_common/transports.md](_common/transports.md) | WebAPI vs MCP: when to use which, request idioms, `search_api`/`invoke_api` escape hatch, parity rule |
| [_common/machines.md](_common/machines.md) | Model table (RAM options, creatability, variants, ZX-Poly), create/identity patterns, per-machine introspection endpoints, sound-card config keys |

### `media/` — getting software into the machine

| Recipe | What it covers |
|:--|:--|
| [media/use-media-slots.md](media/use-media-slots.md) | Every media slot (floppy drives, SD card): list, insert a file or a **host folder**, `auto` slot choice, swap multi-disk software with save/export/discard, export the guest's writes |
| [media/compose-media.md](media/compose-media.md) | Composite media (`*.ucompose.yaml`): one disk, card or CD from FAT images, folders and ISOs; graft vs rebuild, partitions, `layers`, `changes`, and keeping the guest's writes (delta, flat image, commit into the base, write-back into folders) |
| [media/cd-audio.md](media/cd-audio.md) | CD audio in the ATAPI CD drive: CUE/BIN and CD CHD discs with audio tracks, play / pause / stop a track, the head (LBA, MSF, track, index), page 0Eh volume, the drive's mixer row; which machines have a CD drive |
| [media/insert-disk.md](media/insert-disk.md) | Insert/eject disk images (`.trd .scl .fdi .udi .dsk .td0 .mgt .img .ima .mb2 .mbd .d40 .d80 .pro .hfe .scp`, Hobeta), drives A-D, which formats upload by bytes, blank disks, catalog/sysinfo inspection, Sprinter 1.44 MB floppies and the density latch |
| [media/insert-tape.md](media/insert-tape.md) | Load/eject tapes (`.tap/.tzx`), play/pause/seek/rewind, block catalog, fast-load plan, WAV import |
| [media/load-snapshot.md](media/load-snapshot.md) | Load/save snapshots (`.sna/.z80/.szx`, TS-Conf `.spg` with automatic model switch; `.rzx` goes to `rzx/play`, which call for which file), `force` on save, verify a state took effect, snapshot round-trips |
| [media/play-rzx.md](media/play-rzx.md) | Play RZX input recordings (`.rzx`) with `rzx/play`, never `snapshot/load` (no model switch there): model switch, progress, desync diagnosis, conventions |
| [media/author-udi-images.md](media/author-udi-images.md) | Creating proper UDI images: format capability matrix, host-side conversion/authoring, in-emulator formatting, weak-bit limits |
| [media/video-recording.md](media/video-recording.md) | Record the screen to GIF/H.264/HEVC with an optional sound track (`audio: aac`) from MCP, WebAPI, CLI, Lua, Python; codec/container rules; ffprobe checks |
| [media/agent-screenshot-view.md](media/agent-screenshot-view.md) | Viewing emulator screen as agent: native MCP/WebAPI server-side binary saving without base64 transcript corruption |
| [media/window-recording.md](media/window-recording.md) | Record the unreal-qt window as drawn (CRT shader) with the on-screen keyboard lighting the held keys: start / frames / stop over MCP and WebAPI, a paused machine stepped frame by frame (every frame, any host load), ProRes 4444 / H.264 4:4:4, the 4K layout that survives YouTube's 4:2:0 |
| [media/crt-effects.md](media/crt-effects.md) | CRT effects in the GUI window: read / set `gpu`, `crt`, `crt_profile` (Basic, seven models, libretro `shader:` presets), `source=window` grabs, the GPU-only and no-window errors, a GPU vs software bit-for-bit check |
| [media/frame-presenter.md](media/frame-presenter.md) | The frame presenter over MCP and WebAPI: `smooth_motion` (off / blend / interpolate / auto), `present_policy`, `display_rate`, the `present` report (`late`, `error_ms`, `gpu_ms`), the `video.present` monitor name and WebSocket topic |
| [media/disk-sector-and-catalog-inspection.md](media/disk-sector-and-catalog-inspection.md) | Inspect a loaded disk: catalog, info, sysinfo, decoded and raw sectors and tracks, image download, create / eject |
| [media/sprinter-hdd.md](media/sprinter-hdd.md) | Sprinter hard disks: IDE slots ide0/ide1, mounting an HDD image, booting DSS from it (DSS 1.71 needs BIOS 3.06), state ide |
| [media/sprinter-test-images.md](media/sprinter-test-images.md) | A Sprinter disk that boots straight into your program: a composite over the system disk (no copy), a copy with `make-test-image.sh`, or the in-session `SYSTEM.BAT` rewrite of the tests; the same boot every time |

### `run/` — making software actually run

| Recipe | What it covers |
|:--|:--|
| [run/autostart-disk.md](run/autostart-disk.md) | One-call disk boot (`autostart: true`), the boot decision table, what to assert |
| [run/manual-trdos-run.md](run/manual-trdos-run.md) | Manual path: insert without autostart, read the catalog, enter TR-DOS, `RUN "NAME.B"` for a chosen file |
| [run/basic-inject-extract.md](run/basic-inject-extract.md) | Inject a BASIC listing, RUN it, extract it back, editor mode, tokenized typing |
| [run/tape-fastload.md](run/tape-fastload.md) | Tape loading: `LOAD ""` + play, block seeking, fast-load, detecting load completion |

### `input/` — driving the machine's input devices

| Recipe | What it covers |
|:--|:--|
| [input/joystick.md](input/joystick.md) | Kempston joystick: press / release / set / tap / status on MCP, WebAPI, CLI, Lua and Python; which models decode `IN #1F`; the paused-machine queueing; reading the byte from a guest loop |
| [input/mouse.md](input/mouse.md) | Mouse: move / press / release / click / buttons / wheel / counters / status on MCP, WebAPI, CLI, Lua and Python; which mouse each machine has (Kempston interface, ZX-Evo / TS-Conf AVR PS/2 mouse, Sprinter board mouse); host capture and the toolbar gate |
| [input/game-haptics.md](input/game-haptics.md) | Game haptics: which probe kind to use and what it costs, finding the event code by per-frame coverage and a sound-request byte, proving it by play, the profile, the index, the tests (Dizzy X worked example) |

### `analysis/` — instrumenting the machine

> TTD index (designs, plans, code, tests, open tasks): [docs/emulator/design/debugger/time-travel-debug/README.md](../docs/emulator/design/debugger/time-travel-debug/README.md)

| Recipe | What it covers |
|:--|:--|
| [analysis/reverse-engineering.md](analysis/reverse-engineering.md) | Reverse engineering on the analysis layers: capture from the game's medium, one L1 over several recordings, directed coverage, the review queue and resolve, experiments on muted clones, export, the rebuild / assemble gates, the score against a reference |
| [analysis/ttd-recording.md](analysis/ttd-recording.md) | TTD on/off, write journal on demand, dump/save `.ttd`, load back, long verbs as jobs (`async`, the long-poll), seek/step, bookmarks, coverage heatmap |
| [analysis/ttd-write-journal.md](analysis/ttd-write-journal.md) | The write journal on demand: record it, switch it during a recording, build it later for any span by replay |
| [analysis/ttd-reverse-debugging.md](analysis/ttd-reverse-debugging.md) | Reverse queries: `find-last`, `reverse-step`, `reverse-continue`, cause chain, backtrace, find event, explain frame, diff, memory at / series, screen at, coverage probe / scan / rare |
| [analysis/ttd-gameplay-automation.md](analysis/ttd-gameplay-automation.md) | Drive a game deterministically, record it, find gameplay events (crash, jump, death) in code and memory; checks for gameplay tests, speedrun plan |
| [analysis/section-timer-markers.md](analysis/section-timer-markers.md) | Section timer on demand: the feature `sectiontimer` (on / off frees the memory), which opcode markers are on (none on Sprinter / Next), opcode markers in your own code, address pairs added / changed / removed while it runs, the passes paged with SP and stack words |
| [analysis/waiting-and-watching.md](analysis/waiting-and-watching.md) | Waits that do not depend on host timing (`run_frames`, `skip_until`, breakpoint + `debug/wait` loop, OCR / digest polling), who writes an address (write breakpoint, TTD `find-last`, operand search over all RAM) |
| [analysis/conditional-breakpoints.md](analysis/conditional-breakpoints.md) | Conditional breakpoints: the condition language in examples, `match_count` / `hit_count`, refusals with the reason, the run-time failure mark, CLI `if` / `bpcond`, MCP, Lua, Python |
| [analysis/breakpoints-and-events.md](analysis/breakpoints-and-events.md) | Breakpoints and what they stop, `/step` / `/steps` with the stop reason, the `/api/v1/websocket` debugger events (subscribe, `paused` / `resumed` / `step_done` / `breakpoints_changed`), CLI / MCP / Lua / Python |
| [analysis/bus-analyzer.md](analysis/bus-analyzer.md) | Bus analyzer: the SPI buses of every machine and card (`zc.spi`, `next.spi`, `divmmc.spi`, `neogs.*`), transactions + SD protocol events with frame / T / PC / source, driver checks (early access, chip select mid-byte / mid-command, command while busy, unread block, CRC error, TS-Conf DMA collision), VCD / JSON lines export |
| [analysis/sd-driver-debugging.md](analysis/sd-driver-debugging.md) | SD driver workflow: per-host ports, a healthy init sequence, what each finding means and how to fix it, hardening with the `realistic` / `slow` card timing profiles, comparing with a board capture in PulseView |
| [analysis/port-trace.md](analysis/port-trace.md) | Port I/O tracing: feature gate, filters/presets, ring buffer, save `json/csv/bin/binz`, re-read server-side, internal port codes (ZX-Evo, Sprinter) |
| [analysis/memory-counters.md](analysis/memory-counters.md) | Memory access counters: profiler start/stop, per-page summaries, per-address counters in any space (one cell, lists, windows, top, binary), region and masked port watches, YAML export |
| [analysis/game-start-input.md](analysis/game-start-input.md) | Start a game from its title: probe the half-rows and Kempston with port watches, try only those inputs from one snapshot, judge by new code and the screen (`tools/gamestart/gamestart.py`) |
| [analysis/nonstandard-loader.md](analysis/nonstandard-loader.md) | Detect custom loaders (port-PC attribution, fastdisk litmus, structural pre-scan), trace hangs and crashes |
| [analysis/ttd-visual-inspection.md](analysis/ttd-visual-inspection.md) | Record once with TTD, then seek/step to any frame for guaranteed-stable inspection (registers, video aspect, per-frame screenshot) |
| [analysis/sprinter-ttd.md](analysis/sprinter-ttd.md) | Sprinter time travel: what a checkpoint holds (PLD, Z84C15, VRAM, fast RAM, keyboard / mouse streams, floppy command), record / seek / dump on MCP, WebAPI, CLI |
| [analysis/sprinter-mame-compare.md](analysis/sprinter-mame-compare.md) | Sprinter boot port trace against MAME's `sprinter` driver, access by access (port, value, PC, internal code); new MAME captures |

### `assemblers/` — the Spectrum's own assemblers

| Recipe | What it covers |
|:--|:--|
| [assemblers/README.md](assemblers/README.md) | What every assembler recipe shares: own instance, starting from a TR-DOS disk, inverted keyboards and Extend, sources between host and machine (folders as disks, `zxasm`, the assemblers' text import / export, disk export), code out, labels into the debugger with `symconv source` |
| [assemblers/tasm.md](assemblers/tasm.md) | TASM 2.0 - 4.12: command line, editor, assemble, run, object save, symbol list, export to PC text, TASMHELP |
| [assemblers/alasm.md](assemblers/alasm.md) | ALASM 3.8c - 5.09: word commands, Work / Assemble / sYmbol, the editor, eXport / impOrt of text |
| [assemblers/storm.md](assemblers/storm.md) | STORM 1.0beta - 1.3i: BREAK and Extend commands, save Obj, eXport, the code after Quit |
| [assemblers/zxasm.md](assemblers/zxasm.md) | ZX-ASM 2.4 - ZAsm 3.15: menus, drive D, Load / Assemble / Launch, the user's memory in RAM page 1 |
| [assemblers/gens.md](assemblers/gens.md) | GENS4 / GENS3 (tape) and GENS4B (TR-DOS): put in memory, `G` from a tape image, `A`, `R` |
| [assemblers/masm.md](assemblers/masm.md) | MASM 1.1 / 3.0: Work file, Assemble, code in RAM page 0 for `#C000` up |
| [assemblers/prometheus.md](assemblers/prometheus.md) | PROMETHEUS 48K: installer, SS+letter commands, `LOAD :name` (the name is required), ASSEMBLY, saves to and from the host |
| [assemblers/laser-genius.md](assemblers/laser-genius.md) | Laser Genius 1.04 (Beta Disk): loader questions, paragraph numbers, Y/N keys pressed once, `assem` after `PUT`, sources to and from the host |
| [assemblers/power-assembler.md](assemblers/power-assembler.md) | Power Assembler 3.0 128K: the menu (SS then CS), CAPS LOCK on, the code in page 4, `$` ahead in instructions, texts to and from the host |
| [assemblers/asm80.md](assemblers/asm80.md) | ASM80 / Asm80Win 2.02 (PC): asm80win.exe under wine or its host build, a directory project to sjasmplus, labels from the listing |
| [assemblers/zeus.md](assemblers/zeus.md) | ZEUS 1983 (tape), 1.1, GG, v7.E: source in memory, `O`, `A`, INCLUDE / PLACE / INCBIN |
| [assemblers/xas.md](assemblers/xas.md) | XAS 4.18 / 7.447: the file list, EXT commands, LTEXT / LCODE |

### `machines/` — per-model recipes

| Recipe | What it covers |
|:--|:--|
| [machines/plusd.md](machines/plusd.md) | `48K-PLUSD` / `128K-PLUSD` (MGT +D) and `48K-DISCIPLE` / `128K-DISCIPLE` (MGT DISCiPLE): G+DOS / GDOS paging traps, WD1772 drives `fdd.plusd1` / `fdd.plusd2` (`fdd.disciple1` / `2`), the system disks, `.mgt` autostart plans and the `state fdc` autostart node, which machine a work needs |
| [machines/pentagon.md](machines/pentagon.md) | Pentagon 128/512/1024 via `ram_size`, Pentagon-1024 `#EFF7` register (GigaScreen, 512x192, a4b), sound-stack defaults |
| [machines/pentagon-2666.md](machines/pentagon-2666.md) | `P2666` (Pentagon 2.666 LE): Gluk boot at 28 MHz, the ATM shadow ports and two window maps, RAM-disk Beta Disk, SD / NedoOS, the `p2666` paging node, TTD blobs, snapshot rules |
| [machines/scorpion.md](machines/scorpion.md) | SCORPION/PROFSCORP, Shadow Monitor `#1FFD`, ProfROM `#7EFD`, built-in Beta128, SOS/128K ROM bit |
| [machines/profi.md](machines/profi.md) | Profi v5 (`PROFI`) and v3 (`PROFI3`): board differences, `#7FFD`+`#DFFD` paging, sync PROM timing, RTC/CMOS, Covox port arbitration, hi-res video, TTD paging, IDE hard disk |
| [machines/tsconf.md](machines/tsconf.md) | TS-Conf (`TSL`): TS-BIOS, the `#xxAF` registers and memory map, TS video modes and TSU, DMA, SD slot `sd.zc`, `.spg` programs, `state tsconf` |
| [machines/tsconf-vdac2.md](machines/tsconf-vdac2.md) | TS-Conf VDAC2 card (FT812): setup (`ENABLE_VDAC2`, `TS_VDAC2=1`, ROM image), games from an SD folder, the FT812 bus capture (`vdac2 capture`, `/vdac2/capture/*`, `capture_media vdac2_capture_*`) |
| [machines/tsconf-vdac4.md](machines/tsconf-vdac4.md) | TS-Conf VDAC4 board (Tang FT812 core + ESP32-S3): VDAC2 vs VDAC4 (which when), setup (`TS_VDAC4=1`, `[VDAC4]`), DOOM / R-Type VDAC4 from an SD folder, the board state, ESP log and memory (`vdac4 state`, `vdac4_esp_memory`), time travel with ESP keyframes (`replay_diverged`) |
| [machines/next.md](machines/next.md) | ZX Spectrum Next: create on a card, drive NextZXOS's menu and Browser, the debugger reports (`next_dma`, `next_video`, `next_palette`, `next_ports`, `next_nextreg` and the NextREG write), the NextREG write journal (who wrote which register - the NEXTREG instruction and the copper make no port cycle), how NextZXOS starts a snapshot (Multiface NMI, stackless NMI, RETN to a ROM `RET`), the real-board test programs, which layer draws a pixel (the per-layer capture of a frame and the pixel inspector: why a tile or a sprite does not show) |
| [machines/atm/README.md](machines/atm/README.md) | The ATM family, what the three models share: creating them, port map, extended video modes (`M_ATM16`/`M_ATMHR`/`M_ATMTX`), CP/M bit, pitfalls |
| [machines/atm/atm450.md](machines/atm/atm450.md) | `ATM450` (ATM Turbo 2 v4.50): `#FE` address latches, `#FDFD`, system ROM menu, 308-line frame, ATM IDE |
| [machines/atm/atm710.md](machines/atm/atm710.md) | `ATM710` (ATM Turbo 2+ v7.10): `#FF77` control, `#FFF7` memory manager, `#FA`/`#FB`, keyboard controller, turbo, ATM IDE |
| [machines/atm/atm3-zxevo-baseconf.md](machines/atm/atm3-zxevo-baseconf.md) | `ATM3` (ZX-Evo BaseConf): shadow ports, CMOS, Evo registers, NemoIDE + CD, SD slots `sd.zc`/`sd.ngs` and the mandatory reset, NedoOS |
| [machines/sprinter-sound.md](machines/sprinter-sound.md) | Sprinter Sp2000 sound: one AY at 1.75 MHz, Covox / Covox-Blaster; play a WAV with DSS's `WAVPLAY.EXE` from a hard disk, `state/sprinter` `sound`, capture and AAC recording, the MAME comparison |
| [machines/sprinter-isa.md](machines/sprinter-isa.md) | Sprinter Sp2000 ISA slots: window 3 pages `#D0-#D6`, the `#9FBD` latch, `[ISA]` slot config and create options, `state/isa`, ISA cycles from outside (`control/isa`, CLI `isa`, Lua / Python `isa_*`), the port trace codes |
| [machines/sprinter-network.md](machines/sprinter-network.md) | Sprinter Sp2000 Ethernet: the NE2000 (RTL8019AS) in ISA slot 2 and the Ethernet gateway; the RTL8019AS kit (`IFUP`, `PING`, `NSLOOKUP`, `WGET`) end to end, the slot / card / gateway report, the ISA access journal, frame capture (pcap) and injection, TTD; the bridge to the host LAN (wired and Wi-Fi) and its host permissions (macOS `/dev/bpf*`: a `chmod` lasts until reboot) |
| [machines/sprinter-accelerator.md](machines/sprinter-accelerator.md) | Sprinter Sp2000 block accelerator: run `ACCTEST.EXE` from a DSS floppy, check its picture in the graphics RAM, the accelerator state |
| [machines/spectrum.md](machines/spectrum.md) | 48K/128k/PLUS3: the real-Sinclair boundary, AY/FDC per model, clone-vs-Sinclair differential debugging |
| [machines/zxpoly.md](machines/zxpoly.md) | ZX-Poly: four synchronized instances of one model, `.zxp` / `.prom` / multiloader disk, 16-colour and 512x384 modes, group status and lockstep check |
| [machines/sprinter-software.md](machines/sprinter-software.md) | Sprinter Sp2000: run software the shortest way - a native `.EXE` from Flex Navigator's command line, a Spectrum TRD in the SP (21 MHz) and P128 (3.5 MHz) launcher modes from the hard disk, the Scorpion SC256 mode from a floppy; TTD first |
| [machines/slots.md](machines/slots.md) | ZX-bus slots on every machine: the slot report, the card catalog, plan a plug (what it removes), apply it (a machine restart, new id), options, remove, the GS personality, create with `"slots"`, the model switch carrying the cards |
| [machines/sprinter.md](machines/sprinter.md) | Sprinter Sp2000 (`SPRINTER`): BIOS selection at create / runtime and full / fast start, DSS from a 1.44 MB floppy, typing DSS commands, Spectrum mode + TR-DOS, `state sprinter` (PLD, windows, accelerator, waits, Z84C15), video modes per square, palettes, video RAM (`vram` region), the video change log, digest / raw framebuffer, the port table and its codes, screen text |

### `peripherals/` — sound cards and DACs

| Recipe | What it covers |
|:--|:--|
| [peripherals/generalsound.md](peripherals/generalsound.md) | GS card: `gs` / `gs-lw` / `neogs` slot cards (legacy `GSType`), personality switch (a slot change, machine restart), `#B3/#BB/#33` mailbox, firmware ROMs, `/control/audio/gs`, state and port trace, capture proof |
| [peripherals/multisound.md](peripherals/multisound.md) | ZX-MultiSound card: fit it in the slots, a TSFM tune, a SAA tone and MIDI notes from a test program, `audio_multisound` / `audio_midi` state, capture by source (`ms_ssg1` / `ms_ssg2` / `ms_fm1` / `ms_fm2` per YM2203 chip, `ms_saa`, `ms_pcm`, `ms_midi`), MIDI panic, the GM bank |
| [peripherals/moonsound.md](peripherals/moonsound.md) | OPL4 card: `#C4`-`#C7` FM banks, `#7E/#7F` wave regs, YRW801 ROM, per-model `MoonSound=` defaults, state and capture sources, known issues |
| [peripherals/neogs.md](peripherals/neogs.md) | NeoGS card (`neogs` in `[SLOTS]`, shipped on the clones and the Sprinter; not on the Sinclair or Profi configs): SD slot `sd.ngs`, flash save, stereo mode, personality switch, MP3 path |
| [peripherals/audio-mixer-and-capture.md](peripherals/audio-mixer-and-capture.md) | Per-device mixer (gain, mute, solo), audio capture by source, analyzing a capture |
| [peripherals/turbosound.md](peripherals/turbosound.md) | AY socket (`ay-socket`): `ts` AY pair vs `tsfm` TSFM (YM2203), `/state/audio/ay`+`/fm` endpoints, register decode math, loudness calibration |
| [peripherals/covox-sounddrive.md](peripherals/covox-sounddrive.md) | CovoxFB/CovoxDD/SoundDrive toggles, quad-DAC ports `#F1-#FB`, mono compat mode, capture+trace verification |
| [peripherals/network.md](peripherals/network.md) | Network adapters: ZXNETUSB (W5300) card, the virtual network (DHCP, DNS, gateway, guest servers), NedoOS setup, state on every interface, what hangs without a card |
| [peripherals/cmos-rtc.md](peripherals/cmos-rtc.md) | CMOS clock on ATM3 / Profi / Scorpion+SMUC: report, cell read / write on every interface, setting the time, battery files |

### `software/` — building guest software from source

| Recipe | What it covers |
|:--|:--|
| [software/nedoos-build.md](software/nedoos-build.md) | NedoOS kernel from source on macOS / Linux (`tools/nedoos/kernel.sh`, presets from `src/mk*.bat`), the tree's sjasmplus and mhmt, the byte check against `release/`, a patched kernel, the distribution (SD card / TRD layout), what the Linux Makefile does not cover |

### `testing/` — checking and measuring the emulator itself

| Recipe | What it covers |
|:--|:--|
| [testing/webapi-verification.md](testing/webapi-verification.md) | Verifying a WebAPI change end to end |
| [testing/one-shot-runner.md](testing/one-shot-runner.md) | `unreal-runner`, the Qt-free one-shot runner: budgets and conditions, keys, outputs, plans as verdicts, exit codes, the status JSON, mass runs with `xargs -P`, `git bisect run` |
| [testing/host-profiling.md](testing/host-profiling.md) | Where the emulator spends its host CPU time (macOS xctrace): a repeatable load, record, reports per function / source line / callee / thread |
| [testing/landing-and-cleanup.md](testing/landing-and-cleanup.md) | Landing from a worktree, then the mandatory cleanup: master cache, the task's processes by working directory, kept artifacts, worktree and branch, host worktrees / clones / Docker images, the report |
| [testing/release-build.md](testing/release-build.md) | The release build: dispatch on `master`, waiting for it, reading a failed job's log, re-running a flaky package step, the publish 403 when `.github/workflows` changed during the run |
| [testing/ci-gcc-crash.md](testing/ci-gcc-crash.md) | A crash only CI's gcc job sees: the crashed test from the interleaved shard log, the job's conditions, reproducing in `gcc:16` with gdb, checking the fix there |
| [testing/gcc-false-positives.md](testing/gcc-false-positives.md) | A -Werror only one gcc or target sees: the false-positive signature, a cross compiler on the Linux build host, every unit compiled with its `build.ninja` command, a condition for that compiler only and its check both ways |
| [testing/recording-off-build.md](testing/recording-off-build.md) | The `-DENABLE_RECORDING=OFF` build CI does not make: when to build it, the configure and `build.sh` / `test.sh` in their own build folder, what a clean result looks like, how its breaks look and the rules for fixing them |
| [testing/video-modes.md](testing/video-modes.md) | Which video mode a machine is in, how to reach the others on every platform, and `tools/verification/video/check_video_modes.py`: where the frame, the window, a video wall tile or a recording disagree with what the machine says |

### `articles/` — full workflows that combine recipes

| Article | What it covers |
|:--|:--|
| [articles/bug-hunt-ttd.md](articles/bug-hunt-ttd.md) | "Who corrupted this memory?" — snapshot + TTD + `find-last` + `reverse-continue` |
| [articles/demo-boot-verification.md](articles/demo-boot-verification.md) | Deterministic boot verification: autostart + `run_frames` + screen digest + OCR |
| [articles/disk-protection-triage.md](articles/disk-protection-triage.md) | Disk protection triage: catalog vs raw sectors + FDC state + `fdc-only` port trace |
| [articles/program-state-reverse.md](articles/program-state-reverse.md) | Where a running program keeps its state: `memory/find` over all RAM + a state diff + write journal `find-last` / a write watchpoint with `debug/wait` + `disasm` (operands the code rewrites) |
| [articles/game-reverse-pipeline.md](articles/game-reverse-pipeline.md) | A whole program (game, demo, resident tool) into readable, annotated, rebuildable sources on any machine: capture at handover, coverage from scripts / random play / RZX with a stop rule, classification by writers and readers (write journal, `find-last`), annotation rules, a findings register, the shift test on per-frame screen digests, labels back into the debugger and SkoolKit interop (the method of zx-reaper) |
| [articles/game-reverse-case.md](articles/game-reverse-case.md) | A game into a reverse case: sessions per recording, the call for each question (memory_at, explain_frame, find_last, cause_chain, explain, gallery, experiment, the access trace), habits that keep the context small, figures from access traces, pitfalls (fast load frames, stage windows) |
| [articles/physical-protection-forensics.md](articles/physical-protection-forensics.md) | Physical copy-protection forensics: diskinfo structural scan, clock bitmap, flaky-sector differential test, RE the check |

## Ground truth links

- WebAPI endpoint registry: `core/automation/webapi/src/emulator_api.h`
  (`ADD_METHOD_TO` list), interactive spec at `http://localhost:8090/api/v1/openapi.json`
- Machine model table: `mem_model` in `core/src/emulator/config.h`;
  per-model decoders: `core/src/emulator/ports/models/`; model configs:
  `data/configs/*/unreal.ini`
- Sound stack: `core/src/emulator/sound/` (AY/TurboSound/TSFM/Covox chips);
  designs: `docs/inprogress/2026-09-19-general-sound/`,
  `docs/inprogress/2026-09-13-moonsound/`, `docs/inprogress/2026-09-21-profi/`
- MCP tool catalog: [docs/features/mcp/README.md](../docs/features/mcp/README.md),
  implementation `core/automation/mcp/README.md`
- Port-trace design: `docs/inprogress/2026-08-24-diagnostic-observability/`
- TR-DOS autostart policy: `docs/inprogress/2026-09-18-trdos-autostart/design.md`
- Universal track model / UDI / flaky sectors: `docs/inprogress/2026-09-02-universal-track-model/`,
  `docs/WD1793/FlakySectorEmulator.md`; worked protection case study:
  `docs/disasm/black-raven-voron-protection/`
- Host-side disk forensics: `tools/diskinfo/diskinfo.py`, conversion/authoring:
  `tools/diskconverter/diskconvert.py`
- Ready-made Python capture tools: `tools/porttrace/porttrace_capture.py`,
  `tools/verification/debugger/capture_debug_session.py`

## Rules of engagement (the ones agents forget)

1. **One emulator can own port 8090.** Kill stale instances before starting a
   fresh one (see [setup](_common/setup.md)).
2. **Scrubbing during TTD recording pauses it** — the
   state becomes `detached` with `recording_paused: true`; `POST /ttd/resume`
   at the paused point continues, `POST /ttd/stop` ends it.
3. **Disk autostart is drive A only** — a hard error elsewhere, never silent.
4. **Port trace needs its runtime feature on** —
   `PUT /feature/porttrace {"enabled": true}` (or let the capture tools do it).
5. **`target: "auto"` in MCP** creates a 128K machine when none exists and
   refuses when several exist — pin the id for multi-instance work.
6. **Responses are the contract** — assert on `status`/`state` fields, never
   on prose. The parity rule guarantees MCP and WebAPI return identical data
   from the same handlers.
