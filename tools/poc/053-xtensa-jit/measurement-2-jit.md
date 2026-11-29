# POC 053 - measurement 2: block JIT and region JIT (arm64)

Host: M3 Ultra (.20), release build, `TSL-VDAC4`, headless unreal-qt driven over WebAPI, muted. DOOM-VDAC4 1.1 demo
loop (6000 warm-up frames, 600 timed, picture hash at the end); R-Type VDAC4 1.0 attract loop (8 pictures, one
every 1500 frames, 12000 frames timed). Interleaved rounds, interpreter (`UNREAL_XTENSA_JIT=0`) and JIT
(`UNREAL_XTENSA_JIT=1`) from the same binary.

## Variants

| Variant | What runs natively |
|---------|--------------------|
| a-interp | nothing: the predecoded-block interpreter (computed goto) |
| b-jit-blocks | a native prefix of one interpreter block (ALU, shifts, multiplies, loads / stores with a fast-path page check, branches, calls); back to `Exec` after every block |
| b2-jit-regions | a region: every block reachable from a hot block by direct branches, jumps and fall-throughs, up to calls, returns and window changes. Native jumps between its blocks, guest registers in host registers across the region, the budget in a register, single-precision float with the interpreter's NaN rules, zero-overhead loops (`LOOP*`, the loop-back check at LEND) |

Every variant is bit-exact against the interpreter: `XtensaJit_Test.RandomProgramsMatchTheInterpreter` (600 random
programs x 40 runs with random budgets, float registers with NaNs and infinities, live loops; state, memory and run
result compared after every run) and the 23 `XtensaCpu` tests with a region compiled at every first entry.

## Results

| Variant | DOOM ms/frame | R-Type ms/frame | Pictures | Native share (DOOM) |
|---------|---------------|-----------------|----------|---------------------|
| a-interp | 3.67 | 3.41 | reference | 0 |
| b-jit-blocks | 3.20 (-13 %) | 3.03-3.40 (-12 %) | identical | - |
| b2-jit-regions, no loops | 3.28 (-11 %) | 2.86 (-16 %) | identical | 36.6 % |
| b2-jit-regions with loops | **2.88 (-22 %)** | **2.73 (-20 %)** | identical | **91.0 %** |

Region entries refused in the run without loops (DOOM, 600 frames after warm-up): 222 M for a live loop end inside
the region against 43 M native entries. With loops: 23 M refused, 91 % of all guest instructions run natively.

## Where the time goes now (DOOM, 3000 frames sampled, busy ms)

| Thread | interpreter | b2 with loops |
|--------|-------------|---------------|
| emulation (Z80, TS-Conf arbiter, interrupts) | 5545 | 4997 |
| ESP worker | 6662 | 3118 (native code 816, `Exec` 491, FT812 bus ~1000) |
| FT812 renderer | 3440 | 3319 |

The ESP worker is no longer the longest thread: the emulation thread is, and the threads still wait for each other
(a frame takes longer than any thread is busy). A faster JIT alone moves the frame little from here.

## Notes

- The first run after switching games (DOOM -> R-Type, or the first run after a build) gives other pictures than the
  following runs, with the interpreter too: unreal-qt keeps some state across launches. Comparisons use the runs
  after the first one.
- Left to the interpreter: `ENTRY` / `RETW` / `CALLn` boundaries (a region ends there), special registers, divisions,
  `CLAMPS` / `NSA`, MAC16, float compares into `MOVF.S`-style moves, the window check (a region is not entered
  when its register groups are not all free: 0.2 M entries).

## ENTRY / RETW at the region boundary (2026-11-28)

Metal Slug VDAC4 (in game, 6000 frames warm, run_frames as fast as it can, interleaved rounds vs master): the region
JIT ran 94.5 % of the guest instructions natively, yet the interpreter had as many block entries as the regions
(403 M against 400 M): 263 M of 275 M interpreted entries were one-instruction blocks, `ENTRY` (132 M) and `RETW.N`
(131 M), two per windowed call. `Exec` now runs an `ENTRY` heading a region in front of it and a `RETW` a region
leaves at right after it, on their fast paths (no spill, no fill, no loop end next to them); anything else still goes
to the interpreter's handler (`UNREAL_XTENSA_JIT_WINDOWED=0` turns it off).

| Run | master ms/frame | fold ms/frame | paired |
|-----|-----------------|---------------|--------|
| 1 (6 rounds) | 4.888 | 4.612 | -5.7 % |
| 2 (6 rounds) | 8.317 | 7.251 | -4.9 % |
| 3 (8 rounds) | 4.364 | 4.166 | -4.4 % |

Same picture and PC on every build. Quake II: neutral (6.74 / 6.53 ms, same picture). The host was shared with other
builds (load 6-90), hence the spread of the absolute numbers.

## Native region-to-region chaining: dropped (2026-11-28)

Tried on top of the fold above (arm64 only): a region exit looks the next block up inline and branches into the next
region without returning to `Exec` (window groups and loop state checked in the exit); a region ending in `RETW` runs
the return natively and chains; a `CALLn` tail runs the callee's `ENTRY` natively (fast path: no spill, budget left,
callee groups free) and branches into the callee's region. Bit-exact (143 xtensa tests, same Metal Slug picture
digest on every build).

The mechanics worked: region calls from `Exec` 400 M -> 194 M, `RETW` in `Exec` 190 M -> 15 M, `ENTRY` in `Exec`
199 M -> 96 M. The frame did not move: Metal Slug in game, 16 interleaved rounds, chained +0.07 %, chaining built in
but off -0.23 % (noise; an earlier 8-round run gave -1.28 % that later runs did not repeat). Sampling showed the time
moving from `Exec` (10.7 % -> 5.4 % of the thread) into the JIT code (22.1 % -> 27.9 %): the work `Exec` did per
boundary went into larger exits, not away.

CPU counters (Instruments CPU Counters, emulation thread, M3 Ultra, two recordings per build):

| Mode / metric | master | chained |
|---------------|--------|---------|
| Bottlenecks: useful | 54.3 / 61.3 % | 59.0 / 59.1 % |
| processing | 9.6 / 7.2 % | 6.8 / 6.8 % |
| delivery (frontend) | 24.8 / 19.5 % | 22.1 / 22.1 % |
| discarded (mispredicts) | 11.3 / 11.9 % | 12.1 / 12.0 % |
| Delivery: L1 instruction cache misses | 8.3 / 7.9 % | 5.3 / (15.9) % |
| instruction TLB misses | 0.1 / 0.2 % | 0.1 / 0.3 % |
| other latency (fetch restarts) | 6.1 / 5.7 % | 6.5 / (4.7) % |
| fetch bandwidth | 9.0 / 8.7 % | 10.3 / (7.1) % |

(The second chained delivery recording was shorter and disturbed; in brackets.) The `Exec` dispatch was not what
cost the time: mispredicts stayed at 12 %, the indirect branch in `Exec` was replaced by indirect branches in the
exits. The frontend loses about a fifth of the bandwidth, split between L1 instruction cache misses, fetch restarts
and fetch width; the instruction TLB plays no part (the 64 MB arena is fine). Per-address attribution was not
available: event-sampled PMIs from `xctrace` carry no call stacks, so the split between JIT code, the Z80 and TSConf
stays unknown. The code is kept outside the tree; the next try is a smaller JIT footprint (one shared exit per
region, denser placement of hot regions), aimed at the instruction cache share.

## Smaller exits and register moves (2026-11-28)

Every exit of a region wrote back the written registers itself (three instructions per register: index, wrap, store)
before its epilogue, up to some 55 instructions per exit, most of them never run but all of them in the instruction
cache next to the hot path. Now an exit gives the not-run instructions back to the budget, sets the guest pc and
branches to the one shared tail of the region (two to four instructions); the tail writes back and returns. Both
backends. On arm64 the prologue and the tail also move the registers at fixed offsets from `ar + wb4 * 4` in
`LDP` / `STP` pairs when the window does not wrap (`wb4 <= 48`), else one by one as before.

Metal Slug in game, interleaved rounds vs master, same picture digest on every build:

| Run | master ms/frame | new ms/frame | paired |
|-----|-----------------|--------------|--------|
| shared tail, 12 rounds | 3.407 | 3.381 | -0.61 % |
| + paired moves, 12 rounds (load up to 89) | 3.584 | 3.538 | -0.90 % |
| + paired moves, 16 rounds | 3.548 | 3.534 | -0.74 % |

Small but the same sign in every run. x64 (MSVC 2022): builds without warnings, the 143 xtensa / VDAC4 tests pass.

## The compiled code: where it is, what it holds (2026-11-28)

A temporary dump of every region (size, calls; Metal Slug in game, 6000 frames warm) gave the map: 33 MB of code in
19.5 k regions, no flush; 50 % of the region calls in 67 KB, 90 % in 745 KB, 99 % in 3.7 MB (the M3's L1 instruction
cache: 192 KB); the 300 hottest regions spread over 22 MB of the arena; median region 650 bytes, 22 guest
instructions per call. A region took everything it reached from its head (up to 2048 instructions), so every hot
head compiled its own copy of the code after it.

| Try | Code | 90 % of calls in | Frame |
|-----|------|------------------|-------|
| Region ends at a block heading its own region (exits to it) | 33 -> 18 MB | 689 KB | Metal Slug -0.84 % (12 rounds, loaded host), -0.26 % (16 rounds, quiet); Quake II -1.9 % (6 rounds), kept, `UNREAL_XTENSA_JIT_SHARE` |
| + only blocks the interpreter has run (others exit) | 14 MB | 387 KB | +2.94 %: a third more region calls, the exits cost more than the cache saves; dropped |
| + blocks never run placed after the hot ones (no new exits) | 18 MB | 688 KB | -0.23 %, noise: by compile time nearly every reachable block of a hot region has run; dropped |

Dense placement of the hot regions was not tried: the instruction cache works in 64-byte lines, so the order of the
regions in the arena does not change the misses, and the instruction TLB (what placement would help) costs 0.1 %.

## Native chaining again, on the shared regions (2026-11-28)

With regions ending at blocks that head their own region (above) there are more region-to-region exits, so the
chaining dropped earlier was rebased on the shared exit tail: the stub of an exit after a whole block, `Jx`, `RET`,
`CALL0` / `CALLX0` branch to a chain tail (write back, look the next block up in `lookup_`, its region's groups
free and no loop live: drop the frame and branch into it, else return), `CALLn` to a call tail running the callee's
`ENTRY` natively, a block ending in `RETW` runs it natively and chains. arm64 only (`UNREAL_XTENSA_JIT_CHAIN`);
x64 keeps the plain exits (builds and passes on MSVC 2022).

| Game | chained ms/frame | `CHAIN=0` ms/frame | paired |
|------|------------------|--------------------|--------|
| Metal Slug (16 rounds, run_frames as fast as it can) | 3.388 | 3.407 | -0.60 % |
| Quake II (12 rounds, run_frames as fast as it can, warm 15000) | 4.612 | 4.761 | -3.31 % |

Longer, against master (282cdbe98), same picture on all three: Metal Slug 24 rounds 3.473 (master) / 3.451
(chained, -0.85 %) / 3.455 ms (`CHAIN=0`, -0.50 %); Quake II 20 rounds 4.947 / 4.745 (-4.00 %) / 4.894 ms (-0.96 %).
`CHAIN=0` is not slower than master either: `Exec` now folds a one-instruction RETW block after any block.

Same picture digest on both. The real-time Quake II A/B (frame time over 2.5 s samples while the demo plays) gave
+3.1 % and +2.5 % the other way: its samples swing from 2.5 to 6.6 ms with the scenes of the demo, so it is not used
for decisions any more; Quake II is measured with run_frames like Metal Slug.

## Stack-page fast path (2026-11-29)

Windowed code reaches its stack frame through `a1` (`l32i` / `s32i` / `l8ui` / `l16ui` / `l16si` / `s8i` / `s16i`
with base `a1`), and every such access went through the full translation. A region that does not write `a1` and
has at least two such accesses now translates `a1`'s page once in its prologue: two pool registers hold the host
address of `a1` and the bytes left in its page (0 when the page is not plain read-write memory, e.g. code or a
device). Each stack access then is `cmp room, imm + size; b.lo slow` and one host load or store; the slow path,
emitted after the blocks, is the old translation. arm64 only (`xtensa-jit-a64.inc`), x64 unchanged.

| Game | master ms/frame | stack path ms/frame | paired |
|------|-----------------|---------------------|--------|
| Metal Slug (16 rounds, run_frames as fast as it can) | 3.424 | 3.391 | -0.87 % |
| Quake II (12 rounds, run_frames as fast as it can, warm 15000) | 4.826 | 4.803 | -0.44 % |

Same picture digests; the xtensa JIT tests (interpreter vs compiled comparisons) pass.
