# Xtensa JIT of the VDAC4 ESP32-S3: how it works, how to measure it, what is left

Status 2026-11-29. For the engineer (or agent) who does the next optimization round of the region JIT that runs the
VDAC4 board's ESP32-S3 apps (DOOM, R-Type, Metal Slug, Quake II). Every figure below comes from a commit message or a
document named next to it; ideas that nobody measured are marked **untested**.

Sources: the code in `core/src/3rdparty/unreal-xtensa/` (`xtensa-cpu.cpp` / `.h`, `xtensa-jit.inc`,
`xtensa-jit-a64.inc`, `xtensa-jit-x64.inc`), `core/src/emulator/platforms/tsconf/vdac4/esp/`, POC 053
([README](../../../tools/poc/053-xtensa-jit/README.md),
[measurement 1](../../../tools/poc/053-xtensa-jit/measurement-1-profile.md),
[measurement 2](../../../tools/poc/053-xtensa-jit/measurement-2-jit.md)),
[research-esp-waits.md](research-esp-waits.md), [eve-async-drawing.md](eve-async-drawing.md) §6,
[design.md](design.md) §7 and §11, [TODO.md](TODO.md), [quake2.md](quake2.md).

Naming: the POC commits of 2026-11-17/18 say `poc(051)`; the POC folder is `tools/poc/053-xtensa-jit` (051 is another
POC in the index). Both names mean the same work.

## 1. How the ESP code runs

### 1.1 Layers

| Layer | Where | What it does |
|---|---|---|
| Board | `vdac4board.cpp` (`ApplyJitFeature`) | at each frame end applies the `esp_jit` feature (alias `jit`, on by default) or `UNREAL_XTENSA_JIT=0/1` to the runtime |
| Runtime | `espxtensaruntime.*` | runs the app's `Advance` as jobs, on a worker thread or inline (§1.8) |
| App host | `espapphost.cpp` (`Advance`, `RunCore`) | 1 ms slices; per slice core 0 then core 1; per task `LoadState`, then `Cpu::Run(budget - used)` until the budget or a trap |
| CPU | `xtensa-cpu.cpp` (`Run`, `Exec`) | predecoded blocks, computed-goto interpreter, block cache, region entry |
| JIT | `xtensa-jit.inc` + one backend | region discovery, arena, code generation for arm64 or x86-64 |

One `xtensa::Cpu` serves every task and both emulated cores (each task's state is loaded into it), so the block
cache and the compiled regions are shared by all of them.

### 1.2 Execution path

```mermaid
flowchart TD
    Run["Cpu::Run(budget)"] -->|"trap address or call sentinel"| Stop["stop: Trap (host handles it)"]
    Run --> Lookup["lookup_ (16384 entries, direct-mapped) / blockMap_"]
    Lookup -->|miss| Build["Build: predecode a block (up to 64 insns)"]
    Build --> Enter
    Lookup -->|hit| Enter["Exec: enterBlock"]
    Enter -->|"no region, hot < 8"| Interp["interpret the block"]
    Enter -->|"no region, hot reaches 8 (once)"| Compile["JitCompile: Discover + backend"]
    Compile -->|"rejected"| Interp
    Compile --> Check
    Enter -->|"has region"| Check{"window groups free?<br/>no foreign live loop end?<br/>budget >= block?"}
    Check -->|no: declineGroup / Loop / Budget| Interp
    Check -->|yes| Region["native region"]
    Region -->|"exit: (pc << 32) | executed"| Chain["Exec chain: next block<br/>(one-RETW block folded here)"]
    Region -->|"arm64 chaining: next region free"| Region
    Interp --> Chain
    Chain --> Enter
    Chain -->|"not in lookup_ / budget spent"| Run
```

### 1.3 Interpreter and blocks

- `Build` predecodes a basic block of up to `kMaxBlockInsns` = 64 instructions, keyed by its pc, into `blockMap_`
  and the direct-mapped `lookup_` (`(pc >> 1) & 16383`).
- `Exec` interprets with computed goto; it follows the next block through `lookup_` (label `chain`) without
  returning to `Run`.
- A block that runs over the live zero-overhead loop end is cut there (`partial_`).
- A three-instruction block that waits on the cycle counter (`rsr.ccount r; sub r, r, s; bltu r, t, self`, or
  `bgeu t, r, self`) is marked at `Build` (`Block::spin`). `Exec` computes how many passes branch back (CCOUNT grows
  by 3 a pass) and skips all but the last at once, within the budget; `r` and the count come out as after the
  passes (`XtensaCpu_Test.CcountWaitEndsAsSingleStepped`). Quake II waits for its core this way: before the skip
  these two loops were 99 % of the interpreted instructions and 70 % of all.
- Measured on DOOM before the JIT ([measurement 1](../../../tools/poc/053-xtensa-jit/measurement-1-profile.md) §1-2):
  2.01 ns per guest instruction (about 8 host cycles), 5.5 instructions per block entry, top 100 blocks
  87.4 % of the instructions.

### 1.4 Hot counter and region compile

- Each `Block` counts its entries in `hot`. At `jitHot_` (default 8, `UNREAL_XTENSA_JIT_HOT`) `JitCompile` runs once
  (`jitTried`). A rejected head is not tried again until the code is invalidated or the arena is flushed.
- `Discover` walks breadth-first from the head over fall-throughs, conditional branch targets, `J` targets and the
  region loop's back edge. Limits: 64 blocks, 2048 instructions.
- It skips the trap range and the call sentinel. With `jitShare_` it stops at a block that heads a region of its
  own (unless it is the loop start) and exits to it (79344bf50).
- A block contributes its *native prefix*: the instructions `UseOf` and `BackendOk` accept. A block with no native
  instruction is left out (an exit costs less), except a one-`RETW` block when chaining is on.
- One zero-overhead loop per region: the live one (`lcount != 0`), else the first `LOOP*` found (a second pass then
  splits the blocks at its end). Another loop's `LOOP` stays in the interpreter.
- A head that is one `ENTRY` (with `jitWindowed_`): the region starts after it; `Exec` runs the `ENTRY` (§1.6).

**What ends a region**: calls (`CALL0/4/8/12`, `CALLX*`), `RET` / `RETW`, `JX`, `ENTRY`, any instruction not in
`UseOf` and the limits above. Not compiled today (from `UseOf` against the ISA op list):

`CLAMPS`, `MOVSP`, `ROTW`, `L32E` / `S32E`, `S32C1I`, `L32AI` / `S32RI`, `RSR` / `WSR` / `XSR`, `RUR` / `WUR`,
`RER` / `WER`, booleans `ANDB` / `ANDBC` / `ORB` / `ORBC` / `XORB` / `ANY4` / `ALL4` / `ANY8` / `ALL8`, indexed and
updating float loads and stores `LSX` / `LSXP` / `LSIP` / `SSX` / `SSXP` / `SSIP`, `MOVEQZ.S` / `MOVNEZ.S` /
`MOVLTZ.S` / `MOVGEZ.S`, `CONST.S`, the divide / sqrt helper ops, MAC16, `EE.*`, `BREAK`, `SYSCALL`, `WAITI`,
`RSIL`, the `RF*` returns.

### 1.5 Inside a region

Signature (`xtensa-jit.inc`):
`uint64_t fn(uint32_t* ar, uint32_t wb4, CpuState* st, PageEntry* const* l1, uint32_t budget)`, returning
`executed | (pc << 32)`.

- Guest registers the region uses live in host registers; the window base cannot change inside a region.
- The budget is a host register. Each block starts with `cmp budget, count`: the block runs whole or the region
  exits before it, so `Run` stops at the same instruction as the interpreter.
- Loads and stores take an inline translation (`Translate`): in-page offset, the `l1` page table, the page flags,
  and for a store "no decoded code on the page". Anything uncertain (page miss, page crossing, store to a code
  page, zero divisor) is a side exit *before* the instruction; the interpreter then runs it.
- `L32R` literals: the literal address is translated at compile time, the value loaded at run time.
- Float: single precision with the interpreter's NaN rules (`StoreFloatResult` turns any NaN into the default
  quiet NaN).
- Exits (34e7a8f41): an exit gives the not-run instructions back to the budget, sets the guest pc and branches to
  the region's one shared tail. The tail writes back the written registers and returns.
- Stack page (3ef854048, arm64): a region that does not write `a1` and has two or more `a1`-based loads or stores
  translates `a1`'s page once in the prologue. Each stack access is then a bounds compare and one host access; the
  full translation is an out-of-line slow path.

`Exec` enters a region only where it holds as a whole: `jitGroup <= safeGroups_` (no window check needed),
no live loop end that one of its blocks runs over (`(start, end]`) other than the region's own, and
`budget >= block count`. The range `[jitLo, jitHi]` is the quick test; an end inside it goes to `LoopEndOutside`, which
checks the blocks (`jitSpans`) and keeps the last end found outside them: a loop left by a branch keeps its count, so
every later entry sees the same live end. A region compiled with no loop live (the loop's one-pass run, a head past
the `LOOP`) that such a loop keeps out 64 times is dropped and compiled again, once, with the live loop
(`loopRecompiles`).

### 1.6 Windowed calls: ENTRY, RETW, CALLn

- **Exec fold** (69fe62802, `UNREAL_XTENSA_JIT_WINDOWED`): `Exec` runs an `ENTRY` heading a region on its fast
  path (callee groups free, so no spill; no loop end right after it), then the region with the rotated window. It
  also runs a one-`RETW` block on its fast path (caller frame live, no fill). Anything else takes the interpreter's
  handler. Before it, Metal Slug had 263 M of its 275 M interpreted entries as these one-instruction blocks.
- **Native, arm64** (722af984f, `UNREAL_XTENSA_JIT_CHAIN`): a block ending in `RETW` runs it natively and chains; a
  `CALLn` exit runs the callee's `ENTRY` natively (no spill, budget left, callee groups free) and enters the
  callee's body region.
- Since 722af984f `Exec` folds a one-instruction `RETW` block after *any* block, not only after a region.
- `ENTRY` / `RETW` *inside* a region (a window change mid-region) are not done
  ([research-esp-waits.md](research-esp-waits.md) §6).

### 1.7 Sharing and chaining

- **Sharing** (79344bf50): a region used to hold everything it reached, so every hot head compiled its own copy.
  On Metal Slug that was 33 MB of code in 19.5 k regions; with sharing it is 18 MB
  ([measurement 2](../../../tools/poc/053-xtensa-jit/measurement-2-jit.md), "The compiled code").
- **Chaining** (722af984f, arm64 only): the stub of an exit after a whole block, `JX`, `RET`, `CALL0` / `CALLX0`
  branches to a chain tail. The tail writes back, looks up the block `lookup_` holds for the pc, and checks
  `start == pc`, a chain entry, the groups free and no loop live. If all hold it drops the frame and jumps there
  with the remaining budget; else it returns to `Exec`. The returned `executed` covers every chained region.
- x86-64: `ChainEntry()` returns 0 (`// TODO chained exits` in `xtensa-jit-x64.inc`), so all exits return to `Exec`.

### 1.8 Backends

| | arm64 (`xtensa-jit-a64.inc`) | x86-64 (`xtensa-jit-x64.inc`) |
|---|---|---|
| Fixed registers | x0 ar, x1 wb4, x2 st, x3 l1, x4 budget, x8 budget at entry | r14 st, r15 budget; ar, l1, wb4, entry budget in the frame |
| Guest register pool | 16 (`x9`-`x15`, `x19`-`x27`): every guest register used | 9 (`rbx rbp rsi rdi r8 r9 r10 r12 r13`) for the most used, the rest in frame slots |
| Register moves | `LDP` / `STP` pairs when the window does not wrap (`wb4 <= 48`) | one by one |
| `MADD.S` / `MSUB.S` / `MADDN.S` | native | only with FMA (CPUID), else the interpreter |
| Shared exit tail | yes | yes |
| Chaining, native `RETW` / `CALLn` `ENTRY` | yes | no |
| Stack-page fast path | yes | no |
| Hosts | macOS, Linux; **off on Windows arm64** (b11fee65e) | Linux, macOS (Rosetta), Windows (System V body, a Win64 prologue saving `rsi` / `rdi`) |

Arena (`JitArena`): 64 MB, `MAP_JIT` plus `pthread_jit_write_protect_np` on macOS, an RWX `mmap` on Linux, and
`VirtualAlloc` with `FlushInstructionCache` on Windows. Regions are 16-byte aligned. When it is full every region is
dropped at once (`flushes`); it is never reclaimed otherwise.

### 1.9 Invalidation

| Event | What happens |
|---|---|
| Guest store into a byte of decoded code | the region's store fast path exits (the page has a `code` bitmap); the interpreter's `Store` -> `CodeWriteCheck` -> `InvalidateCode()`, `Exec` leaves (`modified`) |
| App load, module load, host reset | `EspAppHost` calls `InvalidateCode(range)`; `EspXtensaCpu` ignores the range and drops all blocks |
| `InvalidateCode()` | all blocks retired (their `jit` pointers with them), `lookup_` cleared; the arena space is not reused until a flush |
| TTD restore | `HoldCode()` before, `KeepHeldCode()` after: same code bytes under the decoded-code bitmap keep blocks and regions (ef5725986: DOOM seek median 32-33 -> 26-27 ms) |

### 1.10 Threads

- `EspThread=1` (default; `UNREAL_VDAC4_ESP_THREAD`) runs each job, "advance the ESP to t", on the runtime's
  worker; `0` runs the same jobs on the emulation thread. Both give the same machine bit for bit
  (`Vdac4EspJobs_Test.ThreadedEqualsInline`, [design.md](design.md) §7.5).
- Compiling, the arena and the block cache are touched only by the thread running the job. `SetJit` takes effect
  at the next `Run`.
- Sync points (frame end, Z80 command, `Poll`) wait for every job in flight. ESP speed reaches the frame through
  these waits ([research-esp-waits.md](research-esp-waits.md) §1-2: DOOM 0.22 ms of 2.02 ms per frame).

## 2. Measuring

### 2.1 Switches (one binary, environment only)

| Variable | Default | A/B it serves |
|---|---|---|
| `UNREAL_XTENSA_JIT` | unset: `esp_jit` feature (on) | JIT vs interpreter, live switchable by the feature |
| `UNREAL_XTENSA_JIT_HOT` | 8 | compile threshold; the unit tests use 1 |
| `UNREAL_XTENSA_JIT_WINDOWED` | 1 | the `Exec` `ENTRY` / `RETW` fold |
| `UNREAL_XTENSA_JIT_SHARE` | 1 | shared regions vs one copy per head |
| `UNREAL_XTENSA_JIT_CHAIN` | 1 | arm64 native chaining, `RETW`, `CALLn` `ENTRY` (no effect on x86-64) |
| `UNREAL_XTENSA_JIT_STATS` | unset | counters to stderr every 100000 `Run` calls |
| `UNREAL_VDAC4_ESP_THREAD` | `[VDAC4] EspThread` = 1 | jobs on the worker vs inline |

Rows: [environment-variables.md](../../emulator/environment-variables.md). The Cpu reads the `UNREAL_XTENSA_JIT*`
variables once in its constructor. Compile-time `-DUNREAL_XTENSA_PROFILE` (not in product builds) adds per-block
counters and per-trap host times; it also disables chaining.

### 2.2 Reading `UNREAL_XTENSA_JIT_STATS`

```text
xtensa-jit: native N % of TOTAL; regions C (rejected R) blocks B; entries: native E, no region X, window W,
loop L, budget G; ENTRY / RETW run by Exec EN / RT; CCOUNT waits skipped S; loop ends outside O, recompiled RC
```

| Field | Counter | Meaning |
|---|---|---|
| native % | `insns / total` | guest instructions run in regions (chained ones included) over all executed, handler cycles included |
| regions / rejected | `compiles` / `rejected` | compile attempts; rejected = empty region or no native first instruction |
| blocks | `regionBlocks` | blocks compiled over all regions |
| native | `calls` | region calls *from `Exec`* (a chained entry is not counted) |
| no region | `noRegion` | block entries without a region (cold, not yet hot, rejected) |
| window | `declineGroup` | region not entered: a window check needed (also an `ENTRY` head off its fast path) |
| loop | `declineLoop` | a live loop end of another loop that one of the region's blocks runs over |
| CCOUNT waits skipped | `spinSkipped_` | instructions of CCOUNT waits `Exec` skipped (§1.3) |
| loop ends outside | `loopOutside` | entries with a live loop end in the range but in none of the blocks |
| recompiled | `loopRecompiles` | regions compiled again with the live loop that kept them out |
| budget | `declineBudget` | budget smaller than the head block |
| ENTRY / RETW | `entryRuns` / `retwRuns` | `ENTRY` and one-`RETW` blocks run on `Exec`'s fast path (counted as executed, not native) |

At exit `EspXtensaCpu` prints `compiles rejected flushes bytes calls insns`. A non-zero `flushes` means the
64 MB arena filled.

To see *which* instruction leaves regions, count block entries without a region by their first instruction. That
was done in a temporary build for [research-esp-waits.md](research-esp-waits.md) §6; the product has no such counter.

### 2.3 Host profilers

- macOS `sample`: [measurement 1](../../../tools/poc/053-xtensa-jit/measurement-1-profile.md) §2 used it, with
  `tools/poc/053-xtensa-jit/python/sample_self.py <sample.txt> <marker> [top]` for self time per function in the
  threads containing `marker`.
- `xctrace`: `tools/profiling/xctrace/record.sh` and `xctrace_profile.py`
  ([recipe](../../../.recipe/testing/host-profiling.md)); attach to the headless `unreal-qt` and report the ESP
  worker thread.
- Instruments CPU Counters (frontend / L1I / mispredicts): measurement 2, "Native region-to-region chaining:
  dropped". Its event-sampled PMIs carry no call stacks.
- JIT code has no symbols: the code registers no perf map or jitdump, so profilers show the arena as anonymous
  addresses. Measurement 2 reports it as "native code" / "JIT-compiled Xtensa code".
- `-DUNREAL_XTENSA_PROFILE` build with `UNREAL_XTENSA_PROFILE=<prefix>`: a `.host` and a `.blocks` dump per emulated
  second; `tools/poc/053-xtensa-jit/python/analyze_profile.py <prefix> <from-s> <to-s> [--top N]` prints the split,
  top blocks, concentration, block lengths, opcodes and block ends.
- Linux `perf`: no project document covers it for this JIT.

### 2.4 Workloads (headless, WebAPI / MCP, muted)

Drive `unreal-qt` headless through WebAPI / MCP, as in [the VDAC4 recipe](../../../.recipe/machines/tsconf-vdac4.md):
create `TSL-VDAC4`, mute, insert the SD folder as `sd.zc`, load the `.SPG`, then `run_frames` until `app.running`,
then the warm-up. Time `run_frames` of N frames (ms per frame = wall time / N). Check a picture hash and the PC at
the end of every run: an optimization keeps them unchanged.

| Workload | As measured | Notes |
|---|---|---|
| DOOM-VDAC4 1.1 demo loop | 6000 warm-up frames, 600 or 3000 timed, picture hash at the end | ESP worker no longer the longest thread (measurement 2) |
| R-Type VDAC4 attract | 12000 frames, a picture every 1500 | renderer-heavy ([eve-async-drawing.md](eve-async-drawing.md) §6.3) |
| Metal Slug VDAC4 (`_MSLUG.SPG`) | in game, 6000 frames warm, `run_frames` as fast as it can | the JIT steps of 2026-11-28/29 were measured here; recordings start after `MS BOOT` and one `MS PERF` window ([ttd-design.md](ttd-design.md) §9.5) |
| Quake II (`_Q2.SPG`) | `run_frames`, 15000 warm-up frames, 12-20 rounds | the real-time A/B (2.5 s samples) swings 2.5-6.6 ms with the scenes: not used for decisions (measurement 2) |

- `msfps.py` (Metal Slug fps, cited in [ttd-design.md](ttd-design.md) §9.5) is **not in the repository**: no file
  under `tools/` has that name. Rebuild the method from measurement 2.
- Quake II has a timed core queue since 2026-11-29 ([quake2.md](quake2.md) §8.4). The demo went from 78.5 fps untimed
  to 32-37 fps, so its ESP work per machine frame changed. Re-baseline: Quake II figures from before it (§4) do not
  compare with runs after it (`UNREAL_VDAC4_Q2_TIMING=0` gives the untimed model).
- The first run after switching games gives other pictures, with the interpreter too. Compare the runs after it
  (measurement 2, Notes).

### 2.5 ms per frame vs native share

- The frame time decides. Native share and `Exec` counts only explain it.
- The first chaining try cut region calls from `Exec` 400 M -> 194 M and `RETW` in `Exec` 190 M -> 15 M, yet the
  frame did not move (+0.07 %, 16 rounds). The work moved into larger exits (measurement 2).
- The ESP reaches the frame only through the waits. DOOM: the coverage step gave ESP jobs -5 % and waits -9 %, but
  only -0.5 % on the frame ([research-esp-waits.md](research-esp-waits.md) §6). Read `esp_job_ms`, `esp_wait_ms` and
  `esp_jobs` in the `threads` block of `GET /api/v1/emulator/{id}/vdac4/state` (polling it never parks the
  emulation thread) after the warm-up and after the timed part.

## 3. A/B discipline

- **Same binary, environment switch** where a switch exists (§2.1): A and B differ only in the variable. Otherwise
  two builds of one toolchain in detached worktrees; for a merge, A is its first parent
  ([performance-guidelines.md](../../guidelines/performance-guidelines.md) §4).
- **Interleave and reverse**: A, B, A, B, then B, A. Do not wait for a quiet host; buy precision with rounds
  (the JIT steps used 6-24). Record the load at start and end. Report the mean of the paired per-round differences.
- **Know the noise (A/A)**. The x86 speed run of [TODO.md](TODO.md) (2026-11-24, i7-11850H, gcc 15, Release + LTO,
  pinned cores) saw an A/A spread of about 10 % on a quiet host, the first run of a pair slower, hence ABBA.
  Measurement 2 notes an earlier 8-round -1.28 % that later runs did not repeat. The perf guidelines name code-layout
  noise on Zen 2.
- **LTO**: development, test and CI builds go without LTO; LTO is for release packages and benchmarks
  ([tools/build/README.md](../../../tools/build/README.md)). [performance-guidelines.md](../../guidelines/performance-guidelines.md)
  §4 asks for `-DUNREAL_LTO=ON` on an `unreal-qt` frame-time A/B. The JIT measurements of measurement 2 say "release
  build" without stating LTO. Use the same setting on both sides and state it.
- **Both backends**: a change in `xtensa-jit.inc` reaches both; measure arm64 (Apple build host) and x86-64. The
  POC charter names Linux x86-64 and the Steam Deck (x86-64) as the second host.
- **Exactness**: same picture digest and PC on every build and round, plus the tests:

| Test | Run |
|---|---|
| `XtensaJit_Test.*` (random programs vs interpreter, 100 seeds, 600 in the long tier; divisions and bit counts; windowed calls) | `tools/build/test.sh --gtest_filter='XtensaJit*'`, and with `UNREAL_LONG_TESTS=1` |
| `XtensaCpu_Test.*` interpreted (the default: the Cpu starts with the JIT off) | `tools/build/test.sh --gtest_filter='Xtensa*'` |
| `XtensaCpu_Test.*` with a region at every first entry | same filter with `UNREAL_XTENSA_JIT=1 UNREAL_XTENSA_JIT_HOT=1` (as measurement 2 did) |
| `XtensaCpu_Test.CompiledCodeMatchesNative` | GCC `-O2` output of `programs/bench.c` against the host build of the same C |
| VDAC4 machine tests (`Vdac4*`), TTD seek tests | `--gtest_filter='Vdac4*'` |

- Regenerating the test programs: `core/tests/3rdparty/unreal-xtensa/programs/genprograms.py --toolchain <dir>`
  (ESP-IDF `xtensa-esp-elf`, GCC 16) rewrites `xtensaprograms.h`.
- **Bit-exact on every platform**: the x86-64 division path avoids `IDIV` for a divisor of -1. `MADD.S` / `MSUB.S`
  round once on every host (f7732df1c / 3e5b63aa5). Run the JIT tests on macOS arm64 and Linux x86-64 at least, as
  83c52125d did.

## 4. What was done

Effects are as written in the commit or the named document. MS = Metal Slug VDAC4; "paired" = mean of per-round
differences.

| Commit (landed via) | Date | Change | Effect | Workload, method |
|---|---|---|---|---|
| 2aae1bb51 | 11-17 | POC block JIT: native prefix of one block, back to `Exec` after it (never landed) | DOOM -16 % (commit) / -13 % (measurement 2), R-Type -12 % | DOOM, R-Type, M3 Ultra |
| b6dd21602 | 11-17 | Region JIT, arm64: blocks reachable from a hot head, loops, float, registers across the region | DOOM 3.67 -> 2.88 ms (-22 %), R-Type 3.41 -> 2.73 (-20 %); 91 % native | measurement 2, interleaved |
| e15687ebf | 11-18 | x86-64 backend, Windows; neutral part to `xtensa-jit.inc` | Windows MSVC 2022: DOOM 10.26 -> 9.35 ms, R-Type 10.25 -> 8.94 | pictures identical |
| d93910137 | 11-18 | `esp_jit` feature, on by default | DOOM 2.9 ms JIT vs 3.66 interpreter | live switch, same picture |
| b11fee65e | 11-20 | JIT off on Windows arm64 (the x86-64 backend was picked there) | build fix | - |
| 83c52125d | 11-22 | `QUOU` / `QUOS` / `REMU` / `REMS`, `NSA` / `NSAU`, `MOVT.S` / `MOVF.S` compiled, both backends | native 92.0 -> 94.8 %, loop refusals 34 M -> 15 M; DOOM ESP jobs -5 %, waits -9 %, frame 2.024 -> 2.014 (-0.5 %) | DOOM, 3 rounds ([research-esp-waits.md](research-esp-waits.md) §6) |
| ef5725986 | 11-24 | `HoldCode` / `KeepHeldCode`: a TTD restore keeps translated code | DOOM seek median 32-33 -> 26-27 ms | seek, not frame |
| 69fe62802 (9c3d0b2c1) | 11-28 | "xtensa fold": `Exec` runs region-heading `ENTRY` and one-`RETW` blocks on their fast paths | MS -5.7 / -4.9 / -4.4 % per frame (6 / 6 / 8 rounds); Quake II neutral | MS, interleaved vs master, loaded host |
| 34e7a8f41 (da3487953) | 11-28 | one shared exit tail per region, both backends; `LDP` / `STP` moves on arm64 | MS -0.61 / -0.90 / -0.74 % (12 / 12 / 16 rounds) | MS vs master |
| 79344bf50 (282cdbe98) | 11-28 | region ends at a block heading its own region | code 33 -> 18 MB; MS -0.84 % (12 rounds, loaded) / -0.26 % (16, quiet); Quake II -1.9 % (6 rounds) | MS, Quake II |
| 722af984f (b63e6bd0f) | 11-29 | arm64 native chaining, native `RETW` and `CALLn` `ENTRY` | vs master 282cdbe98: MS -0.85 % (24 rounds), Quake II 4.947 -> 4.745 ms (-4.0 %, 20 rounds); `CHAIN=0` -0.50 / -0.96 % | `run_frames`, Quake II warm 15000 |
| 3ef854048 (0e308ca84) | 11-29 | arm64 stack-page fast path | MS 3.424 -> 3.391 (-0.87 %, 16 rounds), Quake II 4.826 -> 4.803 (-0.44 %, 12 rounds) | paired, same digests |
| (uncommitted) | 11-30 | `Exec` skips the passes of a CCOUNT wait (`rsr.ccount r; sub r, r, s; bltu r, t, self` or `bgeu t, r, self`, GCC's busy delay) that branch back; both backends, the interpreter too | Quake II with the timed queue 12.22 -> 5.62 ms per frame (-54 %, 8 rounds, all rounds); 73.4 G of 104.3 G ESP instructions skipped; DOOM 4.65 / 4.65 (no such wait). Same core counters and ESP memory (DRAM + 8 MB PSRAM) as master after 6000 frames | `run_frames`, Quake II warm 15000 `UNREAL_VDAC4_Q2_TIMING=1`, concurrent A/B vs master c352a95d5, host load 33-80 |
| (uncommitted) | 11-30 | The bomzh-3D model draws a line piece by `segment_fast` (fields and counters in locals, gradients stepped, the perspective end reused) and `bz_zenc` by `countl_zero` (`3rdparty/bomzh/VENDORED.md` change 4); the shown picture through a 256-color table, straight to RGBA (`bz_shown_rgba`) | Quake II command stream replay (300 frames) 566 -> 358 ms (with `segment_fast` instances for the four most drawn modes), same SDRAM, state and counters; random-polygon test against `segment`; Q2 timed with the CCOUNT skip 10.87 -> 4.22 ms vs master (6 rounds); 6000-frame state as master |
| (uncommitted) | 11-30 | A live loop's end keeps a region out only when one of its blocks runs over it (not anywhere in its address range), a region compiled without the loop that keeps it out is compiled again once with it | DOOM native 92.6 -> 99.6 %, loop refusals 88 M -> 44 K, 1.99 vs 2.05 ms (-3 %, all 6 rounds); DOOM and Quake II ESP memory as master after 6000 frames |
| (uncommitted) | 11-30 | All three steps above, every TSL-VDAC4 game, master and this build at once (M3 Ultra, 6000 / 4000 / 9000 warm-up frames, 4 blocks of 300) | ESP memory, screen, app log and Quake II counters the same in all six runs. ms per frame: Quake II timed 10.1 -> 3.8, untimed 7.5 -> 6.2, DOOM 1.98 -> 1.91, R-Type 2.08 -> 2.08, Metal Slug 3.08 -> 3.09, HMM2 start (no HMM2.DAT) 1.23 -> 1.25 |
| (not taken) | 11-30 | bomzh-3D after the mode instances: the world (0x419: perspective, z test > with z write, lightmap in every point) is 63 % of the replay, about 20 cycles a point (z read 13 %, texture cache 12 %, lightmap 9 %, the rest spread); 30 % of its points fail the z test, the texture cache hits 99.2 % | Tried, same hash, none kept: counters derived after the loop, lightmap cell bytes kept while the cell stays (both within ±3 % noise), z and color through direct pointers (0), the same-line texture cache skip (+3 %), no branch on the z test (+20 %: the failing 30 % then do all the work), texture cache with no branch (0). The rasterizer is at the exact model's cost |

Related, outside the JIT, on the same ESP worker ([measurement 1](../../../tools/poc/053-xtensa-jit/measurement-1-profile.md) §4-6):
the ROM trap kind resolved once (`RomTrapAt`, -4.6 % of the DOOM frame), one SPI transaction per FT word, and the
word-wise frame conversion (-18 % together).

Tried and dropped (measurement 2):

| Try | Result |
|---|---|
| Chaining on unshared regions (first try, 2026-11-28) | +0.07 % (16 rounds): work moved from `Exec` into the exits; mispredicts stayed at 12 % |
| Regions with only blocks the interpreter has run | 14 MB of code but +2.94 %: a third more region calls |
| Never-run blocks placed after the hot ones | -0.23 %, noise |
| Dense placement of hot regions | not tried: iTLB costs 0.1 %, and the I-cache works in 64-byte lines |

## 5. What is left

### 5.1 Measured facts that bound the next step

- **Where the frame goes.** On DOOM the ESP worker is no longer the longest thread; the emulation thread is
  (measurement 2). The waits for ESP jobs were about 11 % of the DOOM frame (0.22 ms of 2.02 ms,
  [research-esp-waits.md](research-esp-waits.md) §1). A faster JIT moves the frame only through those waits.
- **Owner's order for Metal Slug** ([TODO.md](TODO.md), 2026-11-26): FT812 (done), then the Xtensa JIT, then the
  TS-Conf side (DramWait, the arbiter, DrawRange, the interrupt catch-up).
- **Frontend-bound.** Instruments counters on MS before the shared tail: about a fifth of the bandwidth lost in
  delivery (L1I misses about 8 %, fetch restarts about 6 %, fetch width about 9 %), iTLB 0.1 %. After sharing, 90 % of
  region calls sit in 689 KB against the M3's 192 KB L1I (measurement 2).
- **Remaining interpreter work** after 83c52125d on DOOM: `ENTRY` 25 M and `RETW.N` 24 M entries
  (§6 of research-esp-waits). The fold and chaining have since covered most of them on MS. No `JIT_STATS` breakdown
  was recorded after 722af984f: take one first.

- **Steam Deck (2026-11-30, [TODO.md](TODO.md)).** Every game fits the 20 ms frame: Quake II (timed) at most
  11.5 ms, Metal Slug 11.0 ms; only the untimed Quake II model reaches 18.5 ms. The x86-64 items below would add
  headroom, not make a game playable.

### 5.2 Candidates

Statuses as of 2026-11-30. Items 1-4, 6, 8-10 have not changed since 2026-11-29 (no commit, branch or worktree with
work on them).

| # | Candidate | Basis | Status |
|---|---|---|---|
| 1 | x86-64 chaining, native `RETW` / `CALLn` `ENTRY` (`ChainEntry` TODO) | arm64: Quake II -4.0 %, MS -0.85 % | **untested on x86-64**; matters for the Steam Deck (x86-64) |
| 2 | x86-64 stack-page fast path and paired moves | arm64 stack path: MS -0.87 %, Quake II -0.44 %; pairs measured only together with the shared tail | **untested on x86-64** |
| 3 | x86-64 register pressure: 9 pool registers, the rest in frame slots | code | **untested**: count regions using more than 9 guest registers first |
| 4 | Smaller code footprint (frontend share above) | counters | partly tried (§4 dropped list); a new idea needs the counters again |
| 5 | Instructions still not compiled (§1.4 list) | entry counter by block start (temporary build, 2026-11-30) | Quake II (timed queue): two CCOUNT waits (`RSR`) were 99 % of the interpreted instructions; handled by the skip (§1.3, §4), not by compiling `RSR`. DOOM: no hot block outside regions. Other games not counted |
| 6 | `ENTRY` / `RETW` inside a region (window change mid-region, spill / fill) | research-esp-waits §6: on DOOM at most 0.13 ms of ESP work, under 2 % of the frame | judged not worth it on 2026-11-22; chaining now covers the boundary |
| 7 | Refusals by window / loop / budget | 2026-11-30, `UNREAL_XTENSA_JIT_STATS`: before, DOOM native 26-155 M vs loop 44-193 M; the top refusals were a function entered after a `break` left its loop live (the end in the range, in no block) and a loop body compiled on a one-pass run. After the precise check and the recompile: DOOM loop 44 K of 108 M native entries; window 0.9 M; Quake II (timed) window 3.8 M | **Loop: done (uncommitted, §4)**, DOOM -3 %: its frame is not ESP-bound any more. Window refusals left, small |
| 8 | Soft-float ROM routines (`__divsf3`) as helpers without a `Run` exit | measurement 1 §3 lever 3: about 1 M `Run` exits per 6 s on DOOM | **untested**; the name lookup part is done (`RomTrapAt`) |
| 9 | Symbols for profilers (a perf map / jitdump of regions) | §2.3 | tooling, no speed effect |
| 10 | Arena reuse after `InvalidateCode()` | code | **untested**; matters only for frequent app / module reloads |

## 6. Checklist for one step

1. Pick the workload(s) of §2.4 and note the build, the host and the load.
2. Baseline: `UNREAL_XTENSA_JIT_STATS=1` on the workload (native share, refusals, `Exec` `ENTRY` / `RETW`), and a
   profile of the ESP worker if the target is not obvious.
3. Put the change behind a switch where it is a mode (`UNREAL_XTENSA_JIT_*` pattern, read in `JitInitFromEnv`,
   a row in [environment-variables.md](../../emulator/environment-variables.md)).
4. Change both backends, or say which one is left out and why (the x86-64 debt is in §5.2).
5. Tests: `XtensaJit*` (default and long tier), `XtensaCpu*` with the JIT off and with
   `UNREAL_XTENSA_JIT=1 UNREAL_XTENSA_JIT_HOT=1`, `Vdac4*`. Add a differential test for the new kind or path.
   Run them on arm64 and x86-64.
6. A/B in one binary: switch on vs off, interleaved and reversed, 12-24 rounds, plus an A/A if the effect is under
   about 1 %. Same picture digest and PC every round. Then against master.
7. Read the counters again: did the step remove what it targeted? Report the frame either way.
8. Record: the commit message gets the rounds, the means and the workloads. Add a section to
   [measurement 2](../../../tools/poc/053-xtensa-jit/measurement-2-jit.md), including dropped tries. Add a row to
   §4 here and update §5 and the [TODO.md](TODO.md) item.

## 7. Where the sources disagree

| Older | Newer (wins) |
|---|---|
| [design.md](design.md) §7.3: "A JIT is not planned" | §11 and d93910137: the JIT ships on by default |
| [research-esp-waits.md](research-esp-waits.md) §6 (11-22): `ENTRY` / `RETW` work not worth it (DOOM estimate) | 69fe62802 (11-28): the boundary fold gave MS about -5 % |
| [TODO.md](TODO.md) Metal Slug item: "as many interpreter entries as native ones today" | 69fe62802 and 722af984f removed most of them |
| measurement 2, "Native region-to-region chaining: dropped" | the same document, "Native chaining again", landed as 722af984f |
| 2aae1bb51: block JIT DOOM -16 % | measurement 2 table: 3.20 ms, -13 % |
| `xtensa-jit.inc` / `xtensa-jit-x64.inc` / test headers: "POC 053 ... Never lands as is"; `xtensa-cpu.h`: "off unless UNREAL_XTENSA_JIT=1" | d93910137: the board turns it on through `esp_jit` (the Cpu itself starts off) |
| POC README constraint: Linux `mmap` RW -> RX | the code maps the arena RWX on Linux |
