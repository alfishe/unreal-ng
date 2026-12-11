# Analysis layers

Typed program analysis built from what the emulated CPU does. The design and the phases are in
[docs/inprogress/2026-10-24-analysis-layers](../../inprogress/2026-10-24-analysis-layers/README.md); this page
describes what is built. Phase P1 is in: the **L0 access facts** and the `analysis` verbs on every plane. Phase P2
adds **L1 code behaviour**: `analysis build` replays a recording on an analysis instance and folds every instruction
into routines, a call graph, loops, record fields and data flow; `explain` gives a routine's fact sheet. Phase P3
adds the **L2 structure** (detectors over L1, a region store) and the **draft**: `query` lists the claims, `export`
writes a SkoolKit ctl / skool that builds relocatable, the record fields, a relocation layout and symbols. Phase P4
adds the media detectors and the gallery. Phase P5 adds **L3 review**: the findings register, the review queue whose
decisions go into the draft, the experiment runner on muted clones, directed coverage and candidate bugs. The agent
workflow on top of it: [.recipe/analysis/reverse-engineering.md](../../../.recipe/analysis/reverse-engineering.md).

## L0 access facts

The memory tracker (`MemoryAccessTracker`) has a level besides its mode:

| Level | What is recorded |
|-------|------------------|
| `counters` | the read / write / execute counters per address, the regions, ports, segments (as before) |
| `facts` | the counters plus, per byte, the facts below |

Per byte (`ByteFacts`, `core/src/emulator/memory/memoryaccessfacts.h`, 16 bytes, one cache line per access):

| Fact | Meaning |
|------|---------|
| kinds | bitmask of `OpcodeFetch` (the first byte of an instruction), `OperandFetch` (any other byte of an instruction: prefixed opcodes, displacements, immediates), `DataRead`, `DataWrite`, `StackRead` (POP, RET, RETI, RETN, EX (SP)), `StackWrite` (PUSH, CALL, RST, EX (SP), interrupt and NMI acceptance), `BlockAccess` (with DataRead / DataWrite: LDI.., CPI.., INI.., OUTI.. and their repeats), `WrittenWhileCode` (written after it was fetched as code: self-modifying code) |
| last reader, last writer | the PC of the instruction of the last data or stack read / write |
| multi reader, multi writer | two or more instructions read / wrote the byte |
| first frame, last frame | the frame of the first and the last access |
| written values | the smallest and the largest value written, and how many distinct values: 1, 2 or 3+ (exact: two values are always the min and the max) |

Stack accesses carry the stack kinds instead of the data kinds. The HALT idle fetch (the byte after a HALT, fetched
and discarded while the CPU waits) is no instruction byte and records nothing.

### Modes

- `z80`: one 64K table (1 MB) for the Z80 address space.
- `physical`: one table per physical page (RAM, ROM, cache, misc), allocated when the page is first touched (256 KB a
  page); the same Z80 address in two banked pages keeps two sets of facts. `explain` takes the page (default: the page
  mapped at the address now).

The facts are allocated with the counters at level `facts` only and freed when the level goes back to `counters` or
tracking is switched off. A reset of the counters (and a new session) clears them; segments do not touch them; a
stopped session keeps them until the next start.

### How a byte gets its facts

The memory code sees reads and writes, not instructions. The Z80 marks the running instruction's class in a
one-byte access context: after the opcode fetch it looks the opcode up in a 256-entry table per prefix (base for
none / DD / FD, ED; CB has no stack or block opcode), interrupt and NMI acceptance set `Stack` around their two
pushes, a halted CPU sets `HaltFetch`. The Z80 stores the context only while a tracker at level `facts` has
attached its byte (`Z80::SetAccessContextSink`): with the tracker off or at `counters`, the cost is one relaxed load
of a null pointer per instruction. Opcode vs operand: an execute-kind fetch at the instruction's M1 PC is the opcode,
every other one an operand.

Cost (M1 Ultra, [memorytracker-p1.md](../../inprogress/2026-10-24-analysis-layers/baselines/memorytracker-p1.md)):
level `facts` stays within the budget of 1.25x level `counters`.

Machines on their own CPU engine (`ICpuEngine`: the engine runs the instruction, not `Z80Step`) get no access
context: their stack and block accesses are recorded as plain data accesses.

## L1 code behaviour

Code: `core/src/debugger/analyzers/analysis/` (`replaytracer.h`, `replaywindow.h`, `l1builder.h`, `l1model.h`,
`z80opinfo.h`, `analysisjobs.h`).

### How L1 is built

1. **Record.** `analysis start record=true` starts the TTD recording (the engine, `TimeTravelController`) next to
   the L0 facts. Any TTD recording of the instance serves as well.
2. **Capture.** `analysis build` ends the recording and captures the session as a `TraceBundle`: the TTD session
   file in memory (journals and keyframes), the source's configuration, and what the same session left on the
   source (L0 facts, coverage, call trace: named in the bundle, read where they are). The source's CPU is held only
   for the capture.
3. **Replay.** A worker thread makes the **analysis instance**: a headless machine of the same model and devices,
   sound off and muted, logging off, that loads the session file, seeks to the first keyframe and runs to the end of
   the recording. The instruction-start hook and the bus hook are set on this instance only, so the source and
   every other instance never see the tracer. At each frame boundary that has a keyframe the replayed CPU is
   compared with it (`checked`, `diverged`).
4. **Fold.** `L1Builder` folds each instruction as it ends (its PC as physical page + offset, the opcode class,
   the registers read and written, the memory operands and their values, the ports) into per-instruction-location
   state, a shadow call stack and the active loops. No trace is stored: memory grows with the code executed, not
   the length of the recording (1.2 MB for 5 minutes of Garfield).
5. **Build.** At the end the structures below are built, every list sorted and every number an integer, so two builds
   of one recording serialize byte for byte the same on every compiler (`L1Result::ToJson`). Besides the byte uses
   (`byte_use`, one row a run of bytes alike, runs with no flags left out: `[page, offset, length, flags, first reader
   page, offset, last reader page, offset, written, overlaid]`, a reader `65535, 0` when none, `written` and
   `overlaid` 0 or 1), the JSON holds the counters dense per page (`byte_counts`, 16 K each: `reads` and `writes`,
   both saturating, and `first_frame` / `last_frame` of any access, in frames since the replay's first: 0 with no
   access, and also for an access in that first frame), the input of a memory heatmap; executions are the
   instructions' (`instructions`).

### Replays

The L1 build and the access trace (`analysis trace`, below) are two consumers of one replay, `ReplayWindow`
(`replaywindow.h`). Each step of it is TTD's or the CPU's; the class only puts them in order and keeps the hooks
to the run:

| Step | Done by |
| --- | --- |
| the analysis instance, the recording loaded into its TTD | `AnalysisInstance::Make` (the `TraceBundle`'s session file) |
| the machine at the window's start, from the nearest keyframe | `TimeTravelController::SeekTo` (a start before the first keyframe starts there) |
| the recorded inputs played, not new ones recorded | `TimeTravelController::ReplayModeScope` |
| every instruction start, every bus cycle, every tool edit's write | `Z80::m1TraceHook`, `Z80::busTraceHook`, `TimeTravelController::SetEditWriteObserver`, set for the run only (`HookScope`: taken off on any exit). A port read's value is the byte the CPU took - the recording's port journal value, the floating bus - not the replay's live device answer (a tape is not played in a replay) |
| frame by frame to the window's end, a callback at each chunk's boundary | `Emulator::RunTStates`; the callback may stop the run (a cancelled build), a hook may call `Stop()` (the trace's end reached) |

`RunTo` answers `Finished`, `Stopped` or `Stalled` (the clone stopped advancing). What a consumer adds is its own:
L1 folds the hooks' calls into `L1Builder` and compares the CPU with each keyframe at the boundaries; the trace
classifies the bus cycles (a read at the next byte of the instruction is a fetch) and writes them to its file. A new
consumer (a per-device trace, a data-flow pass) takes the same class, so it replays exactly what L1 replays.

A recording can be **loaded** instead of made: `time_travel dump` writes the session to a `.ttd` file, `time_travel
load` reads it into another instance of the same model and card set, and `analysis build` replays it there as often
as needed. One recording of a game, from power-on through the load and the play, serves every later build.

### Stages and windows

A program that arrives in steps (a loader in a BASIC REM, a code block that loads the next one, a depacker, a title
overlay replaced by the game) has more than one memory image: the draft of one moment does not hold the code of
another. L1 lists the **arrivals** (`CodeArrival`, `arrivals` in the JSON): the moments execution first enters bytes
the replay saw written before they ran, with the frame and t-state, the instruction that wrote the opcode, the one run
before, and the run of bytes that writer wrote around it. Running on through code one writer wrote is the same
arrival, so is coming back into it from a call elsewhere (a banner in a REM calling the ROM), and so is code one
routine wrote with several instructions (a depacker's literal and match copies): a tape block, a depacked game and a
copied overlay are one arrival each. The same run written to one Z80 address in another page (128K) is an arrival of its own. An arrival in the JSON: `at` (the Z80 address entered), `frame`, `tstate` (the
machine's t-state counter), `tinframe` (the point inside the frame in TTD time units, as `time_travel` and `memory_at` take it), `writer` (the instruction that last wrote the
opcode), `from` (the instruction run before), `written_from` and `written_to` (the writer's run, inclusive); `writer`
and `from` are empty when unknown (a write by no instruction, the replay's first instruction). At most 1 024 arrivals
are kept (`kMaxArrivals`), in time order. A host trap that writes over the bus (cpu.wd) is one instruction with
thousands of bus cycles: L1 keeps up to 131 072 of them (`L1Builder::kMaxSpill`: 64 K writes and their reads). A
**tool edit** of the recording (the fast tape load's block, a script's poke, applied by TTD past the bus) is reported
to L1 byte by byte as it is replayed (`SetEditWriteObserver`): each changed byte is a plain data write of the pending
instruction, and holds its own value from then on (the copy it held and its value provenance are forgotten); the
writes are reported through the paging after the edit, each physical page once. The fast tape trap runs the whole ROM loader at its entry's fetch and returns, so the entry (`$0556`)
never starts as an instruction: the block's writer is the `CALL` into the loader, and its bytes are data writes, not
pushes of that `CALL`.

`build` takes a **window**: `from_frame` and `from_tinframe` (an arrival's `frame` and `tinframe`) and `to_frame`.
The analysis instance seeks there, the start image is the memory at that moment, and the replay ends before
`to_frame`: each stage is built, reviewed and exported from its own image, and the rebuild gate checks the stage's
bytes. A value out of bounds is refused at once (400: `from_frame` and `to_frame` at most 4 000 000 000,
`from_tinframe` at most 1 000 000), and so is a window that ends before it starts (`to_frame` not past
`from_frame`); a window outside the recording starts the job, which fails ("the window holds no frame of the
recording").

A byte is **self-modified** (`kSmc`) when it was written after it ran (or ran with other bytes than before); code
written before its first run (loaded, unpacked, copied) is not. A written-after-run byte that never runs again after any
such write is **overlaid** (`ByteUse::overlaid`, the last field of a `byte_use` row): another stage, or a buffer, was
laid over code that ran before (a title player under a game's playfield buffer). A patch ran again after a write into it
at least once (a last patch the recording ends before is still one): `kSmc` without `overlaid`. The code map's
`self-modifying` evidence counts only patches; overlays are L3's `code-overwritten`.

### Several sessions

A program played in several recordings (one per level, per load, per input script) is one L1: `build` takes
`sessions`, the recordings to fold, in order. A name is `current` (this instance's own recording, captured as in a
plain build) or a session file (`ttd dump`, `time_travel` `dump`); the list is comma separated or one name per line
(an array on REST and MCP), at most 64. A session file is replayed on a machine made like this instance (its model,
its cards), so the instance must be the machine the file was recorded on; a file that does not fit fails the job
with the session's index and name.

Each session is replayed on its own clone, one after another, into one `L1Builder`
(`ReplayBuild(const std::vector<TraceBundle>&, ...)`, `L1Builder::NextSession`). What is folded adds up: the
instructions, their counts and T-states, the successor edges, the routines and the call graph, the loops, the
fields, the byte uses and counts. What followed one machine is dropped at the boundary: the call stack, the open
loops, the register and memory provenance (a byte is no longer "the copy of" another, the drawing pass ends). The
first instruction of every session is a `resume` entry, never a successor of the session before.

```mermaid
flowchart LR
    A["session 0<br/>frames 100..160"] --> B["L1Builder"]
    C["session 1<br/>frames 40..90"] --> B
    B --> D["one L1<br/>axis 100..210"]
```

| Field | Meaning |
|---|---|
| `replay.sessions[]` | one per session, in order: `name`, its own `first_frame` and `last_frame` (exclusive), `frames`, `frame_base`, `instructions`, `tstates`, `interrupts`, `checked`, `diverged`, `first_divergence` (its own frame) |
| `replay.*` | the sums; `first_frame` .. `last_frame` span the whole axis |
| `instructions[]` rows | one more element at the end: `[[session, frames it ran in, first_frame, last_frame], ...]`, the session's own frames |

Every other frame of the document (a routine's, a byte's, a copy's, a branch's, an arrival's) lies on **one axis**:
session 0 keeps its own frames, the next session follows where the one before ended. A frame `F` of the build is
frame `F - frame_base + first_frame` of the session whose `[frame_base, frame_base + frames)` holds it. A build of
one session has no `sessions` and no extra element: its document is unchanged.

Limits. No window (`frames`, `from_frame`, `from_tinframe`, `to_frame` are refused, 400). The start image of a
page is the first session's that mapped it at its start, the end image the last one's. An instruction whose bytes
differ between two sessions (another level's code at the same address) is `smc`, as one that changed within a
recording. The experiments and the coverage of L3 replay one recording, so on such a build they answer 409 and
name the reason; `explain`, `query`, `export`, `gallery`, `findings` and `review` work as on any build.

`ignore_readers` (any build) takes Z80 ranges (hex, comma separated: `5B00-5BFF,FE00-FE7F`) of code whose data
reads stay out of the byte uses: a depacker reads the packed stream where the program later lies, and those reads
say nothing of the program's bytes. Such an instruction's reads set no flag, no reader and no count on the byte;
its writes, its own code, its loops and the ranges it walked are folded as ever.

### The structures

| Structure | What it holds |
|-----------|---------------|
| Cfg | basic blocks (split at branch targets, after branches, at routine entries) with counted edges (fallthrough, taken); `JP (HL)` / `JP (IX)` / `JP (IY)` keep every target taken with its count |
| CallGraph | edges between routines: `call`, `rst`, `tail` (a jump into another routine's entry), `falls_into`, `dispatch` (a RET to an address the code pushed: PUSH + RET, a patched return address, or one the code built in both stack slots with plain writes such as `LD (HL),n`), `indirect` (JP (rr)), `interrupt` (the interrupted routine to the handler); counts and up to 8 sites. A shadow stack follows CALL / RST / interrupts and the RETs, so call depth is known |
| Routine | an entry and the blocks reached from it inside the routine. Entries: CALL / RST targets, interrupt handlers, dispatch and JP (rr) targets, a JP into another run of code of the same routine (a JP target entered from outside), code two routines run into (`shared`), and `root` (where the replay started) |
| RoutineProfile | read / write / execute ranges as merged intervals (physical, with the Z80 address), ports in and out (16-bit), own and inclusive T-states, entries, frames active, call depth, live-in registers (read before written; a PUSH that saves a register is no use), live-out (written, then read by the caller after the return), registers written and not restored |
| LoopInfo | per back edge target: instances, passes, a trip histogram, induction registers (constant change per pass; a pair moving by 256s shows as its high byte, DJNZ's `B -1`), the stride of every memory operand in the body (constant or not), `delay` (a body with no memory or port access) |
| BaseOffsetPattern | per routine and base (IX, IY, HL): the offsets used (HL: from the HL a walk started at), the bases seen, `step` (the lattice period: the distance most bases repeat at; 0 with one base), reads / writes |
| DataFlow | one block plus one hop: an immediate later used as an address (`LD HL,nn` .. `LD A,(HL)`), a constant compared with a loaded value (`LD A,(nn)` .. `CP n`, with the load's address), a page table (`LD H,n` .. `(HL)`: the table at n * 256), an index (`indexes`: a byte whose value was part of an address another instruction read through (a block copy's read through HL too), loaded or worked on by AND / SUB / a shift / `ADD HL,rr`, a pair whose halves came from two bytes being a pointer, no index: a character code that `LD L,A / LD H,n / LD A,(HL)` turns into its glyph); the origins of BC, DE and HL follow `EXX` into the alternate set and back, so a pointer loaded before an `EXX` and used after the one that restores it is still the immediate's; a pair stored to memory keeps where its bytes came from (up to 65 536 stored bytes; any other write forgets it: a data write, a push, a tool edit), so a pointer copied from a table into a list and loaded from the list is a word pointer of the list and of the table it came from; the block copies are kept as distinct runs (copier, source, destination, length, direction) with a count, at most 32 768 per copier and 131 072 in all, each copier sure of room for its first 1 024 (a back buffer copied a row at a time by two blitters, tens of thousands of runs each, leaves the template and score copiers seen later their runs) |
| BranchCondition | per conditional branch: taken / not taken, the instruction that set the flags, what it looked at (memory address, port, constant), whether that varied |

The same Z80 address in two pages is two instructions and two routines (`PagedRoutinesSeparate`).

A **sweep** is no use of the bytes it passes over (`L1Result::DiscountSweeps`, after the build): a loop that reads
and writes back at least 4 K bytes with one step of ±1 over the same ranges, leaving at least 95 % of the bytes it
alone wrote as they were at the start (a checksum, a protection pass, an identity copy). Both strides are marked
`sweep`; the bytes lose the sweep as reader and writer (and their read / write flags when it was all), so the
detectors see the program's own uses. A decryption over the same span changes the bytes and stays a use.

### Fact sheet

`explain` at an address a routine of L1 runs at answers the routine's sheet, at most 1 KB, with a disassembly excerpt
of at most 24 lines:

Manic Miner's conveyor routine (skoolkid `MVCONVEYOR` at 37125) from a 3600-frame session: its record
`$806F`-`$8072` read, the two pixel rows of the conveyor rotated by one loop of 20 trips:

```text
Routine $9105 [RAM 2] call, 22 instr, 4 blocks
  T 0.2% (incl 0.2%), entered 482x, 486 frames, depth 1-3
  exec $9105-$9126
  reads $806F-$8072, $7828, $7A28; writes $7828-$783B, $7A28-$7A3B
  regs in -; out -
  callers $8769 callx482
  loop $9120 trips 20 x482 DE+1 HL+1 B-1 w$9120+1 w$9121+1
  fields HL+0 step 1, 21 bases $7828..$7A3B
  $9105  ld hl,(#8070)
  $9108  ld e,l
  $9109  ld d,h
  $910A  ld a,(#8072)
  $910D  ld b,a
  $910E  ld a,(#806F)
  $9111  or a
  $9112  jr nz,#9127
  $9114  ld a,(hl)
  $9115  rlc a
  $9117  rlc a
  $9119  inc h
  $911A  inc h
  $911B  ld c,(hl)
  $911C  rrc c
  $911E  rrc c
  $9120  ld (de),a
  $9121  ld (hl),c
  $9122  inc l
  $9123  inc e
  $9124  djnz #9120
  $9126  ret
```

### Cost

Replay plus L1 of a 5-minute 48K recording (Garfield): about 27x real time on an M1 Ultra (11 s), 8 million
instructions a second, 1.2 MB held by the builder, no divergence from the recording
([replay-p2.md](../../inprogress/2026-10-24-analysis-layers/baselines/replay-p2.md)).

### Where P2 differs from design.md

- The analysis instance is always a clone of the machine made from the recording; there is no "pause the live
  machine and replay on it" mode. The live machine keeps running (it is held only while the bundle is captured).
- `build` captures and stops the recording `start record=true` began; a new `start record=true` records afresh.
- The bundle names facts, coverage and call trace, but they stay on the source machine; the replay rebuilds what L1
  needs from the hooks.
- The partial frame after the last whole frame is not replayed; divergence is checked at the checkpoints the
  recording has (frame boundaries).
- NMI entries are not detected (interrupts are seen through the accepted interrupt counter, IM 1 / IM 2 only).
- Routine `entries` count calls, interrupts and dispatches and also tail jumps and falls into it.
- A loop's strides start at its second pass and belong to the innermost loop; a loop the replay ends inside counts its
  passes, not its trips (unless it never finished a run).
- A delay loop is one without memory or port access that writes only its induction registers; a DJNZ counter is named
  by its byte (`B -1`, not `BC -256`).
- A `PUSH` that saves a register is no use of it: it does not make the register live-in.
- `active_frames` is a lower bound: the frame count of the routine's busiest instruction (no per-routine frame set).
- Data intervals of one instruction are capped at 8.
- `analysis.progress` and `analysis.ready` are monitoring state topics (sent on change, rate-limited by `max_hz`),
  not events.
- REST `wait` blocks the request (at most 30 s); MCP `build` waits 20 s by default. `query`, `export` and the detectors came in P3
  (L2 above).

## L2 structure and the draft

The build runs the structural detectors on its L1 right after the replay (`analysis::RunDetectors`,
`core/src/debugger/analyzers/analysis/detectors/`, one file per detector). Each reads L1 (routines, per-byte uses,
block copies, pointer uses, the memory at the start and the end of the replay) and the claims made before it, and adds
its own to the **region store** (`l2model.h`): a claim is a range with a kind, a detector, a confidence (fixed point
0..1000, integer arithmetic only, the same on every compiler), a status (`observed`, `inferred`), its geometry (stride,
count, fields, instances, terminator, generator) and the evidence that made it. Claims that clash are all kept
(`query kind=conflicts`): code, text and unused clash with any other kind, record arrays of two steps with each other;
untouched and the ROM bytes only written clash with nothing (they say nothing of the bytes), text inside data does
not clash; the store is sorted by address, then detector, then the claim's own order, so one recording
gives the same bytes everywhere.

### Detectors, in their order

| Detector | Claims | From |
|----------|--------|------|
| `signatures` | ROM routines (the 48K ROM catalog, `signatures/rom48.cpp`; masked patterns matched with `MemorySearch`, a check at the entry) as code with their names | the start image |
| `code_map` | executed code (observed); code reached from it over a branch never taken, a call never made or a fall-through never seen (inferred, decoded until executed code, an unconditional transfer or a data byte); self-modifying code; data and untouched fallbacks (a ROM byte written and never read is a sink, "written only, in ROM", title `rom-write`: the writes are lost). Entries: L1's, the call targets in inferred code, and a jump target after an unconditional transfer that only a tail jump or a backward branch reaches. Last of all detectors (`FinishUnused`), untouched bytes no claim explains (scanned from `$5B00` up, a run never across a 16 K bank) are Unused when they are a fill of one value (32 bytes or more), and inferred code (title "Code that never ran", its instructions in the code map: code not yet run is code, not unused) when they are code the session did not reach: a stretch between fills (16 bytes or more) that decodes from one of its first four bytes to 8 instructions or more, no undefined ED opcode, and whose JP / CALL / JR / DJNZ targets land, 9 in 10 and 3 at least, on its own instruction starts (2 at least), in the ROM or on executed code, and that no table entry points at (a word from `$4000` up holding its start or the start the decode took, the word 2 or 4 bytes before or after it within `$400` of that start (`kTableNeighbourSpan`): a handler or records the session did not reach; the code claim runs from the start the decode took to its last whole instruction). A stretch an entry of a claimed handler table points into is that handler: decoded from the entry, ending at its first unconditional transfer that no branch or call before it goes past (the last one when each is gone past; or running into executed code), 16 bytes or more and passing the same test, it is inferred code, the entry a routine entry. Before fills and leftovers, bytes only the stack touched (PUSH / CALL / RST / an interrupt, POP / RET, no other access) are the stack, Unused from the lowest byte a push wrote to the highest stack byte (bytes only popped, an SP walk over data such as sprite rows or a list, are no stack alone), stack bytes joined over gaps of up to 8 untouched bytes (`kStackGap`; evidence `stack`), and an untouched run of 32 bytes or more, with 4 distinct values or more (`kMinRomCopyValues`) and no run of one value of 32 bytes or more, byte for byte equal to a range of the ROM in bank 0 (BASIC's user-defined graphics left in RAM: the ROM font's letters A-U, `$3E08`-`$3EAF` on the 48K) is a ROM copy (evidence `rom-copy` naming the ROM address): inferred code ("ROM copy, code") when the whole copy passes the leftover test (a ROM routine the program copied to patch and call later), else Unused, a leftover (the ROM's 8-byte grams indexed once, only when bank 0 is a ROM). An unknown area over stack bytes says they were accessed only by the stack (subject `stack`), not as plain data. Run last, it never blocks a claim another detector infers over untouched bytes | L1 uses, the start image |
| `text` | printed text (printable runs read by a routine on a print path: a font read, a glyph blit (one byte by 8 rows to the pixels, three or more frames on one lattice of 8: the game's own font, named by the font rule only once the text is known) or the ROM print, two calls deep; terminator zero, bit 7, a length byte, a control code the printing routine read next or the count in code); text through its glyphs' index, no print path needed: an instruction that read through an index (L1 `indexes`) taken from bytes no code wrote, at least 8 distinct codes, 95 % printable (bit 7 aside) and 75 % letters or spaces, reads a font of any layout (a proportional font's widths, a pixel column a page), the bytes whose values it took are text (evidence `glyph`), with a terminator of their own and letters for at least half of the run's non-space characters (a tile map's or a tune's codes are no words, nor are blank fillers, digits or BASIC expressions); a routine that read more than 16 K in all (a random number generator walking memory) reads no glyphs and prints nothing; text drawn from a buffer that only block copies wrote (the copied bytes, printable in every source; claimed in the buffer and in each source, evidence `copy`; buffers copied to the screen hold pictures, no text; a run whose first or last reader also reads a font's glyphs or is a glyph blit's read is a picture drawn by the print routine, no text); a printer's argument: an address an immediate load (L1 `immediate_addresses`, `LD rr,nn` pointers) hands to a routine that already prints claimed text is a string from that address up to and including the byte value the printer stops at after its other strings (no printable character; zero for zero-terminated ones), over bytes the printer or its callees read, its first byte, its terminator and at least half of its bytes read by an instruction that read the printer's other strings (a font or a table the printer looks up through the same routines is read elsewhere: no text), with its control codes (shown `{XX}`) and the bytes code fills before each print (fields `filled`, still text); none at another claim, at code, at a byte the printer did not read or past 255 bytes, nor without a control code or the shape of a word (a score's digits) (evidence `argument`); source remnants (untouched tokenized assembler source) as `unused` with the decoded lines | L1 readers, call graph, immediate addresses |
| `records` (save areas, `saveareas.cpp`) | save areas, as buffers: a block copy X to Y that another instruction copies back Y to X with the same length (the strips under a sprite saved before it is drawn, then put back), restored twice or more; the slots of one saving and one restoring instruction packed back to back (a moving pointer) or used again are one area (in one 16 K bank, not overlapping X, no other claim on it), titled "Save area of X-Y, N bytes: copied here by A and back by B" (X-Y the saved bytes, A the saving copy, B the restoring one), evidence `save` and `restore` (the counts), confidence 700..950 by the restores. A saved byte is written and read only by block copies: no byte of the area was written by anything but a block instruction or accessed through `(nn)` or a register pair, and the first and the last reader of every byte (where it has one) is a copy (`LDI`, `LDD`, `LDIR`, `LDDR`); an area other code wrote (the background drawn over between the save and the restore) or read (a score drawn and compared, a back buffer drawn from) is the data saved, not a save area, so of a copy going both ways only the side the copies alone touched is claimed (a `CPI` / `OUTI` read between the first and the last reader is not seen). Before the init tables: the slots written least look like a table one routine built | L1 block copies |
| `init_tables` | tables one routine built and others read (up to 7 bytes it wrote and nothing read between entries of 4 bytes or more are padding inside the table), and tables as loaded (a page table read as `LD H,n / LD L,A / LD A,(HL)`, a run read through a pointer), checked against the generators (screen rows, `x*n`, shifts, sine shape, bit reverse) | L1 writers, data flow |
| `pointer_tables` | word tables whose words the code used as addresses (`LD E,(HL) / INC HL / LD D,(HL)`, `LD A,(HL) / INC HL / LD H,(HL) / LD L,A`, then an access, `JP (rr)` or `PUSH` + `RET`; a `POP` from a table SP walks, `LD SP,list / POP HL`: a slot no `PUSH`, `CALL` or interrupt wrote holds memory once an `LD SP` (nn, HL, IX, IY, (nn)) in the replay began the walk, unless it lies at or above the stack pointer the replay began with while the walk began at or below it (frames pushed before the recording); a word only POPs took is no pointer when the stack wrote its bytes in the replay, nor is one a load read from slots both pushed and popped (a return address read through HL); a buffer a PUSH only cleared keeps its pointers); handler tables (words jumped to) grow over the neighbouring words that point at code, their targets become entries; they also grow over words whose value lies inside the hull of the targets jumped to through the same dispatch (`JP (rr)`) and whose target is the start of an executed instruction or a byte nothing touched (not an operand, not data), up to 64 words on a side or between two entries, stopping at a word outside it, at another claim or at code, and two used entries of one dispatch further apart than 8 bytes are one table when every word between them passes that test (a 2-D table the session took only in part) | L1 word pointers |
| `records` | record arrays from a base + offset pattern on one lattice (`(IX+d)`, `(IY+d)`, an `(HL)` walk): size the step (L1's: the bases' period, the distance most bases repeat at; an `(HL)` walk that restarts inside its records folds onto the record starts when it has at most 4 restart places, each at two records or more, filling at most half of their lattice's slots, the records back to back; else the most common gap between bases, all on its lattice), count the bases (more than 16 records need a base in one record of four at least), a terminator test ends it (in an `(HL)` walk the last base as the code held it, a restart's place when the walk tested there; offsets past the tested byte unread); two patterns of one step whose starts lie less than a step apart, the later one's accesses inside the earlier one's records (one routine reads each record from its start, another from a byte on), are one array with the offsets shifted, no record past its end; records gathered by short copies: one copy instruction moving a few bytes at a time (copies upward, all of one length L of 2 or more) from records S apart into 4 slots or more (`kMinSlots`) of a record array D apart (D at least L) is S-byte records with the slots' fields at the copied bytes, one claim a block of N records (N the slots; a copy's slot j names its record, start = src - j x S), observed, and the blocks a pointer table names on the copied blocks' lattice (N x S) inferred while they hold no code and no other claim; buffers (block copy destinations the code used) with the copy sources as instances; a buffer with text gets more sources on the lattice of the copied ones (the step: their smallest distance) between, below and above them in one 16 K bank, while a slot holds no code, no other claim and printable text at the buffer's text offsets (inferred, evidence `lattice`; the text is claimed there too); record templates: one copier filling records of an array from fewer blocks than the records it filled, L bytes (4 or more) each at one offset of a record, the blocks on one lattice of L outside the array, written by nothing but block copies (a working copy the code updates is no template): a record array of L-byte templates from the first copied to the last, the target's fields; records read through an index: bytes no other detector claimed, each read by one instruction that L1 saw index a table, the readers repeating every S bytes (the smallest S of 2..16 that gives two readers or more a record, bytes no one read allowed between), 4 records or more: a record array (evidence `indexed`), for tables a routine reads at `base + k x S` while its `(HL)` pattern mixes other walks; arrays a fill completes: an array of a known stride S (an index of one selector, its base the `LD rr,nn` the access read through first, S the gcd of each access's span, the fill's distance from the base and its length; or a record claim) and one bounded fill of a constant (a `LD (HL),n` / `LD (IX+d),n` loop over one span, or an `LDIR` / `LDDR` one byte behind itself; 2 bytes up to 4 096) that starts on its lattice, is a whole number of strides long and overlaps or touches the rows seen: one array from the base over both (a stride of 2..64, at most 256 records, in one 16 K bank, no code), the rows no access reached inferred with the same fields (an access through the index is a field at its offset, a block copy its length; evidence `fill`); records of one type walked by one routine: two or more immediates handed in one register pair to one access that walks each a byte at a time over the same extent (2..32 bytes) to one constant compare, the constant at the walk's far end and nowhere else in each, not over text: one record each, the sentinel a `terminator` field, the others its instances (evidence `walk`); gathered blocks, templates and arrays a fill completes are not claimed over code, text, unused bytes or a record array of another stride | L1 patterns, block copies, L1 indexes, loop strides, pointers, constant compares |
| `variables` | bytes and words addressed directly that nothing else explains, with a role (counter, flag, pointer, word, value); then strided variables (four or more one-byte variables a constant step apart: an array of records) and groups (adjacent variables that share a routine, routines touching more than an eighth of the surroundings aside: one record) | L1 uses, profiles |
| `graphics` | fonts, sprites and tiles drawn by blit loops (below): width, height, frames, the step from frame to frame, an interleaved mask, the bytes before each frame (a tile's attribute); a font when the glyphs drawn are the characters of the printed text (the codes drawn, from the first to the last: the rest of a 96-character set is a guess the title names; the ROM's set at `$3D00` is 96; a slot in between whose bytes some code read and no drawing code ever put on the screen is left out, the claim split around it: other data kept in an unused code's place, such as a string in the slots of characters no text prints; three or more codes that are not one contiguous run: drawn codes 0-3 are user graphics; slots right next to a RAM font that it did not take in (characters drawn too seldom to join it, or never drawn) join it, up to 8 on each side within the set, when no code but the font's own glyph readers read them, nothing read them a word or a block at a time, no code wrote them, the stack did not use them and no other claim holds them; not when the walk around each of its blits read a map and no text: tiles drawn by the print routine); frames in RAM drawn by the ROM's character loop (`PR_ALL`, `$0B7F`) are a font with no text: the 21 user-defined graphics at (UDG), the 96 characters at (CHARS)+256, or the frames drawn; the display a blit writes includes back buffers copied by short rows (8 bytes or more a copy to the screen when the copier moved 512 bytes in all); copied to the buffers of the records detector (observed where the replay read the copy, inferred elsewhere); tiles block-copied into a drawn back buffer (a copy per tile, LDI chains or LDIR, by one copier from sources on one lattice base + L x tile, L 4..32 bytes the common divisor of its copy lengths and at least 4 copies of exactly L bytes from distinct sources, 4 tiles or more, never rewritten), when the screen shows the copied bytes one under another (in the buffer, or in the tiles when the value flow followed the copy): one byte wide, L lines, bottom up when the line below is the previous byte, grouped into sets (up to 8 never-copied tiles in a row, bytes no code touched, join two copied neighbours; a set holds no more never-copied tiles than copied ones), each set of 4 copied tiles or more one claim from its first tile copied to its last; the frames inside such a set are its tiles, no sprites; an object whose frames are each one value (a fully transparent strip: mask all `$FF` over graphic all `$00`) is no picture alone, but one drawn by a blit of a claimed neighbour of its shape, on that neighbour's lattice right before or after it (no buffer edge or 16 K page between), joins that neighbour's claim (the empty strip of a sprite frame that a pointer naming it alone split off); frames stored in columns that the drawing showed in varying column groups (strips clipped at a window's edges) are re-cut on the frames a pointer table names: three or more of its targets (else of the pointer words that point into drawn objects) a constant stride F apart, every object over those blocks inside them, the ones with a picture of one height, mask and line order on the lattice of their column (C bytes, mask included), covering three quarters of the blocks or more, and a pass that drew F / C columns side by side in them (blocks of several frames each fail here) make one sprite of F / C columns, F bytes a frame, as many frames as targets, the last block F bytes long, its transparent strips included (evidence `frame-lattice`) | L1 loop strides, block copies, text claims |
| `level_maps` | maps the loop around a tile blit walked one byte a cell: 32 cells a row when the map is (or is copied to) attributes or its tiles go to the pixels, else the walk's trip count; maps side by side: one walk of the map loop reads several rows, every walk began on that lattice and the tile writes of the run cover less than two walks' worth of tiles (each map drawn over one place in turn, unlike the parts of one map drawn to different places), each walk's bytes are a map; the map of a set of copied tiles (`graphics`): the bytes whose values were the index of a read inside the set (L1 `indexes`, block reads too), runs of them in one 16 K bank (a run ends at the boundary) joined over gaps of at most 128 bytes, no byte of them read, written or run, in scope, under no other claim (a buffer aside) and each holding a tile number no larger than the largest seen; no cell under code, text or an unused claim, 16 cells or more (`kMinCells`); as wide as the copying loop's trips when the run is a multiple of them, else one row (a pool of runs read from varying starts) | L1 loops, indexes |
| `screens` | pictures and back buffers block-copied to the screen (or to a buffer copied there): pixels 256 wide in display file order, attributes 32 cells a row; a buffer copied a row at a time (one copier, sources a row or less apart, copies of 256 bytes at most) is one claim of rows of the most frequent source step; a back buffer put on the screen with plain loads and stores (an unrolled column blit, no block copy): 2 K or more outside the display file read by routines that write the screen's pixels and rewritten again and again (4 writes or more, at least one for every 64 reads; a sprite's, font's or map's source is written never or once); not a map unpacked again for each room: most of its rewritten bytes are indexes (L1 `indexes`) and at most half reach the screen (L1 `drawn`, or block-copied from a byte drawn); one claim a 16 K page when the buffer crosses a page boundary, gaps of 32 unread bytes at most, layout `drawn` | L1 block copies, routine profiles, byte counts |
| `rng` | the state of a random number generator: a byte or word one short routine (64 instructions at most) reads and writes with three or more values, with `LD A,R` or an XOR and a rotate; the routine is `RANDOM` | L1 uses, routines |
| `unpackers` | packed data: a routine that writes at least 32 bytes (at least 5/4 of what it reads, read once each) and copies back references from its own output, whose output is then executed or read; the routine is `UNPACK`, the output `UNPACKED` | L1 uses, block copies |
| `music` | player code by signature (Vortex Tracker II PT3 player r.7: `VTII_INIT`, `VTII_PLAY`, the module as `VTII_MODULE` up to the last byte the player read) and the read-only data an AY writer (`OUT ($FFFD)` / `($BFFD)`) and its callees read (for a register output routine that read nothing itself: its callers and the code that wrote the register copy it sent, and the callers of those that read nothing either: a helper storing one register); not through a callee that writes the display (a player does not draw: an interrupt handler or a main loop that also plays reaches the printing and the sprites) | signatures, L1 ports, uses |

A blit loop: a loop whose writes go to the display set (the screen and the buffers copied to it) one pixel row a pass
(not ±1: a horizontal copy is no blit) and whose reads of one source stream (one base register, one constant stride
of 1..16) load A or an ALU operand from outside the display set (a stream that loads an address register, or reads
a table another detector claimed, is no graphics). Height = the loop's dominant trip count; bytes a row = the source
stride (half of it with a mask: twice as many reads as display writes, with an AND); the frames are where the loop's
instances began reading (`Stride::starts`), grouped by shape and laid on one lattice (the first gap up to one frame
past the frame size sets the step; frames drawn between two seen ones are filled in, inferred).

Drawn frames: the pictures come from the value flow (`l1valueflow.h`), with or without a blit loop (unrolled LDI
chains, stack copies, back buffers). Every byte written to the screen's pixels names the memory byte its value came
from (a copy keeps its source; a copied byte whose value goes to more than two places before it is written again is a
table, the source itself; a byte that came in as an AND's operand is a mask, not the picture). A byte of a back buffer
keeps the mask merged into it as it was drawn (an AND's operand, or the next source when the value merged the byte it
overwrote: `LD A,(mask) / AND (dest) / OR (graphic)`), and the copy that puts it on the screen draws with that mask:
a sprite masked into a buffer is a masked sprite on the screen. The screen writes form a
drawing pass until a screen byte is written again (a shifted sprite's carry into the next column aside) or after two
screens' worth of writes; not at a frame's end. In a pass, consecutive pixel lines of one byte column whose sources
lie a constant step apart are a column piece; pieces of neighbouring columns join when one model, base + line x row
step + column x column step, holds for every byte (two pieces with one line in common set no column step: any two
bytes lie some distance apart, a byte looked up in a mirror table next to a sprite's column; a step the group already
holds they may follow): a picture drawn as a whole (`drawn_frames`: base, width, height,
row and column step, the mask's offset, the passes that drew it). Steps are Z80 address steps: a set stored a pixel
row a page on runs past `$C000` into the next bank.

The detector cuts the frames into pictures (`FramePieces`). First it stitches a frame a pass's end cut in two (a
screen byte rewritten while it drew): the lower part's source goes on from the upper's last line, both were drawn as
often, and they were last seen one under the other. A frame whose lines go up through memory (stored bottom up: the
line under a line comes from lower addresses) is taken from its lowest address with the step turned round; its
picture is marked bottom up (geometry `bottom_up`; the gallery and the skool picture flip it). Then each frame's columns (a column over the bytes of a column
left of it in the same frame is a shifted sprite's spill: the frame ends before it) merge, per row step and residue,
while they share bytes (a sprite drawn clipped, a tile drawn from a later line); a run is cut again where more draws
began or ended than ran through (tiles stacked on a map) and where a blit loop began reading a frame. Two such segments
join left to right only when every frame drew them side by side and neither ever had another neighbour (tiles of a map,
a sprite beside a wall: no join). The layout: column step 1 (2 with the mask between) and the row step its pitch, in
rows; row step 1 (2) and the columns back to back, in columns; one column alone, one byte wide (a set a pixel row a
page on: pitch 256 or 512, a byte from frame to frame). Any other column step is the glyphs of one text printed the
same way every time: one column each. A frame drawn whole, its rows back to back (plain, or a mask byte before each
graphic byte), is a picture too, the tallest one from each base (a hero drawn clipped at every height cuts his
columns into many segments). A picture most of whose bytes the replay never read (by any data read: a sprite drawn by
`POP` reads its bytes off the stack) is none: the provenance lost the value on its way. Memory counters reject buffers: a picture most of whose bytes a block copy wrote,
or which were written at least once for every four draws (a cavern's copy, a line composed for each draw), is none.
Frames of one shape then form sets: one stride (holes of up to 8 frames between frames of an interleaved set, never
drawn in the run, are filled in), footprints never overlapping. An object whose frames are all one value in every byte
(a back buffer's blank) is no picture. 8 x 8 frames on one lattice of glyphs (8 bytes apart, or one byte with a pitch)
are a font: of the text's characters at base + step x code, or of the game's own codes when eight or more different
ones are drawn, not picked by a map, and the routine writing them to the screen reads them itself (printed straight
to the screen; tiles composed in a back buffer and copied to the screen are sprites). An L1 without drawn frames falls
back to the per-byte votes of the steps right and below (`DrawStep`). Glyphs of the ROM's set (`$3D00`, codes 32..127)
printed by the game's own loop (every writer in RAM) are a font of all 96 characters: objects on its lattice join
whatever their gaps (a pointer into the set splits its glyphs; a step of 16 is two glyphs, no prefix). A frame
whose bytes lie in a 256-byte page that follows an init table generator (`MatchGenerator`: a mirror table read by
the bytes of a sprite drawn flipped) is no picture. A picture more than half of whose bytes are claimed as text
(a print loop read them as character codes) is none: a blit that once copied a buffer column filled from strings drew
them as pixels. Last, a pointer table of at least four entries bounds blocks from one target to the next: a block the
recording never touched (every byte untouched) takes the sprite claims of a drawn block of the same size (claims that
start at its first byte and cover at least three quarters of it), shifted, as inferred (`pointer-block` evidence):
a frame the run never showed still has the layout of its siblings.

Sprite banks (Dizzy's): records of a header that gives the size, then the rows, the next record right after. The
seeds are the frames drawn whole (rows back to back, plain or with a mask byte before each graphic byte: the drawing
passes' frames and the pictures'). A header format is 2..4 bytes before the rows that give the width (in bytes, times
1, 2 or 8) and the height, or the height alone and one width for every record (the hero's frames: the second byte a
flag); eight or more seeds agreeing make it a candidate. The bank's format is the candidate whose chains (from a
seed's record the records after it while their headers give a size, over no executed code) link the most seeds to
another seed's record, then the one most seeds agree with, the shortest header first; a height-alone header needs a
link. Up to four banks, each from the seeds outside the earlier ones (scenery plain in one bank, the hero masked in
another). From the records drawn the chains run on to the end of the bank; a record before the first one drawn is
reached through a pointer whose chain lands on a known record: a word in a table of four or more such words (a word
apart or two: a null entry between), or the operand of an executed `LD rr,nn` whose chain crosses four records at
most, to a fixed point. Runs of records of one size in one 16 K bank are claimed together (observed when one was drawn,
else inferred; stride the record, prefix the header): a font when they are glyphs (one or two plain bytes wide, 5..16
lines) and eight or more of them were printed side by side (two records the columns of one drawn frame: letters of a
word), and so is a run of glyphs linked to a font run twice or more (its own codes past the letters); sprites
otherwise. The frames inside a bank are its, no claims of their own.

At the end each buffer gets its field list (`FinishBufferFields`): one field per claim inside it, a group followed by
its variables, the spans between as `unclaimed` (split where a page the code named by its high byte starts).

### Export

`analysis export <format>` writes the draft from the store (`l2export.h`); the ctl and the skool share one plan
(entries, sub-blocks, labels, `@org` points), where one owner wins each byte: executed code, text, unused, records,
tables, init tables, media, inferred code, terminators, variables, other data, then the higher confidence; buffers
are containers whose owners inside become sub-blocks. Each source of a buffer (a copy source the replay saw or a lattice one) is an entry of its own,
`source_XXXX`, titled "Source N of the buffer at $XXXX" and its text, described as seen in the replay or inferred.
A return address built from two byte immediates (a `dispatch` edge) gets them as `label/256` and `label%256`.
Entry titles name the kind and the size, among them "Back buffer, N bytes" (a screen claim of layout `drawn`) and
"Written only, in ROM (the writes are lost), N bytes" (the code map's `rom-write` data). A code entry that ends
inside an instruction (the next entry claims its tail) writes only its own bytes, as `DEFB`, with the whole
instruction in the comment and "its last N bytes in the next entry".

| Format | Content |
|--------|---------|
| `ctl` | SkoolKit control file for `sna2skool.py -c`: one directive per entry, sub-blocks, labels, `i` after each range |
| `skool` | a skool draft: comments state replay facts only (users, copies, loops, fields, confidence); `@label` on every referenced address (skool2asm then puts it into the operands), `@isub` where an operand points inside an instruction (`label+1`) or names a page (`label/256`), `@keep` on a constant equal to an address, `ALIGN 256` before a page-aligned table and the ORG of a range start or the fixed tail as `@isub=+` on the instruction before (an instruction inserted at an entry start breaks `skool2asm -c`), `#R$xxxx` for entry addresses in comments, DEFB lines of `width` bytes split at field starts |
| `fields` | JSON: every record array and buffer with base, stride, count, instances and fields (offset, size, name, values) |
| `geometry` | JSON: the graphics regions (fonts, sprites, tiles, screens, level maps) with start, exclusive end, kind, width, height, frames, stride, mask, prefix, pitch, layout, `bottom_up` (stored bottom up: the line under a line at the lower address), detector, confidence |
| `layout` | zx-reaper `re/layout.mk` lines: `REGION_START` (the start of the range with the most code: it moves; after a page-aligned table that comes first, which has no line before it for its `ALIGN 256` and stays), `SHIFT_END` (the fixed tail: after the last unused block of at least `$101` bytes below the first data byte found by index arithmetic, which the relocation cannot follow; the moved code grows into the block; `$200` bytes when an `ALIGN 256` is in the moved part, which pads the `$101` shift to `$200`, and only a block below that data: else the tail stays after the block of `$101`) |
| `symbols` | the entry labels through the unreal-asm symbol codec (`skoolkit-ctl` by default) |
| `map` | one line per claim: range, kind, detector, confidence, status, title |

A graphics entry's description starts with a SkoolKit image macro inside `#UDGTABLE { ... } TABLE#` (skool2asm
drops the table: the assembly does not change; skool2html draws it): one `#UDGARRAY` a frame (at most 16; the mask
taken as the byte before each graphic byte, a tile's attribute from its prefix byte), `#FONT` for a font (one stored a pixel row a page on: `#UDGARRAY` a frame), `#SCR` for
pixels in display file order. A picture stored bottom up lists its UDG rows from the last in memory and flips each UDG
(`#UDGARRAY` with `,0,2` after the step: flip top to bottom). Addresses are decimal (the export turns `$nnnn` in comments into `#R` references).

### The gallery

`analysis gallery` shows what the media detectors found (`l2gallery.h`). Without an address it lists the graphics
regions with their geometry (the shape as `WxH[xframes] [mask] [+prefix] [pitch N] [bottom-up]`); with an address (or a label) it draws the region starting there (else the first covering
it) from the memory at the end of the replay (the start's when the page was not mapped then) and answers a PNG:

| Kind | Drawn as |
|------|----------|
| sprite, tile, font | the frames in a grid (8 a row, 16 for a font) with a 1-pixel grey gap; black ink on white paper, a tile's attribute byte colours its frame, a mask's transparent pixels (mask bit set, no ink) light grey; a frame stored bottom up is drawn flipped (its last line in memory on top) |
| screen (pixels) | 256 pixels wide, the rows in display file order, black on white |
| screen (attributes), level map | each byte an 8x8 cell: its paper colour with a 4x4 ink square in the middle |

`scale` (1..8, default 2) zooms by whole pixels. The same claims and memory give the same PNG bytes everywhere
(integer drawing, lodepng). The answer: `region` (the claim as in `query`), `width`, `height`, `frames`, `scale`,
`bytes`, `mime_type`, and `png` (base64) or, with `path`, the file. The MCP tool sends the PNG as an image content
block (the model sees the picture; `structuredContent` keeps the rest).

### Manic Miner gate (P3)

`tools/verification/analysis/mm_session.py` records the four zx-reaper input scripts of run B (27536 frames) through MCP,
builds and exports; `reaper_gate.py` puts the draft into a fresh zx-reaper project with no hand fixes and scores it
against skoolkid's mm.skool. Result 2026-10-26: byte categories 99.98 %, code entries 31 of 33, all five record field
lists complete, `make` identical, `make test` and both shift tests (+`$100`, +`$101`) pass
([score-p3.md](../../inprogress/2026-10-24-analysis-layers/baselines/score-p3.md)).

### Manic Miner gate (P4)

The same session and gate with the media detectors: all 106 reference graphics regions get the right geometry (width,
height, frames; target 96), and the P3 numbers stay (categories 99.98 %, entries 31 of 33, records 5 of 5, `make`, `make
test` and both shift tests pass). The draft grows from 103 to 303 entries
([score-p4.md](../../inprogress/2026-10-24-analysis-layers/baselines/score-p4.md)).

### Manic Miner (P5)

The same session with `mm_session.py --l3` (findings, review, a coverage run before the exports): 619 findings, a
review queue of 108 open items (7 unnamed hot routines, 40 low-confidence claims, 61 unknown areas, no conflicts, no
candidate bugs), coverage over 51 one-way branches: 19 tried in 38 attempts, 17 flipped, 77 instructions the session
never ran, 5.4 s on 4 workers. The gate numbers of P4 stay (categories 99.98 %, entries 31 of 33, records 5 of 5,
geometry 106 of 106, `make`, `make test`, both shift tests); the coverage notes are comments, the build is unchanged
([score-p5.md](../../inprogress/2026-10-24-analysis-layers/baselines/score-p5.md)).

### Where P3 differs from design.md

- Pointer / handler tables run before records (design: after): a table whose words the code used as addresses is a
  table even where its walk also fits an array of 2-byte records; a record walk inside a table is not claimed.
- Strided variables and variable groups are record claims of the variables detector that the ctl / skool do not own
  (their variables are written one by one); they appear in the fields JSON and in the buffer field lists.
- The skool's `ALIGN 256` and the ORG of a range start are `@isub=+` on the instruction before, not `@isub=>` on the
  entry (skool2asm `-c` fails on an inserted first instruction); the ORG is in `#` hex (skool2asm turns a `$` address
  in an inserted instruction into a label). The first entry keeps a plain `@org`.
- The export disassembles with the debugger's labels off: the draft names its own entries.
- zx-reaper needed three fixes for the gate (branch `unreal-ng-fixes`): `zxq asm` moves only the ORGs in
  `REGION_START..SHIFT_END-1` and reads `#` hex ORGs; the shifted build saves `REGION_START..REGION_END`; the shift test
  finds the entry through the shifted build's symbols (an ALIGN moves code by more than the shift).
- No review queue or findings yet (P5); the gallery and the media detectors came in P4 (the next sections).

### Where P4 differs from design.md

- Media are found from blit loops (one source stream, one pixel row a pass), not from the screen writes back to a
  source: the loop's stride, trip count and instance starts give the geometry without a pixel model.
- A tile's attribute byte is the frame's prefix and the region starts there (Manic Miner's portals: the reference
  starts one byte later at the graphic).
- The image macros assume the mask before each graphic byte; horizontal blits (±1 writes a pass) are not graphics.
- The music detector has one player signature (Vortex Tracker II PT3 r.7) and no beeper signature; RNG and unpackers
  are mechanism rules proven on fixtures only.
- The gallery draws from the memory at the end of the replay, in fixed colours (no per-frame attributes).

## L3 review

L3 turns the L2 claims into a list of decisions. It lives in core
(`core/src/debugger/analyzers/analysis/l3*.{h,cpp}`) and is reached through four `analysis` actions.

```mermaid
flowchart LR
    L2["L2 regions<br/>+ L1 routines"] --> F["findings register<br/>(F1.. fixed order)"]
    B["candidate bug rules"] --> F
    F --> Q["review queue<br/>(cap 40 + summary)"]
    Q -->|review next| S["fact sheet <= 1 KB"]
    S -->|review resolve| D["decision<br/>(kept by key)"]
    D --> X["draft export:<br/>labels, titles, comments"]
    E["experiment runner<br/>(muted clones)"] -->|observed / refuted| F
    C["directed coverage"] --> E
    C -->|flips| F
    C -->|needs poke / key| X
```

### Findings register

`l3findings.h`. One finding per L2 claim (in the region store's order), then the conflicts between two claims, the
candidate bugs, the unnamed hot routines, the unknown areas and the entry candidates, then what was added since the
build (notes, coverage flips, experiments). Ids are `F1`, `F2`, ... in that order, so the same build gives the same
ids. Each finding has a kind (`claim`, `conflict`, `bug`, `routine`, `unknown`, `coverage`, `note`, `experiment`,
`entry`), a status
(`observed`: seen in the replay or an experiment; `inferred`: from a rule or the code; `confirmed`; `refuted`), a
range, a one-sentence claim, its evidence and its references. The register exports as zx-reaper's `re/findings.md`
table (`format=markdown`) and as JSON lines.

A decision is stored under the finding's key (kind, range, subject, source), not its id: a rebuild keeps the decisions
but may give the findings other ids.

### Review queue

`l3review.h`. Only the findings that need a decision, in this order:

| Priority | Reason | Rule |
| ---: | --- | --- |
| 0 | `bug` | every candidate bug |
| 1 | `conflict` | two specific claims (neither a fallback) overlap, confidences within 300 of each other; not code and a claim laid over it later when every byte of the overlap that ran is `overlaid` (checked in the claims' own physical page, not through the start's paging) (both held, one after the other: the `code-overwritten` bug reports it) |
| 2 | `unnamed-hot` | a routine at `$4000` or above with at least 1 % of the replayed T-states (inclusive) or one entry a frame, and no name |
| 3 | `low-confidence` | a specific claim below 700 |
| 4 | `unknown` | more than 16 bytes (in one 16 K bank) with only fallback claims |
| 5 | `entry` | an entry candidate of the code map: a jump target that may start a routine of its own ([entry candidates](#entry-candidates)) |
| 6 | `name` | a naming batch: up to 10 draft labels named after their address ([naming batches](#naming-batches)) |

A **fallback** claim (`IsFallbackClaim`, `l3findings.cpp`) is an `untouched` one, or a code map claim of any kind
but code and unused (its data, the `rom-write` sink): it says only that no detector explained the bytes. The code
map's Unused (fills, never-run code, the stack, ROM copies) counts as specific. An `unknown` finding names what
accessed its bytes: subject `data` with "N bytes accessed as plain data" (a read, a write or a fetch; a byte only
self-modified, `kSmc` alone, is not), subject `stack` with "N bytes accessed only by the stack" (PUSH / CALL / RST /
an interrupt, POP / RET), else subject `untouched` ("nothing accessed it in the session"); both counts appear when
both hold.

In each priority by address. A decided finding (a verdict, label, title, comment or kind) leaves the queue. At most
40 items (`limit`) from `offset` (0); the rest is one summary line by reason. `reason` shows one reason only (the counts
by reason stay those of the whole queue). `review next` gives the next open item and its fact sheet (at most 1 KB: the
finding, its evidence, 32 bytes (as text too when most print), a 4-line disassembly or the routine's L1 fact sheet, the
resolve line; code the replay never ran is decoded from the start image and marked `not executed`). `review resolve`
takes `verdict` (`ok`: confirmed, `wrong`: refuted, `skip`: out of the queue), `label` (an identifier, unique), `title`,
`comment`, `kind` (what the draft makes of the finding's range: `code`, `data`, `text`, `font`, `sprite`, `tile`,
`screen`, `variable`, `pointer_table`, `handler_table`, `rng`, `music`, `packed`, `level_map`, `unused`), and optionally
an `experiment` (a spec as for `analysis experiment`) whose result is recorded on the finding:

```text
analysis review op=resolve id=F12 experiment='{"poke": {"$8100": 5}, "frames": 50, "watch": [{"pc": "$8130", "as": "rare"}], "expect": {"rare": "reached"}}'
```

The draft export (`export ctl` / `skool`) puts the label and title on the entry starting at the finding and the comment
first in its description; a label inside an entry replaces the draft's point label there (an `@label` at that
instruction or data line; a comment line only where no label can go: inside an instruction). A `kind` makes the range
one entry of that kind (code is decoded from the start image), the claims under it leave the `fields` and `geometry`
files. An entry candidate resolved `ok` splits the code entry there (a routine of its own, `sub_XXXX` until named).

Rows 1-5 were tuned on the Manic Miner session ([Manic Miner (P5)](#manic-miner-p5)) and are frozen; JSW and a 128K
game are the hold-outs. Rows 6 and 7 come after them, so the first items of the queue are what they were; `reason` and
`offset` reach them.

### Entry candidates

The code map (`detectors/codemap.cpp`) takes as routine entries L1's routines, the targets of calls in inferred code,
jump targets after an unconditional transfer that only a tail jump or a backward branch reaches, and conditional tail
calls: the target T of a conditional JP whose code never comes back (no RET / RETI / RETN / JP (rr) up to the next
entry, no jump back below T, every exit a known entry, no branch from outside into it but at T), when the instruction
before T is an unconditional JP to a known entry and that JP is the only way into T. Two shapes look like a routine
start but are no proof of one; they become `entry` findings:

| Rule | Shape |
| --- | --- |
| `tail` | the closed code above reached from two or more sites, or after something else than a tail jump (a RET) |
| `prologue` | the straight code (no branch in it, none into it but at its start) that runs into a known entry and is jumped to from two or more sites |

`testdata/analysis/fixtures/tail-entry.asm` has a positive, two negatives (code that returns, code that jumps back) and
both candidates; the test mutates the tail jump into a RET and the entry becomes a candidate.

### Naming batches

`l3naming.h`. The draft names what L2 could not name after its kind and address (`sub_9A10`, `var_9000`, `L9A20`). The
subjects are those labels, the points inside entries (loop labels only JR / DJNZ reach too) and plain data the code
uses, except untouched and unused entries, code entries no instruction refers to that L2 did not take for routine
entries (the continuation of a routine after a status change), and graphics inside the copy source of a buffer that
no instruction refers to. They
are grouped by entry, then packed in address order into batches of up to 10 subjects of one class (code or data,
never mixed) and a sheet of at most 2 KB; at most 48 batches (over that, the batches naming routine entries, then
data entries and variables, then points inside code are kept first). The batches come from
the draft without the review's notes, so a build gives the same ids `N1`, `N2`, ... on every compiler. A subject's facts: for code its callers,
callees, the data it uses, its entries and a 4-instruction head; for data its reads, writes, the values written, its
users and its first 8 bytes.

```text
analysis review op=resolve id=N3 names='{"$9000": "PlayerY", "$9A10": {"label": "MovePlayer", "title": "Move the player"}}'
```

`names` is an object by address or an array `[{"at": "$9000", "label": ..., "title": ...}]` (a JSON object on REST,
MCP and Python). A label is an identifier, unique among the draft's labels and the review's; the subjects left out
are skipped; `verdict=skip` skips them all. A batch leaves the queue when each subject is named or skipped. Names go
into the draft export like a resolve's label and title.

### Experiment runner

`l3experiment.h`, on `analysisinstance.h`. A spec changes the machine and checks a predicate:

```json
{"id": "mode5", "finding": "F12", "from": "start",
 "poke": {"$8100": 5}, "regs": {"a": 1}, "input": [{"frame": 0, "key": "q"}, {"frame": 10, "key": "q", "up": true}],
 "frames": 50,
 "watch": [{"pc": "$8130", "as": "rare"}, {"write": "$8101", "as": "w"}],
 "expect": {"rare": "reached", "w": ">=1", "mem:$8101": "$AA", "screen": "unchanged", "new_code": ">0"}}
```

- One **base** analysis instance holds the recording (`TraceBundle`, kept per build) and is seeked to each start point
  (`start`: the first keyframe, `end`, `frame:N`). Every experiment gets the base's state copied into an analysis
  instance of its own (`MachineStateTransfer`, the clone path) and runs there; the source instance is not touched
  (unless a branch is asked for, below).
- The experiment's machine gets the recording's floppies and tape. The base replays disk and tape reads from the
  port journal and needs no media, but a free machine reads its drives itself: with empty drives the first read after
  the fork (TR-DOS waiting for a DRQ that never comes) leaves the recorded path. `TraceBundle::media` carries, per slot
  (`fdd.a`..`fdd.d`, `tape`), an in-memory copy of the source's medium as at `Capture`
  (`MachineStateTransfer::CopyMovingMedium`), or an image file a caller adds to a bundle built from a session file
  (`TraceBundle::AddMediumFile("fdd.a", "game.trd")`, opened in session access: the file is never written). The base
  inserts them before the session loads, so a seek finds the recording's medium (an untouched copy keeps its file's
  identity: no `media_version_differs` issue), and `MachineStateTransfer` copies them into every experiment's machine.
- Every analysis instance runs with the fast loaders off (`fastdisk`, `fasttape`, `turbotape`). A recording never
  has them (`FeatureManager::ttdLocksFastLoader`: fast disk compresses the WD1793's timing, fast and turbo tape trap
  the ROM loader), but a free machine has no TTD to force them off: with fast disk on, a start inside a disk command
  ended it at the compressed timing, and the first seek after the fork stepped the head about four times faster
  than the recording did; the run left the recorded path even with the disk in place.
- Known limit: the copy is the medium as at `Capture`, the guest's writes made during the recording included; the
  media manager's undo log does not travel with it. A disk the program wrote while recording is therefore another
  medium for the base (its identity is the copy's): a seek reports `media_version_differs` and keeps it, the replay
  stays bit-exact (the journal feeds the reads), but a fork made before a write reads the written sectors.
- A pool of workers (`parallel`, default min(4, cores / 4), at most 8) runs the experiments; two never share a
  machine. Every analysis instance is muted, sound off, logging off.
- Pokes and registers go in once the state is copied; input events (keys, Kempston directions, release all) at their
  frame; watches count executions (pc), writes and reads. Checks: a watch reached / not reached / a count; a byte's
  value or change; the screen changed; instructions L1 never saw run. Counts and bytes take a value alone (equal) or
  `==`, `!=`, `<`, `<=`, `>`, `>=` before it; the comparisons are the check evaluator test plans share
  (`core/src/debugger/checks/checks.h`).
- A result is `observed` (every check held), `refuted` (one did not) or `error`; with `finding` it marks that
  finding, without it adds an `experiment` finding.
- **Kept as a TTD branch** (`l3experimentbranch.h`, [TTD branches surfaces.md §5.3](../../inprogress/2026-11-08-ttd-branches/surfaces.md#53-the-analyzer-uc-5)):
  a spec with `"keep_branch": true` (or a branch name), or the action's `keep_branches=observed|all` (default
  `asked`), is replayed after the batch in the source instance's TTD session: `branch-create` at the experiment's start
  frame with its pokes and registers as recorded tool edits, its input as the input script, its frames as the run,
  `created_by analyzer`, the batch's run id (`run`, default `experiment-<n>`), back where the machine stood (paused).
  The memory checks' bytes are read on the branch: the result's `branch {created, id, guid, name, run, reproduced,
  mismatch}` says whether the branch shows what the clone did. Coverage pins, an experiment that did not run and a
  medium changed after the start frame are not kept (`branch {created: false, error}`). `ttd branch prune --run
  <id> --apply` removes the batch's branches.

### Directed coverage

`l3coverage.h`. The branches L1 saw go one way only, in the ranges (default `$4000`-`$FFFF`), each tried on the experiment
runner from the last frame it ran in:

- a branch on a memory byte: the byte is held (written before every instruction) at the compared constant, its
  neighbours, `$00`, `$01`, `$FF`, `$80` until the branch runs once;
- a branch on port `$xxFE`: each key of the half-rows the high byte selects is held;
- a branch on port `$xx1F`: each Kempston direction and fire.

An attempt flips the branch when it goes the other way; it stops early when the branch goes the old way. The first
arrival at the branch counts only when it goes the new way: the start state is taken at a frame boundary, which may
fall between the read and the branch, so that arrival can test flags from before the poke or the key. Attempts
spread breadth first (`budget` 64 in all, `per_branch` 8, `frames` 50). Branches on registers, constants and other
ports are listed as skipped with the reason. A flip is a `coverage` finding (observed) with the code it reached and a
draft note at the branch (`needs poke $8100=$05`, `needs key q`), and at the first new instruction ("reached only in
an experiment").

### Candidate bugs

`l3bugs.h`. Rules over L1's per-byte uses, the routines' stack balance and the L2 claims; each hit is a `bug` finding,
`inferred`, never a verdict:

| Rule | Fires on |
| --- | --- |
| `read-unwritten` | data reads of RAM bytes (`$5B00` up) the replay never wrote, in a zero-filled run of at least 2 bytes no claim explains, unless the reader also reads a never-written non-zero byte within 256 bytes (it walks static data: the zeros are table values) |
| `stack-over-code` | stack writes onto bytes that ran as code |
| `code-overwritten` | code written after it ran, by a block copy or the stack, or by anything when it never ran again (`overlaid`; not an operand patch): one finding per overlay (runs of it 32 bytes apart or closer are one) |
| `stack-imbalance` | a routine whose frames were left without a return, or that returned to another address than pushed |
| `index-past-table` | a pointer / handler / init table whose indexed readers (accesses through an index, L1 `indexes`) also read up to 16 bytes past its ends; a walk byte after byte (a list, a mask blit, a block copy) through a larger structure is no index, nor is a reader whose index reads run on both sides of the table, counting with its own reads (through any selector) those of its routine that join them in one connected stretch (the next fields of a record read by the routine's next instructions; reads of the same routine through the same selector byte, a level number, into other tables apart from this one say nothing about it): it addresses a structure the table lies in (a mask laid over a list, a record's field taken for a table) |
| `counter-wrap` | a byte (`$5B00` up) only INC / DEC wrote that took both `$00` and `$FF` |

### Where P5 differs from design.md

- `experiment` and `cover` answer when they are done (no job id, no `analysis.experiment` topic): a batch of short
  runs on a 48K game takes seconds.
- Experiments start from a TTD point of the recording (`start`, `end`, `frame:N`), not from a snapshot file; there is
  no screenshot in the result.
- The specs are not stored for a re-run of the whole register: a result is recorded as evidence on its finding.
- Coverage makes one round over the branches of the session; branches inside the new code it reaches are not tried in
  the same call (call `cover` again after a rebuild with a recording that reaches them).
- Coverage flips and review decisions go into the findings and the draft notes; they do not re-run the L2 detectors.
- The worker count is a fixed rule (min(4, cores / 4), at most 8), not `tools/build/slot.sh`'s slots.
- The fact sheet of a non-routine finding has a 4-line disassembly (a routine's has L1's, up to 24 lines).

## The `analysis` verbs

One core handler, `analysis::Execute(emulator, action, options)` in
`core/src/debugger/analyzers/analysis/analysiscontrol.h`, checks the options, runs the action and builds the answer:
its fields and a `text` (the lines the CLI prints and the MCP tool's text). Every plane is a thin mapping onto it.

| Action | Options | Answer |
|--------|---------|--------|
| `start` | `level` (`facts`, default, or `counters`), `mode` (`z80`, default, or `physical`), `record` (`true`: also start the TTD recording L1 is built from) | switches on debug mode and memory tracking, sets level and mode, starts a fresh memory session (and the recording); the status |
| `stop` | - | stops the session (and the recording `start` began; the facts and the history stay); the status |
| `status` | - | `state` (capturing, paused, stopped), `level`, `mode`, `frame`, `facts` {allocated, bytes, z80_bytes_touched, pages [{page, name}]}, `recording`, `l1` {progress, ready} (the topic values below) |
| `build` | `frames` (replay at most that many), `from_frame`, `from_tinframe`, `to_frame` (a window: one stage, see "Stages and windows"), `path` (write the L1 JSON there), `wait` (ms to wait for the result, at most 30000), `sessions` and `ignore_readers` ([several sessions](#several-sessions)) | a long operation: captures the recording and starts the replay on a worker thread; `job`, `state` (running, done, failed, cancelled), `bundle` {source, model, first_frame, end_frame, frames, checkpoints, session_bytes, facts, facts_mode, coverage, calltrace}, `progress`, `ready` |
| `cancel` | - | cancels the running build; the status |
| `explain` | `address` (`$80BC`, `#80BC`, `0x80BC`, `80BCh`, decimal or a label), `page` (index, `ram:N`, `rom:N`), `what` (`auto`, default, `routine` or `byte`) | a routine of L1 at the address (`what` auto or routine): `what` = routine, `entry`, `page`, `page_name`, `kinds`, `instructions`, `blocks`, `profile`, `callers`, `callees`, `loops`, `fields`, `sheet_bytes`, and the fact sheet as `text`. Otherwise the byte (L0): `what` = byte, `address`, `mode`, `bank` or `page` {page, name, offset}, `label`, `accessed`, `kinds`, `kinds_mask`, `first_frame`, `last_frame`, `last_reader` {pc, label} or null, `multi_reader`, `last_writer`, `multi_writer`, `written` {distinct, min, max}, `counters` {reads, writes, executes} |
| `query` | `kind` (`all`, default, `conflicts` or a region kind: `code`, `data`, `text`, `buffer`, `init_table`, `records`, `variable`, `pointer_table`, `handler_table`, ...), `range` (`8000-83FF`, `$8000-$83FF`; default all), `limit` (default 200, at most 100000) | `kind`, `range`, `regions` [{start, end, page, size, kind, detector, confidence, status, label, title, stride, count, ...}] or `conflicts` [{a, b}], `count`, `truncated`; the text one line per claim |
| `export` | `format` (`ctl`, `skool`, `fields`, `geometry`, `layout`, `symbols`, `map`), `path` (write the file there), `ranges` (`5900-59FF,8000-FFFF`, no overlap; default `4000-FFFF`), `width` (DEFB bytes per line, 1..64, default 8) | `format`, `entries`, `bytes`, `ranges`, `path`; without `path` the file in `content` and the text (up to 16 KB) |
| `findings` | `op` (`list`, default, or `add`), `kind`, `status`, `range`, `limit` (200), `format` (`table`, default, `markdown`, `jsonl`), `path`; add: `claim`, `range`, `status`, `evidence` (`;`-separated), `by`, `title` | `count`, `total`, `by_kind`, `by_status`, `findings` [{id, kind, status, start, end, subject, source, confidence, claim, evidence, refs, label, title, comment, verdict, by}], `truncated`; markdown / jsonl in `content` or written to `path` |
| `review` | `op` (`next`, default, `list`, `show`, `resolve`), `id` (a finding `F12` or a naming batch `N3`), `verdict` (`ok`, `wrong`, `skip`), `label`, `title`, `comment`, `kind` (a region kind for the finding's range), `names` (a naming batch's names, JSON), `by`, `experiment` (a spec), `ranges`, `reason` (`all`, `bug`, `conflict`, `unnamed-hot`, `low-confidence`, `unknown`, `entry`, `name`), `offset` (0), `limit` (40) | next / show: `item` {id, reason, state, kind, start, end, claim, confidence; a batch also `subjects` [{at, label, code, entry}]}, `sheet`, `sheet_bytes`, `queue`; list: `items`, `queue` {open, shown, offset, resolved, summary, reason, by_reason, name_subjects, name_capped}; resolve: `finding`, `kind`, `experiments`; a batch: `batch`, `named` [{at, label, title}], `skipped` ([L3 review](#review-queue)) |
| `experiment` | `spec` (an object or an array of up to 256, as JSON text on the CLI / Lua), `path` (a JSON file), `parallel` (1..8), `finding`, `keep_branches` (`asked`, `observed`, `all`), `run` (the kept branches' run id) | `results` [{id, finding, claim, verdict, error, checks [{key, expect, actual, pass}], hits, new_code, new_ranges, from_frame, frames_run, worker, branch?}], `observed`, `refuted`, `errors`, `workers`, `peak_concurrency`, `seeks`, `micros`, `branches_kept`, `branch_run` ([experiment runner](#experiment-runner)) |
| `cover` | `budget` (64), `per_branch` (8), `frames` (50), `parallel`, `limit` (200 branches), `ranges` | `candidates`, `tried`, `flipped`, `attempts`, `new_code`, `branches` [{pc, cond, want, tested, address, status, reason, how, attempts, from_frame, new_code, new_ranges}], `workers`, `peak_concurrency`, `micros` ([directed coverage](#directed-coverage)) |
| `trace` | `path` (required), `from_frame`, `from_tinframe`, `to_frame`, `to_tinframe` (the window; default the frame `from_frame`, at most 3000 frames), `max_cycles` (default 8 000 000), the filter `kinds`, `pc`, `addresses` | the window replayed on a muted analysis instance, the trace written to `path`: `path`, `from_frame`, `from_tinframe`, `to_frame`, `to_tinframe`, `instructions`, `cycles`, `fetches`, `reads`, `writes`, `ports`, `bytes`, `truncated`, `filtered` ([access trace](#access-trace)) |
| `gallery` | `address` (as `explain`; none: the list), `kind` (`all`, default, `font`, `sprite`, `tile`, `screen`, `level_map`), `scale` (1..8, default 2), `path` (write the PNG there), `limit` (default 200) | the list: `regions` [...], `count`, `truncated`, the text one line per region (range, kind, shape, detector, confidence, title); one region: `region`, `width`, `height`, `frames`, `scale`, `bytes`, `mime_type`, `png` (base64; empty with `path`), `path` ([the gallery](#the-gallery)) |

Refusals: an unknown action or option, a value that does not parse or is out of bounds (400; `build`: `frames` at
most 100 000 000, `from_frame` and `to_frame` at most 4 000 000 000, `from_tinframe` at most 1 000 000, `wait` at
most 30 000); no such label, `what=routine` where no
routine runs (404); `explain` of a byte at level `counters`, `what=routine` before a build, `build` with no recording
or while one runs, `cancel` with none running, `query` / `export` / `gallery` before a build, a file `export` or
`gallery` cannot write, a region the gallery cannot draw (409); no graphics region at the gallery's address (404);
`trace` with no recording, a window outside it or over 3000 frames, a file it cannot write, or during a build,
`findings` / `review` / `experiment` / `cover` before a build, a label another entry or name has (409); no such finding or
naming batch (404);
a bad spec, a resolve with no decision (400); no memory tracker, `record` without a time travel engine
(503).

The long operation has two WebSocket state topics (monitoring names, also `GET /api/v1/monitor/{name}`):

| Topic | Value |
|-------|-------|
| `analysis.progress` | `job`, `state` (none, running, done, failed, cancelled), `frames_done`, `frames_total`, `percent`, `error` |
| `analysis.ready` | `ready`, `job`, `routines`, `blocks`, `loops`, `instructions`, `frames`, `checked`, `diverged`, `path` |

Example text of `explain`:

```text
$80BC (score) [RAM 2]: DataRead, DataWrite
  written by $8A10 (add_score) (the only writer), values $00..$39 (3+ distinct)
  read by $8B02 (print_score) (last of several readers)
  frames 12..840
  counters: 1210 reads, 403 writes, 0 executes
```

### Access trace

`trace` answers "what did the CPU touch, in what order, at which T-state" for a window of the recording, for the
scripts that draw how a routine works (a routine animation), which instruction drew each byte of the screen, or a
frame against the beam. The window is replayed on a muted analysis instance ([Replays](#replays): the source machine is not touched) and
written as one binary file (`core/src/debugger/analyzers/analysis/accesstrace.h` has the layout): a 64-byte header
(the window, TTD units per T-state, T-states per frame, the counts, truncated), the page in each bank and the Z80
view at the window's start, then the records: an instruction (`X`: frame, T-state in TTD units, PC, SP, AF, BC, DE,
HL, IX, IY, flags 1 = an interrupt's first instruction, 2 = halted) and after it its bus cycles (`F` an opcode or
operand fetch, `R` a read, `W` a write, `I` / `O` a port read / write, `E` a tool edit's write such as the fast tape
load: address, value, CPU T-states since the instruction's start). The start memory plus the writes gives the memory
before any instruction, so no `memory_at` is needed per picture. The 64 KB start view, then about 36 bytes an
instruction: the 40000 T window below is 272 KB, a whole 48K frame about 450 KB. `tools/verification/analysis/access_trace.py` reads it (`load(path)`, `memory_at(index)`, a listing on the
command line).

```text
analysis {"action":"trace","path":"<repo>/scratch/pass.uatr","from_frame":1001,"from_tinframe":5336,"to_frame":1001,"to_tinframe":45336}
# access trace 1001:5336 .. 1001:45336: 5936 instructions, 9738 bus cycles (6675 fetches, 2093 reads, 970 writes,
#   0 port accesses), 278372 bytes written to <repo>/scratch/pass.uatr
python3 tools/verification/analysis/access_trace.py scratch/pass.uatr --pc EAE3-EBA9 | head -4
# 1001:20292 EAE3 af=FF6A bc=0000 de=6544 hl=FE84
# 1001:20302 EAE6 af=FF6A bc=0000 de=6544 hl=FF00 WDD68=00 WDD69=FF
# 1001:20318 EAE9 af=FF6A bc=0000 de=6544 hl=FF00 RDD68=00 RDD69=FF
# 1001:20334 EAEC af=FF6A bc=0000 de=6544 hl=FF00 RFF00=03
```

A **filter** writes only part of the records, so a long window fits a file: `kinds` (comma-separated `fetch`, `read`,
`write`, `in`, `out`, `edit`), `pc` (ranges of instruction addresses) and `addresses` (ranges of cycle addresses; a port
for `in` / `out`), ranges as `8000-9FFF,C000-C0FF`. `kinds=in,out` is a port trace with each access's frame, T-state,
PC and registers and no instruction stream (6 + 26 bytes an access, not 450 KB a frame); `kinds=write
addresses=4000-5AFF` is every screen write with its instruction. With `kinds` or `addresses` an instruction is in the
file only with a cycle of its own; with `pc` alone every instruction of the ranges is there with all its cycles. The
header's byte after `truncated` is 1 for a filtered file, the counts are the written records, and the start memory
plus the writes is the later memory only when no write was left out.

The H.A.T.E. sprite drawer (`$EAE3`) in one pass of its recording: the registers are each instruction's inputs
(`LD HL,$FF00` at `$EAE3` shows the old HL, the store after it the new one), the bus cycles follow their
instruction (the fetches are left out of the listing).

### Planes

Every POST of the tool goes through the automation gate (`core/src/emulator/execution/automationgate.cpp`) as a
machine-changing request: `start`, `stop`, `build`, `cancel`, `experiment` and `cover` act on this machine or its
replay and experiment instances, and `findings`, `export`, `gallery` and `trace` write host files when given a `path`, so a
companion needs its `debug` scope for all of them. A client takes control once (`take_control`) before it reviews; the
GET reads (`status`, `explain`, `query`, a `findings` or `review` listing) need no session.

| Plane | Shape | Doc |
|-------|-------|-----|
| CLI | `analysis start [facts\|counters] [z80\|physical] [record]`, `analysis stop`, `analysis status`, `analysis build [frames] [from_frame=] [from_tinframe=] [to_frame=] [path=F] [wait=MS]`, `analysis cancel`, `analysis explain <addr> [page] [routine\|byte]`, `analysis query [kind] [range] [limit=N]`, `analysis export <format> [path] [ranges=] [width=]`, `analysis gallery [kind] [addr [path]] [scale=N] [limit=N]`, `analysis findings [list\|add] [kind=] [format=]`, `analysis review [next\|list\|show\|resolve] [id] [ok\|wrong\|skip] [label=] [title=] [comment=] [kind=] [names={json}] [reason=] [offset=]`, `analysis experiment <spec.json\|{json}> [finding=] [keep_branches=] [run=]`, `analysis cover [budget] [frames=]`, `analysis trace <path> [from_frame=] [from_tinframe=] [to_frame=] [to_tinframe=] [max_cycles=]`, `--json` for the fields | [cli-interface.md](../design/control-interfaces/cli-interface.md#analysis-layers) |
| REST | `POST /api/v1/emulator/{id}/analysis/start` {level?, mode?, record?}, `POST .../analysis/stop`, `POST .../analysis/build` {frames?, from_frame?, from_tinframe?, to_frame?, path?, wait?}, `POST .../analysis/cancel`, `GET .../analysis/status`, `GET .../analysis/explain?address=&page=&what=`, `GET .../analysis/query?kind=&range=&limit=`, `POST .../analysis/export` {format, path?, ranges?, width?}, `POST .../analysis/gallery` {address?, kind?, scale?, path?, limit?}, `GET\|POST .../analysis/findings`, `GET\|POST .../analysis/review` (options in the query or the body), `POST .../analysis/experiment` {spec (object or array), path?, parallel?, finding?, keep_branches?, run?}, `POST .../analysis/cover` {budget?, per_branch?, frames?, parallel?, limit?, ranges?}, `POST .../analysis/trace` {path, from_frame?, from_tinframe?, to_frame?, to_tinframe?, max_cycles?} | [webapi-interface.md](../design/control-interfaces/webapi-interface.md#analysis-layers) |
| WebSocket | every route as a `call` on `/api/v1/ws`; state topics `analysis.progress`, `analysis.ready` | [websocket-interface.md](../design/control-interfaces/websocket-interface.md#analysis-layers) |
| Python | `emu.analysis(action="status", **options)`: the answer as a dict (with `text`), or `{ok: False, error}` (error: the reason); `spec=` / `experiment=` take a dict or a list | [python-interface.md](../design/control-interfaces/python-interface.md#analysis-layers) |
| Lua | `emu.analysis(action, opts)`: opts a table, or a string (the address for `explain` and `gallery`, the level for `start`, the frames for `build`, the kind for `query`, the format for `export`, the op for `findings` / `review`, the spec's JSON text for `experiment`, the budget for `cover`, the path for `trace`); a refusal `{ok = false, error}` | [lua-interface.md](../design/control-interfaces/lua-interface.md#analysis-layers) |
| MCP | one tool `analysis` {action: start, stop, status, build, cancel, explain, query, export, gallery, findings, review, experiment, cover, trace; level, mode, record, frames, from_frame, from_tinframe, to_frame, path, wait, address, page, what, kind, range, limit, format, ranges, width, scale, op, id, verdict, label, title, comment, kind, names, reason, offset, by, status, claim, evidence, spec, experiment, finding, parallel, keep_branches, run, budget, per_branch, to_tinframe, max_cycles}; `build` waits 20 s by default so one call answers the result; `content[]` carries the text, `gallery` with an address also the PNG as an image block | [docs/features/mcp/README.md](../../features/mcp/README.md) |

The MCP tool calls are counted per tool and action in `host.clients.mcp.tools` (`GET /api/v1/monitor/host.clients`):
`{"analysis": {"calls": N, "actions": {"explain": n, ...}}}`, every tool alike (`(none)` for a call without an
action), so a split of `analysis` into several tools can be decided on use.

Overview of all commands: [command-interface.md](../design/control-interfaces/command-interface.md#55a-analysis-layers-l0-access-facts).
