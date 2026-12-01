# VDAC4 time travel: ESP keyframes and an input journal

Date: 2026-11-23. Status: landed on master (`1f0154632`, `293d25062`), checked live on DOOM (§9). Parent:
[design.md §10.1](design.md#101-ttd), open item in [TODO.md](TODO.md).

## 1. What the numbers say

Measured on DOOM-VDAC4 in its demo (TODO.md, 2026-11-23):

| What | Value |
|---|---|
| ESP memory in use | 887 of 2152 pieces of 4 KB (PSRAM 8 MB + SRAM 416 KB) |
| Pieces a frame changes | 7-95 (about 90 on a game tick, every third frame) |
| Every frame, zstd of the XOR | 45-62 KB/frame, 140-190 MB per minute |
| Pieces changed over 250 frames | 125 (500 KB): the working set is small and hot |
| Every 50 frames | 1.4 KB/frame, about 4 MB per minute |
| The Z80 side of the same recording | 5-10 KB/frame |

A checkpoint of the ESP memory every frame costs 15-30 times the rest of the machine, and every frame end would wait
for the ESP worker thread. A checkpoint every K frames costs little, if the frames between can be computed again.

## 2. The idea

The ESP app is a deterministic function of its inputs. They pass a narrow surface of `vdac4::EspAppHost`:

- the calls into it: `Advance(us)`, `StartApp(name, elf)`, `StopApp()`, `Command(command, bytes)`,
  `RunUntilLoopIdle(limit)`, `Reset()`;
- the answers its ports give: `linkRead` (a Tang LINK word), and the results of `reply`, `event` and `mediaRange`.

Everything else the app does goes out (LINK writes, FT812 words, PCM, log lines, events, `ft_open`, `app_done`). The
SD and resource calls of `zm_core_t` are not served, so no file data comes in.

So the ESP is recorded as:

- a **keyframe** every K frames: the host's whole state (memory as engine regions, the rest as a blob);
- an **input journal** since the keyframe, in the per-frame state blob.

A restore to frame f loads the keyframe k <= f and runs the ESP again from k to f on the journal: the ports answer
from the journal, and what goes out is dropped (the rest of the machine at f is restored from its own checkpoint).

At a frame end no ESP job is in flight (`Vdac4Board::OnFrameEnd` flushes the runtime), so a frame boundary is a clean
point for both.

## 3. Devices

| Device | Type | State | Regions |
|---|---|---|---|
| The Tang's FT812 | `Vdac2Memory` (42), `Vdac2` (43) | as the VDAC2 card: EveHostCard time, edges, chip state | RAM_G (3 MB), DL, REG, CMD, SPECIAL, INFLIGHT, through eve-emu's dirty bitmap |
| `vdac4-tang` | `Vdac4Tang` (78) | `Vdac4Tang::State`: personality, timers, FT_CFG, LINK FT_ADDR, scratch | - |
| `vdac4-esp` | `Vdac4Esp` (79) | the board's ESP clock, `Vdac4Esp::Save` (SPI slave, link, frame transport, firmware) | - |
| `vdac4-esp-cpu` | `Vdac4EspCpu` (80) | keyframe header, the host state at the keyframe, the journal since | PSRAM, SRAM, the HLE ROM's RW copy |
| `vdac4-q2` | `Vdac4Q2` (81) | the Live part of the Tang's `q2` state (`SaveQ2(Live)`: running, picture, the core's Evo side, the core's hash) | `vdac4.q2.sdram` (8 MB, marked at the ESP's keyframes only, §11) |

The FT812 reuses the VDAC2 types: it is the same `EveHostCard` code, the region sizes come from the chip.
`vdac4-esp-cpu` restores after `vdac4-esp` (the firmware's load touches the runtime).
`vdac4-q2` restores after `vdac4-esp-cpu`, which rebuilds the core (§11); the Tang keeps the model across
`core_back`, so the region's pointer stays put for the whole session ([quake2.md](quake2.md) §8.1).

## 4. Keyframes

- When: every capture the engine rescans (a session's first, the first after a restore: every piece is offered then,
  so the ESP memory of that frame is stored whatever the device says), every K captures (K = 25 in slot 0 and the FT812, §9.1; 50 while the Quake II core runs, §9.5), and when the journal
  holds more than J bytes (J = 256 KB; an `APP_START` carries the ELF). The engine tells its region sources at the
  start of each capture, before the device states are taken: `ITTDRegionSource::TTDCaptureBegins(rescan)`.
- At a keyframe the device marks every ESP piece written; the engine compares each with its delta base and stores the
  ones that changed (XOR with the previous version, zstd). No write tracking in the interpreter or the JIT: the cost is
  one compare of 8.7 MB per keyframe.
- Between keyframes no piece is marked, so a checkpoint refers to the keyframe's versions, and the engine's baselines
  (every piece whole) take them from the delta base, the keyframe's contents.

## 5. The journal

A byte stream of tokens, varint numbers:

| Token | Payload |
|---|---|
| Advance | the target time, microseconds after the previous Advance's target |
| StartApp | name, ELF bytes |
| StopApp, Reset | - |
| Command | command byte, payload bytes |
| RunUntilLoopIdle | the limit |
| Read | a LINK word that differs from the last one read at that address |
| ReadSame | n: the next n LINK reads return the last word read at their address (polling loops) |
| Result | a port result (`reply`, `event`, `mediaRange`), zigzag |

Only the outermost call is journaled: `RunUntilLoopIdle` advancing the ESP, or a `StopApp` from inside a finished
command, are its own work. The addresses of the reads are not stored: the replay asks for the same ones.

A replay checks itself: a token of the wrong kind, or the stream ending early, is a divergence. The per-frame blob also
carries a hash of the host state (not its memory) at the frame end; the restore compares it after the replay.

## 6. Restore

1. The engine restores the regions: the ESP memory of keyframe k. Before it, the device lets a job in flight finish
   and drops its outputs, and marks every ESP piece as written (the engine hook `ITTDRegionSource::TTDBeforeRestore`,
   called where the controller asks what was written since the last restore): the live memory moved on without
   marks, and a restore re-runs it.
2. `vdac4-esp` loads the firmware's state; the runtime stops its app as state only (no LINK traffic, no journal).
3. `vdac4-esp-cpu` loads the host state of k, replays the journal to f, checks the hash, and keeps the journal as
   the live one (recording continues from f). The CPU's predecoded and translated code stays when the bytes under
   it came back the same: the device asks the CPU to copy them before the restore (`EspAppHost::HoldCode`, in
   `TTDBeforeRestore`), the load compares (`xtensa::Cpu::KeepHeldCode`) and drops the code only on a difference
   (another app, another run of it). Without a hold a load drops the code, as before.

The cost of a seek: the ESP's work from k to f, at most K frames (about 0.5 ms of host time per DOOM frame on the
M3 Ultra with the code kept), plus decoding the ESP pieces.

A replay that does not reach the recorded host state (or does not fit its journal) makes the position not
bit-exact: the engine asks the source after the load (`ITTDRegionSource::TTDLoadDiverged`) and the seek's check
reports `replay_diverged` (`not_bit_exact`, `GET /ttd/position` `check`). Since 2026-11-27 the ESP memory is checked
too (§6.3).

### 6.3 The ESP memory check (2026-11-27)

A replay that ends at the recorded host state may still leave other ESP memory bytes (PSRAM, SRAM with its I and D
views, the ROM's RW copy): nothing read them yet, so the host state agrees. Each capture now records, per region, a
hash of the memory beside the host state's (`TTDVdac4EspCpu::MemoryHashes`, the blob's `VD4M` tail; older blobs have
none and are not checked). A replay that ends at another memory reports `replay_diverged` on `Vdac4EspCpu`, the
detail naming the region (`replay ended at another ESP memory (vdac4.esp.psram)`).

Cost, kept to what was written:

- **The hash is a sum** over the region's 4 KB pieces of a 4-lane hash of each piece, seeded by its place. A capture
  hashes again only the pieces written since the last one and updates the sum; the whole memory (9 MB, about
  0.5 ms on the M3 Ultra) is hashed only when the table does not match the memory: the first capture, the capture
  after a load or restore, and a load's check itself (once per load).
- **The write watch.** The Xtensa CPU's stores already test the page's decoded-code pointer
  (`xtensa::Cpu::Store`, the JIT's `Translate`); while watched, a page without code gets a shared sentinel
  there, a page with code a flag in its bitmap: the first store into it takes the existing slow path once, records
  the page's host address and clears the watch (`Cpu::WatchWrites`, `ArmWriteWatch`, `WrittenPages`). The host's own
  writes go through `EspMemory::Bytes` (writable view), `Write32`, `WriteString`: each records its range while
  watched; `Reset` all of it. `EspAppHost::WatchWrites` / `TakeWrites` join both. Each capture takes the
  ranges, hashes their pieces and arms the watch again (a few thousand page entries, microseconds).
- **Off: nothing.** The watch is on only while recording (`TTDRecordingStarted` / `Stopped`); off, the store
  paths are as before (the sentinel is never set), `Bytes()` pays one test of a flag.
- **The check of the watch:** `UNREAL_VDAC4_TTD_MEMORY_CHECK=1` hashes the whole memory at each capture as well and
  prints every piece the watch missed (stats `watchMisses`); a run of new ESP code should come out clean.

Measured 2026-11-27 (M3 Ultra, A = master 14790bf91, B = this, both at once, order rotated): TTD off, Quake II demo
7.106 / 7.147 ms per frame (5 rounds, noise), Metal Slug 8.401 / 8.393 (3 rounds). Recording: Quake II 7.953 /
8.040 (+0.09 ms, +1.1 %, 5 rounds), Metal Slug 6.528 / 6.645 (+0.12 ms, +1.8 %, 3 rounds). With
`UNREAL_VDAC4_TTD_MEMORY_CHECK=1` on both games no page was missed, and every seek was exact (Quake II 26 of 26,
Metal Slug every point but the session's first frame, `picture_incomplete`). Each load hashes the whole memory once
(about 0.5 ms; seeks take 12-150 ms).

### 6.2 Replay points

A seek restores its frame f, then its picture restores the frame before (`ComposeDisplay`): two replays from the same
keyframe. The per-frame blob also carries the journal's length at the capture before, so a replay to f stops there
once and keeps a **replay point** (the host state, the read map, the ESP memory, the journal so far), then runs on to
f and keeps another. A restore whose keyframe is the same and whose journal begins with a point's goes on from the
longest such point: the picture's restore costs a copy of 9 MB, a step forward replays one frame. Three points are
kept (27 MB, least recently used out), only after a restore.

### 6.1 What a restore must not do

Found on the live check, fixed with the devices:

- **No ESP code runs between the engine's memory restore and the ESP devices' load.** The SD card's TTD state
  (`TTDEvoSdCard`) sets the Z-Controller's state, which told every SPI device its chip select again. The ESP slave
  took that for a bus access and ran the ESP up to now, on the restored memory with the old host state, before
  `vdac4-esp` was loaded. `ZControllerSpi::SetState` now announces through `SpiDevice::restoreSelect` (a level, no
  bus cycle); the ESP slave only takes the level, its own state comes with `vdac4-esp`. A reset and the config port
  stay bus activity (`select`).
- **No save while an ESP job runs.** The seek's picture (`ComposeDisplay`) saves the live state of every device
  while the replay's last frame end may still have an ESP job on the worker: the device waits for it
  (`WaitIdle`) before it reads the host or its memory.

## 7. Storage, what else is saved

- The journal compresses by run length (`ReadSame`), and the engine stores the blob as XOR with the frame before:
  a frame appends its tokens, the rest of the blob is unchanged.
- The keyframe's host state repeats in every blob until the next keyframe: XOR zero.
- The ESP pieces only change at keyframes.

- The engine's blob of `vdac4-esp-cpu` grows with the journal. The registry sized a region source's blob by its
  probe and dropped a longer one silently ("no state at this position"): a source now states its limit
  (`ITTDRegionSource::TTDStateWithoutRegionsLimit`, 4 MB here); 0 keeps the probe's size (VDAC2, Sprinter).
- The FT812's memory device (`Vdac2Memory`) answered the registry's probe "no state without regions" while its
  regions were not collected yet, which is always the case at pairing: every frame then stored its whole memory
  (3 MB, 31 KB/frame compressed on DOOM) besides the regions. It answers by the chip now (VDAC2 too).

## 8. Acceptance

- Unit: the host state round trip (save, run, load, run: the same outputs and memory), the journal replay (the same
  state and memory as the recorded run), the keyframe policy.
- Live (WebAPI, the M3 Ultra build host): DOOM recorded, seek back 10, 37, 100 frames: the ESP memory equals the one
  recorded at that frame; frames continued from the seek show the recorded pictures.
- Costs: bytes per minute, capture time per frame, seek time; recording off: no cost (A/B).

## 9. Results (2026-11-23, M3 Ultra build host, DOOM demo after 6000 frames)

| What | Value |
|---|---|
| Recording off | 1.94-1.96 ms per frame; the base commit 1.95-1.99 (4 interleaved rounds of 600 frames, `run_frames`) |
| Recording on | 2.80-2.85 ms per frame; the base commit 2.28-2.33 (it records no VDAC4 device, an incomplete history) |
| History | 18.7 KB per frame over 600 frames, 27 KB over 300 (one baseline of 8.7 MB included); the base 1.6 KB |
| of it the FT812's RAM_G (300 frames) | 12.8 KB per frame (DOOM's frames go through it) |
| of it the ESP memory (300 frames) | 7.4 KB per frame (one baseline of 8.7 MB plus a keyframe every 50 frames) |
| of it `vdac4-esp-cpu` (host state, journal) | 0.5 KB per frame; the journal grows about 115 bytes per frame |
| Host state at a keyframe | 26-27 KB |
| Seek | median 36-37 ms, 12-99 ms (280 seeks over a recording of 200 frames); 56 ms before the replay points |
| Seeks checked | 55 of 55, again after the replay points: ESP PSRAM + SRAM equal to the memory at that moment of the recording, seeks back, forward, to the end, on grids of 13, 25, 37 frames, recordings of 100-600 frames |

Before the fixes of §6.1 and §7 the same recording stored 57.8 KB per frame at 5.5 ms per frame, and only seeks to
a keyframe were right.

Check (a WebAPI script, not kept in the repo): record, hash the ESP memory through `GET /vdac4/esp/memory` at each
mark, seek to each mark's `/ttd/position`, compare the hashes; time the seeks for the numbers above.

### 9.1 Seek time: the code kept, K (2026-11-24)

A profile of the seeks (`sample`, 35 ms a seek): 63 % the replay; inside it the translated code 43 %, the block
interpreter 25 %, decoding and translating again 10 %: every restore dropped the CPU's code, and a seek restores
twice. Same host, DOOM, 24 marks on a grid of 37 frames, 72 seeks of each kind (random, back, forward), all exact,
ESP memory checked at 72:

| Variant | Seek, median | p90 | History in memory | Recording |
|---|---|---|---|---|
| K = 50, code dropped (before) | 31-33 ms | 41-45 ms | 44.9 KB/frame | 2.8 ms/frame |
| K = 50, code kept | 26-27 ms | 36-39 ms | 44.9 KB/frame | 2.9 ms/frame |
| K = 25, code dropped | 24-27 ms | 32-34 ms | 47.2 KB/frame | 2.9 ms/frame |
| K = 25, code kept (now) | 19-21 ms | 25-28 ms | 47.2 KB/frame | 2.9 ms/frame |

K = 25 costs 5 % of the history (the ESP keyframes twice as often) for 6-7 ms of every seek.

### 9.5 K per personality: the Quake II core at 50 (2026-11-27)

K swept on one build (`UNREAL_VDAC4_TTD_KEYFRAME`, one headless, muted instance per K, all K at once, launch order
rotated, two rounds; .20 M3 Ultra, load average 30-100 from other sessions, the same for every K). The streams are
byte for byte the same in both rounds; seek times agree within a few ms.

- **Quake II** (`_Q2.SPG`): recording from frame 300 (TS-Conf loader, `core_load` at ~2100, the map load) with
  `run_frames`, points at fixed frames, then 60 s of the demo in real time. 13 points, 26 seeks in a shuffled order,
  9 seeks across `core_load`, 9 step-backs.
- **Metal Slug** (`_MSLUG.SPG`, slot 0 with the ESP's app): recorded 60 s in real time after `MS BOOT` and one
  `MS PERF` window (as `msfps.py`), 7 points, 14 seeks.

| K | Q2 demo MB/min | Q2 session MB/min | Q2 file | Q2 seek median / p90 / max | MS MB/min | MS file | MS seek median / p90 / max |
|---|---|---|---|---|---|---|---|
| 10 | 72.8 | 45.6 | 300 MB | 20 / 58 / 89 ms | 78.0 | 92 MB | 36 / 47 / 67 ms |
| 25 | 40.7 | 33.4 | 228 MB | 19 / 166 / 184 ms | 63.0 | 77 MB | 53 / 93 / 105 ms |
| 35 | 33.2 | 30.8 | 213 MB | 19 / 137 / 149 ms | 58.8 | 73 MB | 33 / 42 / 153 ms |
| 50 | 27.8 | 28.6 | 199 MB | 18 / 181 / 326 ms | 55.6 | 70 MB | 63 / 111 / 181 ms |
| 100 | 21.4 | 25.9 | 183 MB | 19 / 382 / 490 ms | 52.3 | 66 MB | 85 / 287 / 310 ms |
| 200 | 20.3 | 25.3 | 180 MB | 23 / 466 / 622 ms | 50.2 | 64 MB | 197 / 470 / 532 ms |

The demo rate from the history counter; the session rate and the regions from the session file. Across `core_load`
13-19 ms at every K up to 100 (the loader's span is short of keyframes anyway), step back 16-18 ms (Q2), recording
4.6-5.0 ms/frame at every K (Q2 demo), 5.5-6.0 (MS): K does not show in the recording's cost.

- **Where the bytes go.** An ESP keyframe stores the ESP memory that changed since the last one and the CPU state;
  while the Quake II core runs it also stores the SDRAM pieces the frame and z buffers rewrote (§11): Q2 demo at
  K = 25: SDRAM 21.6, PSRAM 11.0, ESP CPU state 7.5 MB/min; at K = 50: 14.2, 7.6, 6.0. Above K = 100 the other
  keys (the journal over 256 KB, the firmware's LINK writes) come first: K = 200 and 400 store the same.
- **Where the seek goes.** The replay from the keyframe, a few ms per capture of the demo: the tail (p90, max)
  grows with K, the median is the points near a keyframe. DOOM (§9.1): 25 -> 50 is 5 % of the history for 6-7 ms
  of every seek.
- **The knee.** Q2: 25 -> 50 takes 32 % off the demo's stream and 13 % off the session file; 50 -> 100 only 23 %
  more of the stream for twice the tail. Metal Slug: 25 -> 50 only 12 % of the stream (9 % of the file) for a third
  more seek; DOOM 5 %. So K = 50 while the Quake II core runs (`kKeyframeFramesQ2`), 25 elsewhere
  (`kKeyframeFrames`): `TTDCaptureBegins` takes the interval of the Tang's personality at the capture. A change of
  personality keys the capture anyway (`Q2Epoch`), so a span never mixes the two. Keyframes only place what is
  stored: the replay and the restore are the same either way.
- **Checked on the default build** (no override, beside `UNREAL_VDAC4_TTD_KEYFRAME=25`, same round): Quake II
  stores what K = 50 stored (199 MB, 28.6 MB/min; the loader's span at 25), Metal Slug what K = 25 stored (77 MB).
- **Not taken.** A rule by the bytes since the keyframe: the bytes a keyframe stores are known only after the
  engine compared the pieces, after `TTDCaptureBegins` decided; and the seek's cost is the captures replayed, not
  the bytes. K = 35 for Q2: half the gain (-18 % of the stream).
- **Seen on the way, not K's.** Seeks to the loader's points read a stale `tang.q2.latched` (the count of the last
  run of the core): `LeaveQ2` now zeroes it, as a state without the core carries none (22/26 -> 26/26 exact). Metal Slug: 6-10 of 14 seeks
  show another picture than the live point at a pause in real time (the ESP's app on its worker thread), at every
  K, while the engine's check says exact and PC, memory, Tang agree; fixed 2026-11-27 (§10).

### 9.2 Seek time: the ESP memory left to the replay point (2026-11-25)

A profile of the seeks (DOOM, the grid above, `sample` of the seek phase only): of a seek, the memory restore
decoded the ESP pieces (all marked, `TTDBeforeRestore`) about a fifth of the time, the replay of the journal as
much, the picture's frame run a fifth, the picture's own restore, the FT812's full save and load in its live
snapshot the rest. A restore that goes on from a replay point (the picture's restore of the seek's frame always,
steps back and forth often) copies the point's 8.4 MB over all that decoding. Now the controller asks the device
first (`ITTDRegionSource::TTDLoadMayRestoreRegions` / `TTDLoadRestoresRegions` with the checkpoint's blob, read
through the restore's decoded copy, `TimeTravelEngine::DeviceStateForRestore`): when the load will go on from a
point, `RestoreToMemory` leaves those regions alone (their content unknown to the engine, so the next restore
writes them whole). A load that was told yes and finds no point reports a replay divergence (cannot happen: the
same blob, its own save). Same host, 4 interleaved rounds of 216 seeks (random, back, forward), load 7-24:

| | Seek, median | p90 | Fastest |
|---|---|---|---|
| Before | 36.2-36.9 ms | 46.6-47.8 ms | 16.9-17.9 ms |
| Regions left to the point | 35.2-35.3 ms (41.2 at load 24) | 45.3-45.4 ms | 15.6-16.0 ms |

About 1.3 ms of every seek (the 8.4 MB the picture's restore no longer copies twice), 1.6 ms of the fastest. All
seeks exact; the ESP memory (PSRAM and SRAM, 7.9 MB) hashed after every seek against the recording's. Guard:
`TTDEngineModels_Fixture.Vdac4EspMemoryWithoutAReplayPointIsRestoredByTheEngine` (no point: the engine still
restores memory changed behind it; since §12 `Vdac4EspMemoryChangedBetweenSeeksComesBack`, the window writes it).

### 9.3 Seek time: the FT812 memory blob scanned by words (2026-11-25)

The FT812's memory blob (RAM_G, display lists, registers, command FIFO: 1.1 MB, zero runs of 64+ bytes dropped) is
written on every live snapshot, twice per seek (the seek's and its picture's). It was scanned a byte at a time;
`EveHostCard::TtdEncodeZeroRuns` looks at the aligned 8-byte words only (a run of 64 zeros holds whole ones) and
measures a run both ways from a zero word. Same bytes out (the stream is unchanged), byte scan as the reference:
`TTDVdac2ZeroRuns_Test.TheWordScanWritesWhatTheByteScanWrote`.

| 1 MB of | Byte scan | Word scan |
|---|---|---|
| no zero bytes | 0.37 ms | 0.08 ms |
| 10 % single zero bytes | 1.15 ms | 0.08 ms |
| 4 KB zero / 4 KB data | 0.43 ms | 0.09 ms |

In the DOOM seeks (`sample` of the seek phase): the encoder went from 12 % of `PresentPosition` (101 of 843
samples) to 3.8 % (27 of 702). Wall-clock A/B on a host at load 50-250 does not resolve it (5 rounds, 1080 seeks,
all exact). What the live snapshot still copies: the ESP memory (`PutSparse`, already by words, 8.4 MB, about 8 %
of a seek).

### 9.4 Seek time: the FT812 frame drawn when it is due (2026-11-25)

On VDAC2 (`test6.spg`, a seek every 24-37 frames) the FT812's drawing was 60 % of a seek. A quarter of it drew the
caller's frame again after the picture's replay: `TtdLoadState` called `EveSetOutput`, which catches the drawing up,
and a load leaves the frame's lines owed (the drawing is not state, `DrawingInvalidate`). The live state put back is
mostly loaded again by the next seek before it runs, so those lines were never shown. The checkpoint's load did the
same before the replay draws them anyway.

- `EveSetOutputAfterLoad`: the output without the catch-up; the lines owed are drawn (or passed) with it at the next
  catch-up, which comes before any input of theirs changes (a RAM_G write, a drawing register, the frame event).
  `TtdLoadState` uses it (`ConfigureOutput(false)`), and the switch into a replay right after a load
  (`AdvanceTo`, `Drawing()` changed) draws the lines owed with the replay's output, as the live run drew them.
- With the drawing deferred, a load can stand unseen by the renderer thread: the switch off of the asynchronous
  drawing and `EveSaveState` took the renderer's handles, context and metrics even when the loaded ones were not
  handed to it yet (the stale metrics block of a later frame; `TTDVdac2_Test.SeekInsideFrameShowsTheFrameDrawnSoFar`).
  A part the chip took itself that no operation carried on yet is now the chip's.

A/B (144 seeks per round, all exact): VDAC2 median 20.6 -> 17.6 ms on a quiet host (4 rounds, every one), 21.7 ->
18.9 ms at load 40; VDAC4 DOOM unchanged in the median (the FT812 is 5 % of its seek), minimum 15 -> 13.4 ms; TS-Conf
and Pentagon unchanged. The stream is unchanged.

Tried before and dropped (patches kept outside the tree):

- Decoding a restore's pieces on a pool of threads: VDAC4 20-25 % faster, but threads for one rarely used machine.
  Without a pool the restore's decode is 7 % of a VDAC2 seek.
- Keeping the engine's knowledge of the machine RAM across the picture's live state (`RestoreLiveState` writes back
  only the pieces that differ next time): no measurable change, since the restore is not where the time goes.

## 10. Open

- ~~A replay divergence is seen through the host state's hash only (§6): the ESP memory is not hashed per frame
  (about 1 ms per frame).~~ Done 2026-11-27 (owner: do it, at the least cost): the memory's hash per capture from
  the pieces written only (§6.3).
- The blob's limit (4 MB) holds: a journal over 256 KB keys the capture that finds it, so the blob carries the host
  state and at most 256 KB of journal whatever one frame sent (an `APP_START` with its ELF). Only a host state over
  3.7 MB would pass it.
- The rest of a seek: the replay to f itself (on average 12 frames), the ESP pieces the engine decodes on a restore
  no replay point covers (all marked, `TTDBeforeRestore`: the ESP moves on without marks), the ESP memory copied by
  the picture's live snapshot (`PutSparse`, about 8 %). On VDAC2: the FT812 drawing of the replay and of the
  picture itself (§9.4), about 45 % of a seek.
- Resources of the firmware (`_resources`) stay in the `vdac4-esp` blob, stored per frame while held.
- Fixed 2026-11-27: `Vdac4EspFirmware::Save` wrote the delivery in progress (`_delivery`, growing with every piece)
  before `_resources` and the app state, so every later byte moved each frame (0.43 MB per frame of the Quake II
  loader). The bytes now go last, from a 4 KB boundary of the state (`Vdac4EspStateWriter::AlignBlob`): a new piece
  changes only the pieces it lands in, and the parts before may change size within the step. Older states (the
  bytes in the delivery's header, no tail) still load. The Quake II loading run: 205 -> 22 MB stored.
- Fixed 2026-11-27: `vdac4.q2.sdram` was stored at every capture while Quake II draws (278 MB/min in the demo); now
  at the ESP's keyframes only (§11), 27 MB/min. The rest of the demo's stream is the ESP's own keyframes (PSRAM
  17 MB/min, the ESP CPU state 9 MB/min): K (§9.1) trades those for the seek's replay; K = 50 while the core
  runs since 2026-11-27 (§9.5).
- ~~Metal Slug (slot 0, the ESP's app on its worker thread): a seek to a point taken at a pause in real time shows
  another picture in 6-10 of 14 seeks at every K, the engine's check exact (§9.5).~~ Fixed 2026-11-27, both sides
  were wrong. The live machine stopped inside a frame showed the FT812 frame that finished last, while the display
  rule (and the seek) shows the frame in flight drawn up to the position: a stop now catches the FT812 picture up
  (`EveHostCard::CatchUpPicture`, `Screen::CatchUpExternalPicture`, at a pause, a park, the end of a direct run).
  And a seek inside a frame replayed from the frame before only: lines of the FT812 frame in flight at that
  checkpoint were drawn with the checkpoint's `RAM_G`, which Metal Slug rewrites all the time; the compose now
  replays the device's lead-in for time targets too and retries from earlier checkpoints until both FT812 frames
  are drawn by the replay, else reports `picture_incomplete` (the session's first frames). Rows of the difference
  were contiguous top bands, the live picture of the next point: the frame in flight. Rerun: 6 real-time points
  sought twice each, all 12 equal (`capture/screen?source=live`, three of them inside a frame); the start point,
  in the session's first frame, reported `picture_incomplete` on both seeks; 38 deterministic and real-time points of `ms5.py` equal. The window's picture
  (`source=presented`) keeps the last finished frame on a pause, for every machine; a seek shows the composed one.

## 11. The Quake II core between keyframes (2026-11-27)

The `q2` core takes every input from the ESP's app through LINK writes, apart from three: the firmware's own writes
(the link watch's mark, a Z80 `TANG_WRITE`), `core_load` / `core_back`, and the Evo side (M_SEL, the Evo's FT
transfers, which arm the reset rule). So the core between two ESP keyframes is the core at the keyframe plus the LINK
writes of the journal's replay, which the replay used to drop.

- **Keyframe.** At each ESP keyframe `vdac4-esp-cpu` stores the whole core (`SaveQ2(Whole)`, 26 KB) next to the
  host state, before the journal (blob magic `VD4L`; the older `VD4K` without it still loads), and the SDRAM region
  is marked whole for that capture (`TTDVdac4Q2::TTDBeforeCapture` asks `LastCaptureKeyed`): the engine stores the
  pieces that changed since. Between keyframes the core marks nothing.
- **What forces a keyframe.** A change of `Vdac4Tang::Q2Epoch` (`EnterQ2`, `LeaveQ2`, a load of `q2`) or of
  `Q2OutsideInputs` (`FirmwareLinkWrite`, the firmware's path through `IVdac4TangLink`): the capture after it keys,
  so the journal of a keyframe holds only the app's writes.
- **Replay.** `EspAppHost::SetReplayLinkSink`: while it replays, the host hands the app's LINK writes (and FT
  writes) to the sink instead of the port. `vdac4-esp-cpu` loads the keyframe's core (or a replay point's core and
  SDRAM copy, §6.2) and feeds the sink into `Vdac4Tang::Q2ReplayLinkWrite` / `Q2ReplayLinkFtWrite`: the core alone,
  no Tang register, no picture.
- **Per capture.** `vdac4-q2` stores the Live part: running, picture size and counters, the Evo side
  (`Vdac4BomzhCore::SaveEvoSide`), the core's hash (`StateHash`, FNV-1a over the state's 64-bit words) and the
  picture's source. Its load takes the Evo side and compares the hash with the core the replay computed: a
  difference (a write that was not the app's and was not counted) is a divergence (`TTDLoadDiverged`, the seek's
  check reports `not_bit_exact` with "Quake II").
- **Restore order.** `vdac4-tang` -> `vdac4-esp` -> `vdac4-esp-cpu` (the core) -> `vdac4-q2` (the Live part, the
  picture). The SDRAM region is marked whole before a restore (`TTDBeforeRestore`): the live SDRAM moved on without
  marks.
- **TTD off.** Nothing per frame: no marks, no sink; `FirmwareLinkWrite` counts one integer while `q2` runs.

Numbers (live, .20, 2026-11-27, [quake2.md](quake2.md) §8.1): the demo 278 -> 58 MB/min stored, `vdac4.q2.sdram`
about 250 -> 27 MB/min; a whole session of 446 s 132 -> 43 MB/min; all seeks, steps, branches and session files
exact.

Tests: `Vdac4Tang_Test.Quake2ReplayFeedEpochAndLivePart`, `Vdac4BomzhState_Test.EvoSideGoesApartFromTheLinkSide`,
`TTDEngineModels_Fixture.Vdac4Quake2CoreRestoresAtEveryCheckpoint` (the firmware's writes key every capture) and
`Vdac4Quake2CoreOffTheJournalIsReportedNotExact`, `Vdac4EspFirmware_Test.DeliveryBytesGoLastOnAPieceBoundary`.

## 12. Scrub steps: the picture from the state, the scrub window (2026-11-30)

The owner's Quake II measure: 600 frames back took about 26 s, the slowest call 1138 ms, 150 frames forward up to
295 ms a call. The goal: every step at most 10 ms, ideally 5 ms, as on a plain Spectrum. Reproduced headless on .20
(the demo, 1500 frames recorded after 6000, then 600 single steps back and 150 forward over the WebAPI): steps back
32 ms median, 142 ms p90, 176 ms max; forward 34 ms. Where a step went:

- **The picture: 70-95 % of a step.** `ComposeDisplay` restored the checkpoint two frames earlier (the FT812
  lead-in, `EveHostCard::TTDLeadInFrames`) and ran two whole machine frames with the ESP and the core (24 ms median,
  up to 172 ms), then restored the live state back.
- **The ESP replay from its keyframe on every other step back.** The picture's restore lay before the three replay
  points (§6.2): up to 50 frames of the ESP and the core again, about 2.8 ms a frame.
- **Copies of a replay point**: 17 MB (PSRAM, SRAM, ROM, the SDRAM) per hit, about 8 ms of a step forward.

### 12.1 The picture is state

The core's picture is latched at frame ends (`Vdac4Tang::PresentQ2`) and restored with its state (`LoadQ2`,
`ApplyQ2Picture`): at any position the restored picture is the one the live machine shows there, inside a frame
and at its end alike. `ITTDDisplayParticipant::TTDPictureIsState` says so (`Vdac4Tang`: while the core runs), and
`ComposeDisplay` then runs nothing for the position's picture or the ended frame's (the current frame's own end, or
another frame, still runs). The FT812 personalities (DOOM, Metal Slug) keep the lead-in: the FT812 draws on its own
clock. Steps forward 34 -> 8 ms; steps back now replayed from the keyframe every other step (the picture's restore
had left the point they hit).

### 12.2 The scrub window

One keyframe span replayed once, every capture of it kept:

- **The blob.** Each capture's blob carries the journal's length at every capture of its span since the keyframe
  (tag `VD4B` after the memory hashes, at most 50 numbers while Quake II runs; XOR with the frame before leaves
  almost nothing). Blobs without it (sessions from before 2026-11-30) go through the replay points as before.
- **Building.** A restore whose span the window does not hold loads the keyframe and replays the journal capture
  by capture (`EspAppHost::JournalReplay` to each length). At each capture the window keeps the host's state, its
  read map and the Quake II core's state (about 27 KB each), and the 4 KB pages of PSRAM, SRAM, ROM and the SDRAM
  that changed since the capture before, both their old and new bytes, found against a shadow copy of the memory.
- **Moving.** A restore inside the span moves the shadow by those pages to its capture, writes every live page that
  differs from the shadow (whatever the live memory went through: a run, a live state, the engine's keyframe), then
  loads the capture's states: no replay. One past the window's end goes on from its last capture and adds the new
  ones. The engine leaves the ESP regions to the window (`TTDLoadRestoresRegions`), and `vdac4-q2` its SDRAM when the
  span runs the core (`TTDVdac4EspCpu::SdramLeftNow`).
- **The memory check (§6.3)** takes the shadow's piece hashes, moved page by page with it, instead of hashing
  8.7 MB per restore; still compared with the recording's.
- **Size.** About 80 MB for a Quake II span of 50 captures (the 17 MB shadow, about 1.2 MB of pages per capture),
  capped at 256 MB (`kWindowBytesLimit`: captures past it replay). One window: a step into another span builds it.

### 12.3 Results (.20, headless, the Quake II demo, 600 steps back then 150 forward)

| | Before | 12.1 | 12.1 + 12.2 |
|---|---|---|---|
| Step back, median / p90 / max | 32 / 142 / 176 ms | 6.4 / 108 / 148 ms | **3.1 / 3.5 / 180 ms** |
| Step forward, median / p90 / max | 34 / 36 / 39 ms | 7.9 / 8.9 / 9.8 ms | **6.3 / 7.7 / 8.6 ms** |
| 600 steps back | 38 s | 22 s | **4.5 s** |

In process (the controller's seek); over the WebAPI about 1 ms more. The 13 steps of 600 over 10 ms are the first
step into each span (it builds the window: a replay of up to 50 frames, 100-180 ms). A step forward past the window
replays one frame (about 3 ms of the 6.3). All 750 steps exact; `replay-check` over the 610 frames stepped: 610 of
610 match.

Tests: `TTDEngineModels_Fixture.Vdac4EspMemoryChangedBetweenSeeksComesBack` (ESP memory changed between seeks comes
back from the window), `Vdac4Quake2CoreRestoresAtEveryCheckpoint` (the SDRAM is left to the window only where the
span runs the core: a restore after `core_back` once kept the SDRAM of another span).

## 13. Random jumps: the core on its own thread, watched pages, parallel decode (2026-11-30)

A jump to a frame nobody predicted (the timeline clicked anywhere) builds the window of its span (§12.2): the
keyframe restored, then the span's captures replayed. Measured on .20 with `q2jump.py`: 1500 frames of the demo
recorded after 6000, 300 jumps to frames drawn by a fixed seed, `POST /ttd/seek` each. Master: median 71-88 ms, mean
101-118 ms. A profile of the seek thread:

| Part of a jump | Share |
|---|---|
| The ESP's replay from the keyframe (about 25 captures on average) | 70 % |
| of it the Xtensa CPU | 38 % |
| of it the Quake II core drawing (`poly`, the triangle rasterizer) | 28 % |
| The window's compares and copies (17 MB per capture) | 13 % |
| The engine's decode of the keyframe's memory (zstd) | 10 % |

Preparing the next jump while idle needs to know where it goes: none of the three steps below guesses.

### 13.1 The Quake II core on its own thread

The ESP's replay reads nothing of the core: its LINK reads come from the journal, its writes go to the core
(`SetReplayLinkSink`). So the core only has to follow the writes in order, each at the ESP's time it had
(`Vdac4BomzhCore::LinkWriteAt`: the clock pinned to the time taken when the write was made, `ClockNs`). The replay
hands the writes to `TTDVdac4EspCpu::Q2Feeder` in batches of 2048; its thread runs them while the ESP goes on. A
window capture queues a mark: the thread takes the core's part of the capture there (its state and the SDRAM pages
that changed, `WindowAppendQ2`, kept apart in `ScrubWindow::core` until drained), the ESP's part stays on the replay's
thread. The load drains the feeder before anything else reads the core (a replay point, the end of the load).

### 13.2 Watched pages

The ESP's write watch (`EspAppHost::WatchWrites`, the one a recording hashes by, §6.3) runs during the window's replay
too, switched on for it when no recording holds it: a capture compares only the pages written since the capture
before (the others are the shadow's), not all 8.7 MB. A watch that answers "all" (a reset, too many host views)
falls back to the whole compare.

### 13.3 The engine's decode on four threads

`TimeTravelEngine::RestoreToMemory` gathers the pieces it decodes into memory first (skips, slots of the decoded copy,
the partial and device-restored pieces done there), then decodes them on a pool of four threads (the caller one of
them) once there are 64 or more: every piece has its own bytes, its own slot and its own `_inMemory` entry, so the
bytes and the work are those of the serial loop. A piece whose chain move failed and whose copy has no slot yet is
done after, on the caller's thread (only it grows the slot tables). `TTDPieceStore`'s count of links decoded is
atomic.

Only heavy configurations get the threads (owner, 2026-11-30): the session's memory regions hold 16 MB or more
(`kParallelRestoreBytes`; the VDAC4 with the ESP and the core's SDRAM, about 22 MB; a Pentagon, a TS-Conf or a Next
decodes on the caller's thread). The pool starts at the first restore that needs it and ends with the session
(`TimeTravelEngine::EndSession`: TTD switched off or reset, a machine change, a session of another configuration);
without TTD there is none. The Quake II core's thread (13.1) belongs to the session's VDAC4 serializer and ends with it
(`ReleaseModelPeripherals`). Test: `TimeTravelEngine_Test.RestoreThreadsOnlyForAHeavyConfigurationAndEndWithItsSession`.

### 13.4 Results (.20, headless; A/B runs interleaved, two of each)

| 300 random jumps | Median | Mean | p90 | Max |
|---|---|---|---|---|
| Master (50bff72e7) | 71-88 ms | 101-118 ms | 228-270 ms | 298-337 ms |
| 13.1 | 51-53 ms | 65-69 ms | 133-143 ms | 187-194 ms |
| 13.1 + 13.2 | 40 ms | 54-55 ms | 114-116 ms | 157-159 ms |
| 13.1 + 13.2 + 13.3 | 34-36 ms | 46-49 ms | 106-112 ms | 144-149 ms |

| Scrub and other machines | Master | Now |
|---|---|---|
| Quake II, 600 steps back: median / mean / max | 4.8 / 9.5 / 242 ms | 3.5 / 5.8 / 131 ms |
| Quake II, 150 steps forward: median / max | 9.8 / 44 ms | 6.8 / 21.5 ms |
| Pentagon, 300 random jumps: median / max (before the pool was limited to heavy configurations) | 1.7 / 2.1-2.3 ms | 1.4 / 1.8-1.9 ms |

Every jump and step exact. The rest of a jump is mostly the Xtensa CPU's replay (about 60 % of the seek thread):
a shorter span (K, §9.5) is the only way under it, at the history's cost. A profiler attaching to the process
(`sample`) stalls one seek for 6-7 s: an artifact of the measure, not of the seek.

## 14. FT812 seeks: tried and rejected (2026-11-30)

Metal Slug and DOOM steps cost 8-14 ms, most of it the compose of the FT812 picture (`ComposeDisplay`, §12). Four
ideas were built and measured; none is in the code. Do not repeat them without a new argument.

Profile of a Metal Slug step (14 ms on an idle host, `sample` on the seek thread): replay of the two machine frames
(Z80, SPI exchanges with the card, FT812 line drawing) about 53 %; `SeekToInternal` 17 %; device-state decode of the
checkpoint 14 %; `SaveLiveState` 11 %; `RestoreLiveState` 3 %. FT812 line drawing alone is about 14 % of the step.
The replay cannot be shortened: two whole FT812 frames are needed for an exact picture (`TTDLeadInFrames`).

| Idea | Result | Why it is not worth it |
|---|---|---|
| Picture cache: composed pixels, plane B and the card's presented metrics per (frame, T-state, target kind), 64 MB, cleared on every history change | Short back-and-forth (10 frames back, 10 forward, x20): step median 7.8 -> 2.2 ms, exact. Long one-way scrub: no gain | About 17 pictures of 3.7 MB fit, the LRU is thrashed by a scrub; +210 lines, two virtual methods on `ITTDDisplayParticipant`, seven clear sites, and a missed one serves a stale picture |
| Do not draw the first completed FT812 frame of a replay (`EveHostCard::Drawing`: the frame in flight at the checkpoint is thrown away anyway) | 0-0.5 ms over 4 interleaved A/B rounds, noise; exact 300/300 | The drawing runs on the renderer thread beside the emulation: nothing saved on the wall clock |
| Decode the changed pieces of one device's state on the restore pool (`ReadDeviceState`, heavy configurations) | No change over 4 interleaved rounds (osc10 median 23.3 vs 23.5 ms); exact 300/300 | The held pieces already skip unchanged ones; what is left is small |
| Faster `SaveLiveState` (not built) | Ceiling about 1.7 ms of 14 | The ESP and Q2 snapshots are variable-length sparse streams of mostly non-zero memory (copy-bound): a flat snapshot plus dirty pages is the cache's stale-state risk again |

Measuring notes: a shared host inflates the steps (22 ms at load average 40-60 against 14 ms idle): interleave A and
B and repeat. The data of the Metal Slug runs is the NAS package `MetalSlug-VDAC4-a036155-2026-11-30.zip`.

Open and not started: the Quake II rasterizer in the bomzh core (the steps of 3-6 ms and the jumps of 41-48 ms wait
on it), several scrub windows, a prefetch along the scrub direction. Each needs its own measurement first.
