# Status: TODO (reopened 2026-10-25)

The program was closed on 2026-10-16 and reopened by the owner on 2026-10-25 for the items of the Open list. Every `[ ]` item of the
log below was checked against the code, the tests and the git history on 2026-10-25: the stale ones are `[x]` with their evidence, what
remains of the rest is here.

## Open (verified 2026-10-25)

Planned, in this order:

- [x] zxnDDMA: the core version follows the variant (2026-11-30, owner's choice): `NEXT-DDMA` reports core 3.03.03 (NR #01 = #33, NR #0E = #03),
  the plain `NEXT` stays 3.02.03. `NextDdmaVariant_Test.TheCoreVersionFollowsTheVariant`
- [x] zxnDDMA: the SRAM read wait at 28 MHz follows the core (2026-11-12, measured on a board by the owner): core 3.02.03 (the plain `NEXT`)
  waits a clock on every CPU and DMA read of the SRAM (a DMA read with cycle length 2 takes 2 + 1), core 3.03 (`NEXT-DDMA`) on none (the
  Z80 at 28 MHz without the +1, a DMA read in its cycle length). `PortDecoder_Next::UpdateContention`, pinned by
  `NextDdmaVariant_Test.OnlyCore30203WaitsForTheSramAt28MHz`. Plan: `design-zxnddma.md` section 8
- [x] DMA against MAME (fc76bc07, 2026-11-19) and the RTL (2026-11-18): the IM2 DMA delay (NR #CC-#CE) now stops a running block at the
  next byte boundary (dma.vhd WRITE_4 -> START_DMA; the requests are latched at the DMA's clock, `NextInterruptSource::DmaDelayAt`), and
  the prescaler period is the RTL's, 32 N + 3 CPU clocks in continuous mode (POC 036 `dmaprescc` in GHDL: 152 clocks of 28 MHz at
  3.5 MHz, N = 4; 0 durations differ after the fix). Audit: `audit-dma-timing-2026-10-09.md` section "MAME and the RTL, 2026-11-18"
- [x] The DMA takes the bus inside an instruction (2026-11-19): the burst mode's next byte and the enable's first byte go at the T80's
  machine-cycle ends (`Z80NEngine` contention hook, `IMachineCycleEndTurn`, `Z80nCpuIdleLeft`), the burst wait with the +1 clock of the
  sampled BUSRQ. POC 036 `dmaprescb` / `dmaburst` / `dmaprescc` / `dmacont` on 48K / 128K / +3: 0 durations differ. `mod_player.nex`
  NEXT-DDMA 3 blocks ahead of NEXT: no SRAM wait at 28 MHz on core 3.03, the init is shorter (audit section "The bus inside an
  instruction, 2026-11-19")
- [x] zxnDDMA: the issue-dependent SRAM range (issue 2/4/5), history / report / automation planes for the new DMA state (2026-11-21):
  physical addresses wrap in the board's SRAM (`zxnddma.gde` 2.5: Issue 5 `#3FFFFF`, Issue 4 `#1FFFFF`, Issue 2 `#0FFFFF` or `#1FFFFF`
  with the expansion; `NextSramBytes`, `NextMemory::PhysicalAddressMask`), banks 5 / 7 stay the SRAM side through a wrapped address;
  `next_dma` gains `zxnddma` + `ddma` (flags, 22-bit addresses, 2D block, values, Layer 2 X,Y, SRAM range) on every plane, the `dma`
  history the same per block. `NextDdmaBoard_Test`, `NextDdmaReport_Test`; `design-zxnddma.md` section 9
- [x] Host hard reset on every plane (2026-11-12): `Reset()` is the board's soft reset, `Reset(true)` the power-on (boot ROM + firmware);
  CLI `reset hard`, Python `reset(hard=True)`, Lua `reset{hard = true}`, MCP `emulator_manage {action: reset, hard: true}`, REST / WebSocket
  `POST /reset {"hard": true}`, Qt Run > Hard Reset (Power Cycle); gdb stays soft. `design-boot-and-firmware.md` section 3
- [x] Soft reset keeps NextZXOS (2026-11-12, owner's board): the host `Reset()` keeps nr_03 and the boot ROM off (zxnext.vhd 4619-4628),
  NR #02 folds as the RTL's; `NextSkeleton_Test.HostResetIsSoftAndKeepsTheMachineType`
- [x] NR #22 / NR #C4 share the line and ULA interrupt enables (zxnext.vhd: one flop each; port #FF bit 6 is the ULA one): game.nex
  (hardware IM2 + line interrupt via NR #22) no longer halts forever. `NextInterrupts_Test.Nr22AndNrC4ShareTheLineAndUlaEnables`
- [x] The frame is the HDMI picture (2026-11-12): 360 x 288 doubled to 720 x 576, the 320 x 256 grid inside the outer border of
  zxula_timing.vhd (48K / 128K at (16, 16), Pentagon (20, 24); 60 Hz 240 lines, black above and below), the outer border the ULA's
  border or NR #4A. Layer images stay the 640 x 512 grid. Qt View > Scale: 1x = 360 x 295
- [x] NEXTREG writes in the port trace: the `NEXTREG` instruction (`ED 91` / `ED 92`) and the copper's MOVEs are no port cycles, so the
  generic port trace (`TraceControl`) shows nothing and a port breakpoint on #253B does not fire for them. The NextREG journal, `bnextreg`
  and the TTD journal have them already (done 2026-10-25: `PortDecoder::OnPortWriteWithoutBusCycle` gives the port breakpoints, the port
  access tracker and the port trace the instruction as `OUT #243B,reg` / `OUT #253B,value` at its pc, rule `PortTraceRule::kNoBusCycle`
  (252); tests `NextSkeleton_Test.NextRegInstructionIsInThePortTrace` / `PortBreakpointFiresOnNextReg`. The copper is no CPU: it stays in
  the NextREG journal and the `bcopper` breakpoints)
- [x] Contention: the Next's "previous hc cycle" phase (3-14 instead of 4-15) in `UlaContention::ComputeContentionDelay`, the +3 WAIT-line
  form (the +3 timing reuses the gate-array pattern), NR #08 bit 6 taking effect at hc(8) = 1 (zxnext.vhd 5822; ours at once) (done
  2026-10-25: NR #08 bit 6 waits for the end of the line's contention window (`UlaContention::LineWindowEndFrom`,
  `PortDecoder_Next::SetContentionDisabled`), the register reads the switch in effect (5906); test
  `NextSkeleton_Test.ContentionSwitchWaitsForTheLinesWindowToEnd`. No change for the other two, by the RTL: `zxula.vhd` 579-580 says the
  synchronous core decides one `hc` early (3-14) so that the CPU clock is held in the same cycles as the original's combinational OR
  (4-15): the clock the CPU sees is the same. The +3 `o_cpu_wait_n` (600) is low for `hc(3:0)` 15, 0, 3-14 of every cell: sampled at
  T2 and at each Tw, that gives the waits 7, 6, 5, 4, 3, 2, 1, 0 by phase, the shape of `gateArrayContentionPattern`)
- [x] Contention: settle `Chg8kBan` / `Chg8kB_2` (contention on: ~31 lines longer than MAME); needs a board measurement (the
  "targeted tests run on a real board" below) (done 2026-10-26 by the RTL instead of a board: POC 036 runs Z80 programs on the
  zxnext core in GHDL; `NEXTREG` from contended memory takes the RTL's T on all three timings (its extra T-states contended, fixed),
  so MAME is the one off. Five more fixes from the same runs: port contention by the high byte, the +3 WAIT window, the DMA hand-over,
  the DMA's port / idle contention, the +3 DMA's WAIT sampling; test `NextRtlTiming_Test.PinnedCasesTakeTheRtlsTime`)
- [x] DMA: memory reads without contention (`DirectReadFromZ80Memory`), the `dma_delay` tail through the RETI's ED prefix (im2_control.vhd
  238), the DMA interrupt pulse, bus arbitration with the expansion bus (done 2026-10-26: the DMA runs on the contended CPU clock
  (`z80dma` `clk_i = i_CLK_CPU`, the +3 wait through `dma_wait_n`, zxnext.vhd 1844), so `NextDma::Bus::contend` gives its memory cycles
  the CPU's waits; test `NextSkeleton_Test.DmaCyclesWaitOnContendedMemoryNotOnPorts`; 2026-10-26 by the RTL (POC 036): its port
  cycles take no port contention, only the address's).
  No change for the rest: the DMA steps between instructions (since 2026-11-19 a burst byte and the enable's first byte also at a
  machine-cycle end inside one, the in-service state lasting to the RETI's callback), and the tail ends with it as
  `NextInterruptSource::DmaDelay` (in service until the RETI) does; the `z80dma` of the core has no interrupt output (zxnext.vhd 1773:
  no int port), so there is no DMA interrupt pulse; the expansion bus has no devices, so nothing arbitrates with it)
- [x] DMA: the heights of the `dma` / `zilogDMA` border blocks are not measured (a board photo) (done 2026-10-26 by the RTL: POC 036
  `dmacont` / `dmaburst` / `zdmacont` / `dmapaper`, every write to #FE at the RTL's T, in the border and the paper)
- [x] Sprites: a write inside a pass lands before or after the whole pass (`ScreenNext::SpriteStateWillChange`), not at the sprite the
  engine is drawing (done 2026-10-26: `NextSprites::FillUntil` runs the engine to a clock and keeps where it stands; a write inside a pass
  runs it to the write with the state before it (`ScreenNext::AdvanceSpritePass`), the sprites after that point qualify with the new
  attributes and draw with the patterns and transparent index of then (sprites.vhd 971 compares each pixel as it is written); test
  `NextSpriteFill_Test.AMoveInsideAFillReachesTheSpritesNotYetDrawn`)
- [x] Ports: NR #8A (propagate the port decodes to the expansion bus) (done 2026-10-26: `PortDecoder_Next::SlotCardGate` gives the
  slot-built cards on the edge connector the RTL's view (zxnext.vhd 1886-1893, 2230-2242, 3471-3480): nothing while NR #80 bit 7 is off,
  a port of the board's own decode (`port_internal_response`, `PortDecoder_Next::InternalResponse`) reaches a card's /IORQ only when
  NR #8A propagates it, NR #80 bit 5 masks the rest, a read of #FE ANDs the connector's data in (NR #81 bit 6: the connector's alone for
  A7:A4 = 0); the DAC ports follow the bus's port enables NR #88; tests `NextExpansionBus_Test`)
- [ ] Ports: IORQULA from a card on the connector (zxnext.vhd 2242, `bus_iorq_ula`: a card that disables the ULA's #FE takes its reads
  and gets the cycle propagated); no card of the catalog drives it yet

Not planned yet:

- [ ] NR #8F memory mapping modes (Pentagon 512 / 1024 paging through #EFF7): stored only
- [ ] SPI flash on port #E7 (config mode, 16 MB, a `[NEXT] FlashFile=`): the select is decoded and ignored
- [x] The generic `DivMmcPaging` as a `divmmc` slot card (2026-11-21): the edge card `divmmc` on the 48K / 128K / +2A / +3
  (UnoDOS 3 shipped, esxDOS by the user's file), the CPLD's two-stage automap latch, reset = /RESET (the map stays, a hard reset
  clears it), TTD device `DivMmc` 77 + region `divmmc.ram`, `live` state in the slot report. The board has no ROM-3 condition
  (`divmmc.vhd`): the +2A/+3 ROM-3-only rule is the option `automap=rom3`; divide-divmmc-esxdos.md section 9, `DivMmcCard_Test`. The
  Next keeps its own
- [x] Border colour changes of the CPU (#FE) inside a line (2026-11-20): `ScreenNext::SetBorderColor` queues the place where the new
  colour reaches the output and the line is drawn once with its border in runs (2000 changes a frame: +3.3 %), by the rule POC 028 scenario 54 measured on the RTL (17 clocks after the CPU clock's falling edge, the
  next 8-pixel cell; the Pentagon timing at once); design-video-timing.md section 6a, `NextBorder*_Test`. The outer border around
  the grid and the Timex hi-res border do not change mid-line
- [ ] Sound: the AY through the standard stack's voicing and the `ym2149.vhd` volume table (NextAudio uses the generic AY levels); a test
  of the rendered levels of ABC / ACB / mono (NR #08 bit 5, NR #09 bits 7:5); PT3 players through NextZXOS, the demos' music phase against
  jnext, `zxnext_sfx` / DMA sample play
- [ ] CTC: the 2-clock start latency after a time-constant write
- [ ] Tests: an NR #02 hard reset returns to config mode with the boot ROM at 0 (RAM survives, as on the board); Z80N: a masked INT is not
  taken right after EI or between a DD / FD prefix (also DD DD) and its opcode
- [ ] Host M1 button (the Multiface NMI) in Qt and on the automation planes (`GenerateMultifaceNmi`; today only NR #02 bit 3)
- [x] Qt panels (2026-11-19): NextREG, MMU, Copper, Sprites, DMA, CTC / IM2 as tabs beside the PC history of the Embedded debugger
  (its right pane, always shown, Next tabs on a Next only; the PC history records while its tab is in front) and as side tabs of the eCat debugger (on a Next only); each renders the report the planes
  serve (`next_regs`, `next_mmu`, `next_copper`, `next_sprites`, `next_dma`, `next`'s `interrupts` / `ctc`), values changed since the
  last stop lit. The catalog lists `next-regs`, `next-mmu`, `next-copper`, `next-sprites` (Devices tab, `state devices`)
- [ ] Next-aware GDB wiring (DeZog DZRP is done)
- [x] Native `.snx` loader (2026-10-26): `LoaderSNA`'s SNX mode (48K = 49179 bytes; 128K = the banks `#7FFD` leaves, then private
  data, counted in the report and not loaded), `SnapshotLauncher` takes the Next for it, every surface lists `.snx`; the tests load
  the release `.snx` directly. With it: `NextRealBoard_Test` follows core 3.02.03 (NR #0A bit 2 reads 0; z80bltst is red under the
  T80N persona, green with the Zilog flags)
- [x] NEX saver (2026-10-26): `LoaderNex::Capture` / `SaveFile`, `SaveFormat::Nex` on the Next only (design-media-and-snapshots.md
  section 2); a saved file loads back into another Next, a refusal writes nothing
- [x] NextZXOS boot seek test (2026-10-26): `NextFirmware_Test.SeeksOverTheBootGiveTheLiveRunsState` records the boot ROM's card
  reads (60 frames; the long tier 1800, through the soft reset into the personality) and seeks back to sampled frames. The
  divergence harness now seeks to the live run's in-frame position: the Next's reset leaves z80.t at 3 and `Emulator::RunFrame` keeps
  that phase, so a frame-aligned seek compared a different instruction
- [x] requirements.md Q9 (TTD checkpoint now, UNS later), Q10 (disassembler, `unreal-asm`, DZRP know Z80N; GDB needs nothing) and
  Q12 (the T80N persona) closed 2026-10-26
- [x] The board variants (2026-10-26): `[NEXT] Board=issue2|issue4|issue5`, the machine variants `NEXT-KS1` / `NEXT-KS3`; NR #0F,
  the NR #10 core id rule, NR #11's seven Artix timings (two on Issue 2), NR #04's A21 on Issue 5, the DNA and the XADC behind NR
  #F0 / #F8-#FA on the Artix boards (research-variants.md section 4, `NextBoardIssue_Test`)
- [x] Media: the esxDOS-only mode (requirements.md Q11); refresh phases.md (2026-10-26: feature `esxdos`, `NextEsxDos`
  serves the API on the SD card's FAT volume without the firmware, esxdos-and-sd.md section 5a, `*NextEsxDos*` tests;
  phases.md carries a status line, stale notes removed)
- [x] Reference compares (2026-11-20): the NextZXOS welcome-screen border matches jnext's headless reference pixel for pixel
  (`(182, 182, 182)`, palette entry 23; bright / flash have no part in a plain border, zxula.vhd 419 / 471), the wiki pages and the
  manual ([research-reference-compares.md](research-reference-compares.md)), the full ZEsarUX `tbblue.c` diff
  ([research-zesarux-tbblue-diff.md](research-zesarux-tbblue-diff.md)). Bug candidates, each against the VHDL, #8-#11 fixed 2026-11-20:
- [x] NextREG read-back of narrow and unknown registers follows the VHDL mux (zxnext.vhd 5881-6285; tbblue diff #1): `kReadMasks` in nextboard.cpp; the stored byte keeps every bit
- [x] NR #22 bit 7 reads the INT pulse (zxnext.vhd 5991; tbblue diff #2, reference compares #2): pulse mode (the hardware-mode ULA exception, zxnext.vhd 1962, is not modelled)
- [x] NR #C0 bits 2:1 read the CPU's IM mode (zxnext.vhd 6229; tbblue diff #3)
- [x] NR #02 bits 3:2 kept when NR #06 refuses the NMI (zxnext.vhd 2090, 3843; tbblue diff #4): set when the cause is accepted (`NmiAcceptsCause`)
- [x] NR #20 generates interrupts (im2_peripheral.vhd 186-192; tbblue diff #5): whatever the enables
- [x] Interrupt status set for a disabled source and in pulse mode (im2_peripheral.vhd 160; tbblue diff #6): `_status`; #C8-#CA clear the status only, not a pending request (zxnext.vhd 1952)
- [x] Boot ROM window 8K mirrored at #2000, writes to SRAM (zxnext.vhd 3199-3204; tbblue diff #7): reads of slots 0-1, writes keep the decode
- [x] Copper mode 11 restarts at cvc 0, not at the paper top with NR #64 (copper.vhd 80; tbblue diff #8): `NextCopper::RestartClock`, NR #64 lines before the paper
- [x] Blend modes 110 / 111 and the stencil use the full 3-bit blue (zxnext.vhd 7286-7341; tbblue diff #9): the compositor and the pixel inspector
- [x] Blend source 00 keeps the ULA mix when NR #68 bit 7 disables the ULA (zxnext.vhd 7100; tbblue diff #10): the VHDL is unambiguous (ula_en only in ula_transparent and the stencil select); a board check is still welcome
- [x] ULANext full-ink paper / border is the NR #4A colour, not transparent (zxula.vhd 500-525; tbblue diff #11): an opaque ULA pixel, transparent only when NR #4A = NR #14; the paper of a non-solid mask too
- [x] Banks 5 and 7 exist twice: MMU pages #0A / #0B / #0E reach the BRAM, Layer 2 and the #123B / NR #04 mappings the SRAM
  (zxnext.vhd 2961, 3039-3063, 3077; reference compares bug A): `NextMemory::SramTwin`, saved in the `NextSystemArea` blob
- [x] A/B benchmarks: the N2 `Read/WriteDebugEffects` Debug lean (+0.8 %) on a quiet machine, the N3c changes (2026-11-20, 20
  interleaved rounds + A/A: N2 cost the classic Debug frames +1.2 % (48K +2.5 %), N3b none; on master the out-of-line
  `ReadDebugEffects` cost 2-5 %, now forced inline into `MemoryReadDebug`: Debug -2.9 %, Fast unchanged;
  [ab-n2-n3c-2026-11-20.md](ab-n2-n3c-2026-11-20.md))
- [x] The `NextState` golden: `testdata/slots/fitted-devices.txt` pinned `62:<size>`, so every Next state change regenerated it; now
  presence only (`62:var`, 2026-11-20), the layout guarded by the image version and `ttdnextstate_test.cpp` (design-ttd.md section 3)
- [x] The NextZXOS Browser navigation is written twice (tools/machines/next/browser-drive/drive.py, `NexBrowserRun_Test`): one shared data
  file. Three copies (browser-drive, `regress.py`, `NexBrowserRun_Test`) now read `testdata/machines/zxnext/browser-navigation.json`
  (keys, frames, seconds, idle `#0C8F`, the order, the search rule, the run steps per extension); regress pictures unchanged
- [ ] SPED (the distribution's editor / assembler): blocked, no format documentation

## History (closed 2026-10-16)

**The ZX Spectrum Next program is closed by the owner's decision of 2026-10-16.** `NEXT` is a creatable machine that boots the real firmware
chain (boot ROM, `TBBLUE.FW`, NextZXOS) and runs NEX programs; the Z80N, memory and MMU, the five video layers with the copper, the DMA, the
sound, the UARTs with the ESP and the NextPi supervisor peers, the DivMMC, Multiface, I2C, the mouse, ULA+, Radastan and the Pi header are
modelled from the RTL (core 3.02.03), with TTD, the debugger and every automation surface, and the pixel-level copper timing measured on the
RTL simulated whole (POC 028 / 029). The index of what was found and measured: [findings-2026-10-12-uart-esp-copper-d2.md](findings-2026-10-12-uart-esp-copper-d2.md),
[copper-picture-latency-2026-10-12.md](copper-picture-latency-2026-10-12.md).

**Closed without doing, on purpose** (the `[ ]` items below that remain open are of these kinds and are not planned): the ESP ROM-bootloader /
SLIP flasher and an I2S player for the Pi (physical protocols with nothing to talk to: if real players appear they are emulated by what they
do, not by their wire protocol), recording the layer planes at 320 (measured worse, design-layer-capture.md section 10), hardware probe
programs that need a board ([2026-10-08-zx-next-hardware-poc](../2026-10-08-zx-next-hardware-poc/README.md): written, never run), and the
older N-series wish-list items nobody asked for.

---


ZX Spectrum Next (`NEXT`): designed 2026-10-07; N1, N2 (skeleton), P1-P4 done 2026-10-08 on branch `zx-next`. Plan:
[phases.md](phases.md) (N0-N12, P1-P4). `NEXT` is creatable as the bare personality (128K board, user ROMs) and boots the
real firmware chain; no Next video, audio, DMA or DivMMC yet.

## Done
- [x] Design documents: requirements, architecture, core, CPU, peripherals, video timing, boot, media/snapshots, TTD, automation, tests, roms, research
- [x] Opcode, register and port tables read from MAME and ZXSpectrumNextTests

## N1 status (2026-10-08)
- [x] Library `core/src/3rdparty/unreal-next-z80/` (fork script, README, CMake glob, notices row); tests in `core/tests/3rdparty/unreal-next-z80/`
- [x] The V1 `Z80N` / `Z80Nc2` real-board programs on a bare host (acceptance) and the FUSE vectors, both in core-tests (`UNREAL_NEXT_TESTS`)
- [x] A/B benchmark of a non-Next machine (2026-10-08): A = `32b0dccd1`, B = `06bebbcbd` (the library, its CMake glob, the disassembler mode), `BM_HostFrame_*` (26 benchmarks: 48K, Pentagon, Scorpion, Profi, ATM, TSConf, Sprinter, NeoGS; fast and debug), rounds A B A B A B B A B A, CPU time. Host load 10-21 (above the guideline's 12 in most rounds). Mean of the 130 paired differences -0.08 %, 53 of 130 positive; per benchmark the mean is within +-1.3 % and the minimum of ten runs within +-1.2 %, with signs mixed in both orders: no change, as expected (the library is a separate target no machine calls)
- [x] A/B benchmark of non-Next machines at the N2 registration (2026-10-08): A = `3082b81e8`, B = N2 working tree (`Read/WriteDebugEffects` extracted from `MemoryReadDebug`/`MemoryWriteDebug`, `ModelMemoryInterface` in `SelectMemoryInterface`), `BM_HostFrame_*` (26 benchmarks), rounds A B A B A B B A B A, CPU time, host load 9-29 (above the guideline's 12 in most rounds). Mean over benchmarks of the per-benchmark mean ratio +0.20 %, range -1.9 % .. +1.6 %; the Debug variants lean positive (about +0.8 %), the Fast ones are centred on zero: within the noise of this load, but the Debug lean is worth a quiet-machine repeat if the extracted bookkeeping calls are not inlined
- [x] Debugger disassembler: opt-in `SetZ80nMode()`, 29 instructions with the table's sizes and T-states, `OF_BIGENDIAN` for `push nn`
- [x] `unreal-asm` Z80N mode (2026-10-08): sjasmplus frontend (`DEVICE ZXSPECTRUMNEXT` / `OPT --zxnext` / `zxasm convert --z80n`), sizes in the layout module, z80asm (`-mz80n`) and pasmo (bytes) output; the 31 programs of ZXSpectrumNextTests built through sjasmplus -> unreal-asm -> sjasmplus give the same files (`tools/verification/unreal-asm/checks/z80ncheck.py`); all 29 instructions give the same bytes in sjasmplus, z80asm and pasmo form
- [x] Assemblers that take the Next (2026-10-08): the matrix of 29 instructions across sjasmplus, z80asm, zasm, FantASM, the pasmo forks; frontends for pasmo, z80asm, zasm, FantASM, zmac, rasm, Specasm (.s), Odin (.odn) and Zeus on the Next (+3DOS): [research-modern-assemblers.md](../2026-10-05-unreal-asm/research-modern-assemblers.md)
- [x] SPED (Next distribution editor / assembler) and the closed tools: no format documentation here (verified 2026-10-25: blocked, no format documentation and no tool to run; see Open list)
- [x] The engine adapter `Z80NEngine` (N2)

## N2 status (2026-10-08, committed `b1ee206c7`)
- [x] `NextMemory` (8x8K slot table, offsets), `Memory::ModelMemoryInterface`, `NextBoard` (NR #00-#04, #07, #50-#57), `PortDecoder_Next` (#7FFD/#1FFD/#DFFD, #243B/#253B), model plumbing, `data/configs/next`, `data/rom/next.rom`
- [x] `next_regs` / `next_mmu` reports on all surfaces and recipe v0 (verified 2026-10-25: done, WebAPI `state/next/regs` / `state/next/mmu`, MCP `next_regs` / `next_mmu`, CLI, Lua, Python, `.recipe/machines/next.md`)
- [x] Contention for 48K timing (N3); quiet-machine repeat of the A/B if the Debug lean (+0.8 %) matters (verified 2026-10-25: 48K contention done (bank 5 per 8K slot, b93fe36ac); the A/B repeat is in the Open list)

## P2-P4 status (2026-10-08)
- [x] P2 memory-model micro-benchmark ([PoC 024](../../../tools/poc/025-next-memory-model/README.md)): D6 confirmed
- [x] P3 boot chain (`f63eb2684`): the real boot ROM -> `TBBLUE.FW` from a FAT16 card -> the golden NextREG sequence -> soft reset into the personality ROM; `NextFirmware_Test` runs on `testdata/machines/zxnext/card`
- [x] P3 left: SPI flash (the firmware's core-version read passes only because NR #01/#0E answer 3.02.03), DivMMC automap on the Next, keyboard-driven menu (verified 2026-10-25: DivMMC automap and the keyboard menu done (`NextFirmware_Test.NextZxosMainMenuIsDrawn`); SPI flash in the Open list)
- [x] P4 `DivMmcPaging` + UnoDOS 3.141 on the 48K machine (`DivMmcUnoDos_Test`)
- [x] P4 left: TTD blob for the device, the `divmmc` slot card, reset of the device with the machine, the "ROM 3 only" automap condition of the +2A/+3, the Next backend over the slot table (N9) (verified 2026-10-25: the Next backend and its TTD blob done; the generic `divmmc` card in the Open list)

## N3 status (2026-10-08, uncommitted)
- [x] N3a: NR #07 CPU speed (`hw_turbo_ratio`, 3.5-28 MHz, applied at the frame boundary), NR #03 machine type + frame family (48K / 128K / +3 / Pentagon, applied at the frame end through `EmulatorState::ula_timing_class` and the screen's per-frame mode detection), paging ports by machine type (48K none, 128K/Pentagon no #1FFD), SPI byte time in base units at any speed
- [x] N3b (uncommitted): memory contention per frame family at 3.5 MHz only, from NR #03 timing, NR #07 and NR #08 bit 6: 8K-slot flags in `NextMemory` (banks 0-7; 48K bank 5, 128K odd banks, +3 banks 4-7, Pentagon none), contended slot interfaces, `Memory::ModelMemoryInterface(debug, contended)`, `RefreshSlotContention` virtual, `EmulatorState::hw_contention_disabled`; +3 uses the gate-array pattern. Tests in `NextSkeleton_Test`
- [x] N3b left: the Next's "previous hc cycle" phase (3-14 instead of 4-15), port contention by the 8K slot of the address high byte (the 16K flags are the OR of the halves), floating bus, the +3 WAIT-line form (verified 2026-10-25: per-8K port contention (92c2130eb) and the floating bus (`N2OnlyPortFFAndThePlus3PortDriveTheFloatingBus`) done; the previous-hc phase and the +3 WAIT form in the Open list)
- [x] N3c: 60 Hz (needs the 264-line raster, N6), NR table complete (reads/writes/reset values), line interrupt and `NextInterruptSource` pulse mode, NR #22/#23, timing tests of ZXSpectrumNextTests, A/B benchmark (verified 2026-10-25: 60 Hz, the NR table, pulse mode, line interrupt, NR #22/#23 and the timing programs done; the A/B and Chg8kBan in the Open list)

## N3c / N5 / N9 start (2026-10-09, uncommitted)
- [x] `NextInterruptSource`: pulse mode (ULA + line, NR #22/#23), hardware IM2 mode (14 sources, NR #C0 vector/mode, #C4-#C6 enables, #C8-#CA status/clear, RETI, nesting)
- [x] `NextCtc` (4 channels, 28 MHz, /16 /256, chain, counter mode) and `NextI2c` + DS1307 (ports #103B/#113B)
- [x] NR #8E (paging ports in one register), NR #01/#0E core version, NR #B8-#BB reset values
- [x] `NextDivMmc`: #E3, automap by NR #B8-#BB and #0A bit 4 on the M1 hook, the memory view in `NextMemory` (DivMMC ROM = system page 4, RAM banks = pages 8-15)
- [x] NR table from `registers.txt` (distribution docs, `documents/nextzxos-distribution-docs/extra-hw/io-port-system/`) as data: the rest of the registers, alt ROM NR #8C, mapping modes NR #8F (verified 2026-10-25: the table is data (gen-nextreg-table.py), NR #8C done; NR #8F in the Open list)
- [x] The personality ROM with the full card (TBBLUE.FW + nextzxos + sys + dot): runs through palette, layer clip and esxDOS calls (`RST 8`), then loops: first diff against a reference emulator from the co-simulation tooling (agent task, tools/machines/next/cosim) (verified 2026-10-25: done, the full chain reaches the NextZXOS main menu, cosim tooling in tools/machines/next/cosim)
- [x] (UART: done, see D1 below), DMA, NMI button / stackless NMI, Multiface (verified 2026-10-25: done (nextdma.cpp, the DRIVE NMI d5e70b4e1, stackless NMI and Multiface 857e49c09))

## A4 reached (2026-10-09): the NextZXOS main menu
- [x] The real chain (boot ROM -> TBBLUE.FW -> personality ROM -> NextZXOS) on `testdata/machines/zxnext/card` reaches the
  "Welcome to NextZXOS!" screen and, after SPACE, the main menu (Browser, Command Line, NextBASIC, Calculator, Guide, More...,
  1792K, the DS1307 date): `NextFirmware_Test.NextZxosMainMenuIsDrawn` (golden = the 6912 bytes of the ULA screen, checked
  by eye against the jnext screenshot). The ZX renderer already draws it (the OS uses the standard ULA screen);
  picture: [img/nextzxos-main-menu.png](img/nextzxos-main-menu.png). Border colour and the Next's own layers are N6/N7.

## N6a (2026-10-09): the Next picture
- [x] `NextVideoRenderer` (ULA standard / Timex hi-colour / hi-res / ULANext, LoRes, Layer 2 at 256x192 / 320x256 / 640x256 with scroll, clip and palette offset, 9-bit palettes, global transparency, layer order SLU...ULS, Layer 2 priority colours, fallback colour) and `ScreenNext` (mode `M_NEXT`, a 640x512 frame = the 320x256 grid at two sub-pixels with every line twice, drawn line by line; the beam is the ZX family of NR #03); `[NEXT] SdCard` (folder or image) and `[ROM] NEXTBOOT` make the machine boot the real chain in the app; Qt machine menu entry
- [x] N6b: sprites, tilemap, copper, blend modes (N7); border stripes inside a line; ULA+ and Radastan (done, D2); the Layer 2 CPU mapping of port #123B (read / write windows, shadow bank); ULA half-pixel scroll (verified 2026-10-25: sprites, tilemap, copper, blend, ULA+, Radastan, the #123B mapping and the half-pixel scroll done; border changes of the CPU inside a line in the Open list)
- [x] The Next border colour of the welcome screen (grey = the palette's paper entry of the border) is drawn; the bright-border and flash details are not compared with a reference yet (verified 2026-10-25: hi-res bright border and ULANext checked against the board; the welcome-screen border compare in the Open list)

## NEX loader (2026-10-09)
- [x] `loaders/nex/LoaderNex` (V1.0-V1.3 sizes: palette / screen blocks skipped by flags, banks in file order 5,2,0,1,3,4,6.., entry bank in slot 3, border, SP, PC); 3 synthetic tests + `UNREAL_NEX=<file>` bring-up run (frame.rgba)
- [x] First check: `tilemap/tm.nex` on jnext shows the tilemap; ours shows the ULA only - the tilemap is N7. Reference screenshots: `jnext --headless --silent --sdcard cosim-cards/full.img --sdcard-readonly --delayed-screenshot f.png --delayed-screenshot-frames N file.nex` (verified 2026-10-25: done, closed by the tm.nex comparison with jnext below)

## N7a (2026-10-09): tilemap
- [x] `NextVideoRenderer::TilemapLine`: 40 / 80 columns, 8 / 16-bit map entries (NR #6B bit 5), text mode, 512 mode, x / y mirror, rotate, palette offset, per-tile "ULA over", NR #6B bit 0 (ULA on top), index transparency NR #4C, scroll NR #2F-#31, clip window 3, bank 5 / 7 bases NR #6E / #6F; the ULA and the tilemap merge into one layer before Layer 2 (the stencil mode NR #68 bit 0 is not done)
- [x] `tilemap/tm.nex` on jnext vs ours: identical but the ULA normal-colour level (jnext 6/7, ours 5/7 = the firmware's `DefaultPalette` 0xB6 etc., nexload.asm:728) - jnext deviates, ours follows the firmware
- Bring-up lesson: a turbo frame is not drawn (the picture comes from the beam passing), so frame comparisons run without turbo

## N7b (2026-10-09): sprites, copper, NEX loader screens
- [x] `NextSprites` (128 x 5 attribute bytes, 16K patterns, ports #303B / #57 / #5B, NR #34-#39 / #75-#79 with the tie bit, 8 / 4-bit patterns, mirror / rotate / scale, composite and unified relative sprites, collision and too-many flags from a 1792-cycle line budget (estimate), zero-on-top, over-border + clip) and the three-layer order SLU..ULS with the border exception
- [x] `NextCopper` (NR #60-#64, 28 MHz, paper-relative raster, mode 11 restart, vertical offset); `ScreenNext` runs it to each line's paper start, so MOVEs show from the line they are in
- [x] NEX loader: nexload's register reset (palettes, clips, transparency, priorities), loading screens (Layer 2 banks 9-11, ULA, LoRes, HiRes, HiColour, V1.3 big Layer 2) with their display modes
- [x] `tools/machines/next/cosim/nexcmp.sh <file.nex> [frames]` runs a NEX on jnext and on us and counts pixels differing by more than 40 per channel; `nexside.sh` makes a side-by-side. Over the 125 NEX files of the collection: 37 identical, ~25 within 1000 px; the rest = blend modes, stencil, tilemap/Layer 2 CPU windows, port #123B mapping, timing-dependent demos, V1.3 files (jnext needs --experimental-nex-v1.3)
- Known divergence: jnext shows the global-transparency colour in places where the real nexload leaves a black ULA entry (index 24 = 0x00 after the register reset); ours follows nexload.asm

## N8 (2026-10-09): DMA
- [x] `NextDma`: WR0-WR6 sequencer, ports #6B (zxnDMA) and #0B (Z80-DMA compatible), memory / I/O ports with increment / decrement / fixed, continuous and burst modes, prescaler (875 kHz steps in 28 MHz clocks), auto restart, read mask and read sequence; `PortDecoder_Next::StepDma` runs between instructions and holds the CPU (two clocks per byte) until the block is done or a prescaler wait releases the bus
- [x] Not yet: the exact per-byte timing (2-4 clocks by the port timing bytes, contention on the read), DMA-on-interrupt (done: `NextInterruptSource::DmaDelay`, checked 2026-10-13 against im2_device.vhd `o_dma_int = state /= S_0 and enable` and the NR #CC-#CE bit map of zxnext.vhd 1957; only the few-clock tail through the RETI's ED prefix (`dma_delay`, im2_control.vhd 238) is not modelled), NR #82 / #85 port gates (done), the pulse of the DMA interrupt, bus arbitration with the expansion bus (verified 2026-10-25: per-byte timing and DMA-on-interrupt done; the read contention, the RETI tail, the interrupt pulse and bus arbitration in the Open list)
- jnext comparison: DMAFill, zxnext_dma_sample, test03sprite identical; DMACopy / LDIRCopy 6932 px (a timing screen)

## N7c (2026-10-09): ULA clip, stencil, blend modes
- [x] ULA clip window (NR #1A; the border beside it was cleared here until 2026-10-12, the RTL never clips the border: see "Timex hi-res" below), NR #68 bit 0 stencil, NR #15 modes 110 / 111 (additive / subtractive Layer 2 + ULA / tilemap by the blend bits NR #68 6:5); test04tilemap, test10tilemapper, stencil_test now identical to jnext
- Open in the NEX hunt (jnext differs from the VHDL or the case is a moving picture): Layer 2 320x256 default clip (VHDL 191, jnext shows 255), animated demos (frame phase), uninitialised-RAM noise screens (tmHiRes, tmHiCol), timing screens (DMACopy, LDIRCopy, contention_test, floating_bus_test), V1.3 files

## Cross-check against ZEsarUX (2026-10-09, owner: jnext alone is not trustworthy)
`REF=zesarux tools/machines/next/cosim/nexcmp.sh file.nex 250` runs the same NEX on the patched ZEsarUX (`nexzesarux.sh`; its 704x608 window cropped to our 640x512 grid at (32,48), calibrated on tm.nex = 0 px). Over the 125 NEX files of the collection, ours is pixel-identical (<= 2000 px) to ZEsarUX on 42 and to jnext on 46; 28 agree with both. The points where jnext and the VHDL part ways:
- ULA normal colour level: ZEsarUX (0,182,182) = ours = the firmware `DefaultPalette` (0xB6); jnext 219 is the outlier
- Layer 2 320x256 default clip y2 = 191: ZEsarUX clips at 192 rows with the ULA below, like ours; jnext shows 256 rows
- show512: ZEsarUX black background = ours; jnext magenta
- DMACopy, LDIRCopy, contention_test, bbcbasic, palette_demo, tilemap_demo, tmNoStart, hott, empty, preserveNextRegs: ZEsarUX = ours exactly, jnext differs
- plotit-lite and beast need the real system under them: a NEX is loaded by NextZXOS, so DivMMC / esxDOS API, the 48K ROM and system variables are there. `UNREAL_NEX_BOOT=<card>` boots the chain to the main menu first, then loads (the loader also leaves HALT); beast then matches ZEsarUX and jnext, plotit-lite runs its UI
- Open where ZEsarUX differs from ours and jnext agrees with ours (loading screens of V1.1 files, a few demos): beanbros, TX-1696, lom, tmLoRes, bloaters, revivalsurvival - ZEsarUX's own NEX loader, not a video difference to chase

## N4 (2026-10-09): audio, a Next-specific device
- [x] `NextAudio` (core/src/emulator/sound/nextaudio.{h,cpp}): three AY / YM chips with chip select and pan through #FFFD (bit 7 + bits 4:2 = 111, chip bits 1:0, pan 6:5), ACB / mono per chip (NR #08 bit 5, NR #09 7:5), AY / YM (NR #06), turbosound enable (NR #08 bit 1); the four-channel DAC on every port of the VHDL (#1F #0F #4F #5F, #F1 #F3 #F9 #FB, #3F, #DF, #B3; gated by NR #84) and the NR #2C / #2D / #2E mirrors; generators on the AY clock (a tick per 16 base T-states, any CPU speed), levels per tick resampled to the frame; a model audio source in the mixer (one row "Next audio"); `ay-socket = none` in the Next config so the 128K TurboSound is not fitted
- [x] Calibrated against the VHDL and jnext (`tools/machines/next/cosim/nexaudio.sh file.nex frames outdir` -> ours.wav / jnext.wav + spectra; test programs from `mknexsound.py`: ay3, pan, dac, mix, ear, mic): the per-chip stereo law of turbosound.vhd (ABC left = A+B, right = B+C; ACB left = A+C; mono = A+B+C on both; pan bits), 13-bit PCM x4, DAC (v-128) x 16 per channel, a 10 Hz high-pass for the DC; AC rms of ay3 873/873, pan 712/712, dac 1168/1171 and 292/293 against jnext. The beeper runs at the Next's levels (EAR 2048, MIC 512 of 32768, `Beeper::setDacLevels`) and leaves the mix with NR #06 bit 6 + NR #08 bit 4. `AudioStateFields` gives the AY registers, pans and DAC values (/state/audio/covox report)
- [x] Not yet: I2S, the AY chain / voicing of the standard sound stack (the device mixes plainly, one mixer row), TTD blob, PT3 players through NextZXOS (need the OS programs), the demos' music phase against jnext (night-knight 99 vs 218 AC rms, santaspressie 351 vs 454, ScrollNutter 379 vs 442: same order, timing of the music differs), `zxnext_sfx` / DMA sample play need keys (verified 2026-10-25: TTD blob and the four mixer rows done; the AY voicing and the music checks in the Open list (I2S: closed on purpose))

## Layer 2 CPU mapping (port #123B), 2026-10-09
- [x] `NextMemory::Layer2View`: bits 2:0 / 3 / 7:6 and the offset write (bit 4), the 16K banks of Layer 2 replace #0000-#3FFF (or #0000-#BFFF for segment 3) for reads and / or writes below the DivMMC and above the MMU; NR #12 / #13 refresh it

## unreal-qt opens NEX files (2026-10-09)
- [x] `.nex` is a program of the Next like `.spg` is of TS-Conf: `Emulator::LoadSnapshot` (LoaderNex), `SnapshotLauncher::NeedOf` (model NEXT, 2048K, program only), media classification, the Qt file dialog / drag and drop / command line (`unreal-qt file.nex` starts the Next and runs it), `FileManager` category. Shown in the running app: `tm.nex` (img/unreal-qt-next-tilemap.png) and `scratch/soundnex/ay3.nex` - the master mix of the app measured through the automation (`audio_capture`): left rms 0.0266 = the 873 / 32768 of the test run, right silent (A channels are left in ABC), dominant 874 Hz; `/state/audio/covox` shows the three AYs' registers. The bare machine has no NextZXOS: programs that call the esxDOS API need `[NEXT] SdCard` and the boot to the menu first
- Known: the generic video report of the app says 512x384 for the Next

## Real-board suite V1 on the whole machine (2026-10-09)
The 35 programs of `ZXSpectrumNextTests/release` (48K snapshots, results checked on real boards, photos in the repo) run on the NEXT machine with the state NextZXOS leaves (`#7FFD` = #30, core id 0, ULA palette of the 16 defaults); the same files on ZEsarUX are the second reference (`scratch/v1run.sh`-style loop: bring-up `UNREAL_NEX=<file.snx>`, `UNREAL_NEX_KEYS`). `NextRealBoard_Test` (UNREAL_NEXT_TESTS) pins what is decided:
- [x] NextReg_defaults: no red cell (was 6): NR #08 bit 7 reads the inverse of the #7FFD lock (and writing 1 unlocks), NR #09 bit 3 reads 0, NR #6E / #6F bit 6 reads 0 and reset to #2C / #0C, ULA palette entries 32-255 repeat the 16 defaults after the firmware; core id 0 after the boot
- [x] NextReg_defaults "error cell #2C" (2026-11-21) was the checker, not the register: since the 720 x 576 HDMI frame (7f23574ca) the paper starts at (96, 96), and `run-all.py` / `NextRealBoard_Test` still sampled the 640 x 512 grid (paper at 64), two cells up and left, so the red #0A cell read as #2C. NR #2C / #2D / #2E themselves are bright cyan like the board (the program writes #7F and does not test the read back; the read is the Pi's I2S sample, zxnext.vhd 6006-6015). The one red cell is #0A by the VHDL: the program (3.1.5) writes #07 and expects #07, 3.02.03 reads bit 2 as 0 (zxnext.vhd 5912), the LOG shows `03 0A`. Both checkers take the paper origin from the frame (NextPictureWindow::Origin) and expect #0A; tests `NextRealBoard_Test.GridCellIsSampledAtThePaperOfTheHdmiFrame`, `DacMirrorsReadTheI2sSampleNotTheWrite`
- [x] NextReg #69: 10 of 10 (was 7): bit 6 is bit 3 of #7FFD (shadow screen) both ways, the video state follows the copper per line
- [x] Z80N: all rows OK at 28 MHz (also `!Z80Nc2`)
- [x] LayersMixingHiRes: Timex hi-res attribute = bright | paper << 3 | ink through ULANext, border = paper colour
- [x] Copper at pixel resolution inside a line (Copper.snx flags as on the board photo): the pixels before a MOVE are drawn with the state before it; CPU video register writes flush the picture first
- [x] The line counter of NR #1E / #1F and the line interrupt is the copper's cvc: 0 at the paper's first line and at the ULA pixel counter zero, plus NR #64 (was counted from the frame's vc 0): linesIRQ 2724 -> 300 px against ZEsarUX, LmixLoRs and LmxHiRes identical, L2Colour identical
- [x] LoRes keeps the ULA border (a transparent-white border is the pink fallback, as the board shows); ULANext attributes do not flash (LmxHiCol now equals its expected miniatures and the board photo)
- [x] UlaScrol (after the animation: green border, clip, as the board photo and MAME), Ula_Pal (border stripes and both palettes as MAME), SprDelay (structure as the board photo; the single-line sprite is shorter than on the board), DMA: zilogDMA's hex read-back lines equal the board's (`3A3A1A03042A...`, status bit 0 never set on the core), per-byte timing from the port timing bytes (borders flash at 4T per byte)
- [x] Open: Chg8kBan / Chg8kB_2 (green border ends ~31 lines after MAME's: contention of the NEXTREG fetches), dma / zilogDMA border blocks (heights not measured), SprDelay (the sprite renderer's delay), int_skip (ours OK, ZEsarUX ERR: ours follows the readme) (verified 2026-10-25: SprDelay (matches MAME) and int_skip settled; Chg8kBan and the DMA border heights in the Open list)
- [x] z80bltst: the red INIR / INDR rows were **our Next not having the Kempston port**: the program reads port #1F for its INxR case 1 and our #1F answered the floating bus (FF / 55 / 1F) instead of 0; with `#1F` = 0 (the joystick built into the board, zxnext.vhd port_1f_lsb) every row is green like the board (with the Zilog flags; since the T80N persona of core 3.02.03 the Next's own CPU shows them red,
  `BlockInstructionFlagsInterruptedByImTwoAreTheT80sOnTheNext`). (First written up here as "a defect of the common Z80 core" - wrong: the classic models have no Kempston, the program is not meant to run there; ZEXALL / the other core tests do not exercise interrupted block instructions, so they could not have shown it either way)
- A NEX / SNA is loaded by NextZXOS with the 48K snapshot's `#7FFD` locked: nothing in the machine model is a 48K type lock (the VHDL: lock = bit 5 of #7FFD)

## Found while running NextZXOS in unreal-qt (2026-10-09)
- [x] The status bar's 28 MHz in the NextZXOS menu, Browser and editor is **right**: the NextZXOS guide (`guides/NextZXOS.gde`, "NMI Menu") says the OS runs at 28 MHz when it can; the "3.5MHz >" on the menu's first line is the speed it gives the user's programs. NR #07 reads `#33` there and the WebAPI shows it: `GET /state/next` (`machine.cpu_clock_hz`, `speed_ratio`), `/state/next/regs`
- [x] NMI = the DRIVE button: NR #06 bit 4 + the DivMMC button latch at the `#0066` fetch; on NextZXOS it opens the Browser, as the board's Drive button does
- [x] **Multiface** (`NextMultiface`: NMI by NR #02 bit 3 / the M1 button, ROM + RAM at #0000-#3FFF from the #0066 fetch to the RETN, the enable / disable ports by NR #0A bits 7:6, invisible / mode rules of multiface.vhd) - found because **NextZXOS starts every snapshot with it** (`SPECTRUM`, `.sna` / `.z80` / `.snx` from the Browser): they showed a black screen. Five gaps stood behind it, each found with the NextREG journal and the Browser driver: RETN did not leave the DivMMC automap; NR #02 always read "power on" (NextZXOS restarts with a soft reset and reads it); NR #02 bit 2 / 3 did not generate the NMIs; **the stackless NMI (NR #C0 bit 3) was not wired** (the library had it, the engine did not install it: NR #C2 / #C3 never got the return address); the DivMMC automap stayed active while the Multiface memory was in (the board's `sram_pre_override` is "000" there). The snapshot start: Multiface ROM sets NR #C2/#C3 = #2313, a `RET` of the 48K ROM, and `RETN` pops the snapshot's PC from its stack
- [x] The host's NMI action is the DRIVE button; an M1-button action (the NMI menu of the guide) needs a Qt / API entry: `GenerateMultifaceNmi` is there, the NR #02 route works (verified 2026-10-25: still open, moved to the Open list)
- [x] **NEXTREG instructions and copper writes were invisible to the port trace, port breakpoints and the TTD I/O journal**: the NextREG write journal ([design-nextreg-journal.md](design-nextreg-journal.md)) is on every plane (WebAPI + OpenAPI, MCP `inspect_state next_reg_journal`, CLI `state next journal`, Lua, Python; recipe `.recipe/machines/next.md`). TTD integration of NEXTREG writes: open question 2 of the design
- [x] **NEXTREG instructions are invisible to the port trace, the port breakpoints and the TTD IO journal**: `Z80NEngine` calls `NextBoard::WriteNextReg` directly, only `OUT (#243B / #253B)` is traced. NextZXOS writes its registers with NEXTREG, so "who set NR #07" cannot be answered with the tools. Give NEXTREG writes an event of their own (device `NEXTREG`, register + value + pc) in the port trace and the TTD journal, and a read of the register file in the WebAPI (verified 2026-10-25: the NextREG journal, `bnextreg` breakpoints, the TTD journal (0eae63022) and the register read are done; the port-trace event in the Open list)

## Automation-plane coverage for the debugger (2026-10-10, [design-automation-coverage.md](design-automation-coverage.md))
- [x] **Phase A** - `next_dma`, `next_video`, `next_palette`, `next_ports`, `next_nextreg` (read) and `POST next/nextreg` (write) on every plane (WebAPI + OpenAPI manifest `openapi_next.inc`, MCP `inspect_state` aspects with `nr_` parameters, CLI `state next dma|video|palette|ports|nextreg` and `next nextreg`, Lua, Python); no side effects (R3: const accessors on `NextDma`; palette / copper indexes untouched); tests `NextReports_Test` (+ golden texts `core/tests/automation/golden/next/`), `CliNextReports_Test`, MCP aspect tests, the OpenAPI route test; recipe `.recipe/machines/next.md` section 3b
- [x] **Phase B** - `next_copper` (disassembly, control mode, pc, write address, `around_pc`, `raw`) and `next_sprites` (128 attributes decoded, relative sprites resolved against their anchor, flags that a report does not clear, pattern memory summary) on every plane; tests `NextReportsB_Test`, CLI / MCP / OpenAPI additions; goldens `copper.txt`, `sprites.txt`, `cli-copper.txt`, `cli-sprites.txt`
- [x] **Per-layer capture** (`capture/screen?layer=`, `capture/next-layers`, `POST next/layer-capture`) and the pixel inspector (`state/next/pixel`) on every plane - done 2026-10-10, see [design-layer-capture.md](design-layer-capture.md) (the record is made while the frame is drawn, per line segment, so copper effects are exact; on by default, +4 % of a frame measured; L4, the Qt per-layer view and the pixel inspector under the mouse, is left)
- [x] `ports.enforced`: only the DAC ports (NR #84), the Multiface (NR #83 bit 1), #E3 (bit 0) and #E7 / #EB (bit 3) are gated by the internal port enable word NR #82-#85; the report says which. Gating the rest (and the expansion-bus word NR #86-#89, `#8A` propagate) is a decoder change with its own tests (verified 2026-10-25: done, `PortDecoder_Next::PortEnabled` gates every port by NR #82-#85 and ANDs NR #86-#89 while the bus is on (`NextPortEnable_Test.TheExpansionBusWordIsAndedInOnlyWhileTheBusIsOn`); NR #8A in the Open list)
- [x] The state reports are read from the caller's thread without a coherent moment (like every `state/*` report); decided to leave it: a torn read of a few registers in a best-effort report is not worth a frame-boundary wait (up to a frame of latency, and a deadlock risk from the emulation thread's own CLI / Lua callers) on ~20 entry points; the exact reads are the debugger snapshot and the paused machine, which run at one
- [x] Phase C of the design: Qt panels, breakpoints on NextREG writes, DeZog / GDB wiring, TTD of NEXTREG writes (verified 2026-10-25: NextREG / beam / copper breakpoints, TTD of NEXTREG and DeZog done; the Qt panels and GDB in the Open list)

## Running the board's programs the way a person does (2026-10-09)
- [x] `tools/machines/next/browser-drive/suite.py`: every program of `tests/<area>/<test>/` on the card, one fresh boot each, through NextZXOS's Browser (the path the snapshot loader tests do not cover); `!Copper.snx` and `L2Colour.snx` show their pictures. Result of the whole set: see the report in the commit message / `scratch/browser-suite/report.md`
- [x] The four differences of the first Browser run, closed 2026-10-09: **L2Port** (its IM1-in-Layer-2 test mapped the DivMMC at #0038 - on the board the ROM-3 automap entries need "not Layer 2 reads" (`sram_divmmc_automap_rom3_en`), so the DivMMC stayed mapped over slot 0 for the rest of the program; fixed, all green, green border); **TFalBUla** (all three phases by "n" match the readme); **UlaScrol** (R skips the animation, the green-border interactive state matches); **SprDelay** (identical to MAME 0.282's picture of core 3.02.1, the same family as ours; the board photos are core 3.0.5 with the older double-buffered sprite engine, so they differ by design)
- [x] Execution breakpoints need the `debugmode` feature, and an address alone matches in every ROM page (`page: rom2`): both in the recipe

## ZXSpectrumNextTests through NextZXOS's Browser (2026-10-09): 35 programs, 34 as expected
Run by `tools/machines/next/browser-drive/suite.py`; "ok" = the picture / the program's own verdict equals the readme and the board photo (or MAME 0.282 of the same core family where the photos are of older cores).

| Area | Program | Result |
|:--|:--|:--|
| base | `!Copper` `!dma` `!NextReg` `!Z80N` `!Z80Nc2` | ok (Z80N / Z80Nc2 with keys 2, 5: every row OK) |
| Graphics | `L2Colour` `L2Scroll` `LmxHiCol` `LmxHiRes` `LmixLoRs` `Lmix_LxU` | ok |
| Graphics | `L2Port` | ok after the DivMMC / Layer 2 automap fix (all green, green border) |
| Graphics | `NReg0x69` | ok (10/10) |
| Interrupts | `DIHalt` | ok (green border, white paper: the CPU stays in DI+HALT) |
| Misc | `zilogDMA` `dmaDebug` | ok (the read-back lines equal the board's; dmaDebug is interactive) |
| Sprites | `SpritBig` `SprBig4b` `SpritRel` `SpritTra` | ok |
| Sprites | `SprDelay` | ok = MAME 0.282's picture of core 3.02.1; the board photos are core 3.0.5 (older sprite engine), differ by design |
| Timing | `linesIRQ` `Chg8kB_2` (contention OFF) | ok |
| Timing | **`Chg8kBan` (contention ON)** | differs from MAME: ours is ~31 lines longer. The test swaps an 8K bank 2048 times with NEXTREG from `#6000` (contended bank 5): 4 reads a NEXTREG, ~128 of 224 T of a line contended, so ~+5 T an instruction in the paper area - what ours gives; MAME adds ~0.5 T. No board photo: open |
| ULA | `TFalBUla` (3 phases by `n`) `CPalTran` `CPalTrV2` `CPalTrV3` `Ula_Pal` `DefTrans` `UlaScrol` (R skips the animation) | ok |
| ZX48_ZX128 | `z80bltst` | ok (all green) |
| ZX48_ZX128 | `ccffrm` `int_skip` `ULAvsSJS` | run; ccffrm "no error", int_skip's report as the readme; ULAvsSJS is interactive (keys) |

## What counts as a reference (owner, 2026-10-09)
No single emulator is the reference (MAME included): a difference is a defect only when the board (photo / the program's own verdict on the board) or at least two independent implementations that follow the VHDL agree against us. Everything else is *undecided* and listed as such:
- Undecided, no board evidence: Chg8kBan / Chg8kB_2 (MAME alone ends the green border ~31 lines before us; ZEsarUX has no per-line border), SprDelay (sprite renderer delay: board photo shows a longer single-line sprite than ours and ZEsarUX), int_skip (ours follows the readme, ZEsarUX differs), the heights of the dma / zilogDMA border blocks (2026-10-26: Chg8kBan and the DMA blocks settled by the RTL in GHDL, POC 036)
- For these the way forward is **targeted tests run on a real board** (the Z80N / NextReg programs already show the method): a program per question that prints a number and checks it, so a photo or a log from a board gives the answer. Proposed: (1) NEXTREG instruction cost under contention: a loop of N `NEXTREG n,n` at 3.5 MHz with contention on, border toggled at the loop edges, count lines in the picture (the number of lines of the loop at several code addresses - #6000 contended, #8000 not); (2) sprite renderer delay: one sprite line switched visible by the copper on line L, read back which line shows it; (3) DMA block height: 2918 bytes to port #FE at each timing code, count border rows
- Consensus found so far (board photo + ZEsarUX or VHDL): NextReg defaults and read-back masks, NR #69 and its ports, Z80N, hi-res attribute / border, ULANext without flashing, LoRes keeps the ULA border, copper at pixel resolution, the line counter origin, ULA clip, DMA read-back bytes

## CSpect release notes as a second checklist (2026-10-09)
Sources: the CSpect itch.io page and devlog (3.0.15.2, 2.19.5.x), Mike Dailly's blog and the forum thread (2.15.1 - 2.19.x), the SpecNext wiki "CSpect: known bugs". CSpect is **not** a reference (owner's rule above): each line is a question to ask our implementation, and an item is closed only with board evidence or a second implementation. Every fix in the notes is a hint at a place where the hardware surprised an emulator author; the "known bugs" page is the reverse: where CSpect is *wrong*, so the board does the opposite.

Hardware behaviours the notes mention (check ours):
- [x] NR #6E / #6F power-up #2C / #0C (2.12.30, 2.16.6) - done
- [x] Modes 6 / 7 ULA-tile order, blend B+L and B+L-5, ULA+tile stencil (2.18.0, 2.19.0.0) - done (N7)
- [x] Layer 2 palette offset in 256 / 320 / 640 modes (2.12.30) - NR #70 bits 3:0
- [x] Layer 2 banks in the full 2 MB, NR #12 / #13 (2.15.2); DMA ports #0B and #6B (2.17.0); copper at pixel resolution (2.19.2.0 "copper writes were not executing all CPU T-states")
- [x] OTIR / OTDR / INIR / INDR flags when interrupted (3.4 "Z80 hardware bugs"): z80bltst is all green
- [x] Layer 2 clip with left > right / top > bottom: no crash, and **top > bottom renders nothing** (2.19.1.0) - add a unit test (verified 2026-10-25: done, duplicate of the [x] item below (`Layer2WithAnInvertedClipWindowShowsNothing`))
- [x] Layer 2 640 mode clips properly in the lower screen; Layer 2 pixels in the border area (2.16.6, 2.19.3.0) (verified 2026-10-25: done, duplicate of the [x] item below)
- [x] Timex hi-res and hi-colour ink / paper orders with and without ULANext, smooth scrolling (2.17.0, 2.19.0.3); ULA Y-scroll calculation, ULA last line (2.19.0.0 / .1) (verified 2026-10-25: done, duplicate of the [x] item below)
- [x] Hi-res tilemap scroll speed (2.16.6) (verified 2026-10-25: done, duplicate of the [x] item below)
- [x] CTC: timers always at 28 MHz whatever the CPU speed, cascading timers, interrupts disabled at the start of IM2 (2.16.3, 2.17.0): compared channel by channel with `ctc_chan.vhd` / `ctc.vhd` / `zxnext.vhd` 4064-4093. The clock is `i_CLK_28` (`NextCtc` counts `Now28()`, test `CtcCountsThe28MhzClockWhateverTheCpuSpeed`); the chain is ch n -> n+1, ch 3 -> ch 0 (`i_clk_trg`), now with the RTL latency of 1 (rising) / 2 (falling edge) clocks instead of an immediate recursive call; fixed against the RTL: a time constant written to a RUNNING channel (`RUN_TC`) only loads the register, the count goes on and reloads it at the next zero (`ctc_chan.vhd` 218-224, 254-262); a soft reset reloads the counter; changing control bit 4 counts as a clock edge (`clk_edge_change`, 196); a prescaler change under a running timer keeps the free-running 8-bit prescaler grid; channels 4-7 select nothing and read 0 (`NUM_CTC => 4`, the port decode ignores A10:A8), they used to read #FF. "Interrupts disabled at the start of the IM2 handler" is the Z80's INT acknowledge plus `im2_device.vhd` (S_REQ -> S_ACK -> S_ISR, left on RETI): not a CTC property, covered by `NextInterrupts_Test`. Not done: channel 3's ZC/TO toggling joystick pin 7 (NR #0B mode 01, `zxnext.vhd` 3522), the exact 2-clock start latency after the time-constant write (RESET_TC -> TRIGGER -> RUN)
- [x] Contended memory does not affect 7 / 14 / 28 MHz (2.17.0): `zxnext.vhd` 4481 `i_contention_en` needs the EFFECTIVE `cpu_speed = 00` (and NR #08 bit 6 clear, not Pentagon); `PortDecoder_Next::UpdateContention` does the same on the ratio, and port contention shares the gate. `NextSkeleton_Test.Only48KBank5AndNothingAbove3_5MHz` now runs 7 / 14 / 28 MHz. NR #08 bit 6 takes effect at `hc(8) = 1` in the RTL (`eff_nr_08_contention_disable`, 5822): ours at once
- [x] Layer 2 clip with left > right / top > bottom: no crash, nothing is drawn (2.19.1.0). RTL `layer2.vhd:167`: `layer2_clip_en` is the plain 9-bit compare `hc_eff >= x1 and <= x2 and vc_eff >= y1 and <= y2` (wide modes x1 * 2 .. x2 * 2 + 1, `:130-133`), so an inverted window contains no pixel. Tests: `NextVideoRenderer_Test.Layer2WithAnInvertedClipWindowShowsNothing` (256 and 320 modes), `NextVhdlDetails_Test.Layer2In640ModeFollowsTheClipInTheLowerScreen` (x1 > x2 in 640)
- [x] Layer 2 640 mode clips properly in the lower screen; Layer 2 pixels in the border area (2.16.6, 2.19.3.0). RTL `layer2.vhd:164-165`: `hc_valid` / `vc_valid` - the 256 x 192 mode only inside the paper (`hc_eff < 256`, `vc_eff < 192`: nothing in the border whatever the window), the wide modes the whole 320 x 256 grid; the clip's Y is the grid line 0..255 (the default y2 = 191 clips the lower 64 lines until it is opened). New from the same read (`:153`): in the wide modes a scroll X of 320..511 reads the columns 320..510 (the memory after the bitmap), not a modulo 320 - `NextVideoRenderer::Layer2WideColumn`. Tests `NextVhdlDetails_Test.Layer2In640ModeFollowsTheClipInTheLowerScreen`, `Layer2In256x192NeverDrawsInTheBorderAndThe320ModeDoes`, `Layer2In320ModeScrollAbove319ReadsTheColumnsAfterTheBitmap`
- [x] Timex hi-res and hi-colour ink / paper orders with and without ULANext, smooth scrolling (2.17.0, 2.19.0.3); ULA Y-scroll calculation, ULA last line (2.19.0.0 / .1). RTL `zxula.vhd`: `:191` the screen mode is forced to 000 on the shadow screen (ours used the port); `:235-251` the fetch addresses - mode 011 reads bitmap and attribute at +#2000, modes 100 / 101 / 111 are hi-res too with the second byte from the attribute address (ours had only 110); `:419` the hi-res border attribute is `01 & not ink & ink`: the BRIGHT paper colour (ours drew it without bright, the old test asserted that); `:199` + `:387` the half-pixel fine scroll (NR #68 bit 2) and the hi-res shift by `2 * scroll(2:0) + fine` were missing (hi-res ignored scroll X below 8); `:192-210` Y scroll is a modulo 192 (ours matched); `:562` **the border is never clipped by the ULA clip window** (`... or border_active = '1'`): the earlier "clip takes the border beside it" (board photo + jnext) is dropped, per the RTL; `lores.vhd:86-93` LoRes Y scroll above 191 runs on (rows 192..254, 3-bit address wrap) and `zxnext.vhd:6625` LoRes always reads bank 5, never the shadow bank. `NextVideoRenderer::UlaFetchAt` shared with the pixel inspector. Tests `NextVhdlDetails_Test.TimexModesFetchWhatTheVhdlAddressesSay`, `HiResWithUlaNextTakesTheIndexesFromTheSynthesisedAttribute`, `UlaFineScrollMovesByHalfAPixelAndHiResByScrollTimesTwo`, `UlaYScrollAbove191IsAModulo192`, `LoResReadsBank5AndItsYScrollRunsOnPast191`, `NextCompose_Test.UlaClipWindow...LeavesTheBorder`. Open: Radastan (NR #6A bit 5) and ULA+ are still not drawn (cluster D2); `ScreenNext` timing of the half-pixel scroll latency is in the POC 028 table (70 clocks)
- [x] Hi-res tilemap scroll speed (2.16.6). RTL `tilemap.vhd:228` (`hcount(10:1)` in 80 columns: one scroll unit = one 14 MHz pixel = a sub-pixel) and `:312-319` (the correction is the modulo of 320 / 640 on the 10-bit sum): ours already matched, test added (`NextTilemap_Test.EightyColumnScrollIsInHalfPixelsAndWrapsAt640`)
- [x] CTC: timers always at 28 MHz whatever the CPU speed, cascading timers, interrupts disabled at the start of IM2 (2.16.3, 2.17.0) - we have `NextCtc`, compare each (verified 2026-10-25: done, duplicate of the [x] item below; the CTC's 2-clock start latency in the Open list)
- [x] Contended memory does not affect 7 / 14 / 28 MHz (2.17.0) - ours: check the contention path with NR #07 > 0 (verified 2026-10-25: done (`NextSkeleton_Test.Only48KBank5AndNothingAbove3_5MHz`); the hc(8) instant of NR #08 bit 6 in the Open list)
- [x] DivMMC direct paging NR #B8-#BB, NR #0A bit 2 disables the automap, a NEX load sets #B8-#BB to #82 #00 #00 #F0 and the automap off for NEX (2.15.2, 2.16.0) - our table has them; the NEX loader value and the NR #0A bit are not checked (verified 2026-10-25: done; the automap enable is NR #0A bit 4, the #82 #00 #00 #F0 values are CSpect's loader, not the board)
- [x] AY reset through NR #06 bits 1:0 (2.19.4.2); AY stereo ABC / ACB / mono (2.19.2.0) - NextAudio pan (verified 2026-10-25: the AY reset and the pan are done; a rendered-level test of ABC / ACB / mono in the Open list)
- [x] Multiface paged out on RETN (2.18.0): `NextMultiface::OnRetn`, fed by `retn_seen` = ED 45 only (see D8)
- [x] Sprites cleared on hard reset, memory cleared / ROMs reloaded; "ULA line always cleared if enabled" (2.19.5.2) (verified 2026-10-25: sprites done (`SpriteRamsStayOnASoftResetAndGoOnAHardOne`), the RTL has no ULA line buffer; a hard-reset test in the Open list)
- [x] NR #02 hard reset (2.16.6) and the soft reset (the wiki: CSpect's differs from the board) (verified 2026-10-25: done, duplicate of the [x] item below)
- [x] 3.0.x **ULA overlay** (24 KB more RAM through banks 10, 11, 14), **overscroll** modes 320x256 / 640x256 / 256x192, "layer 2 banking conflicts": **not in the 3.02.03 RTL** - searched `zxnext.vhd`, `video/*`, `changelog.md` (3.00.XX-3.02.03): the ULA reads bank 5 and the 8K BRAM of bank 7 only, there is no overlay register or bank and no overscan mode; the Layer 2 banking in `zxnext.vhd` is the CPU mapping of port #123B. Written up in research-fpga-vhdl.md section 25; these are features of a later core, nothing to implement until its VHDL or documentation is available
- [x] DivMMC direct paging NR #B8-#BB: the automap enable is NR #0A **bit 4** (`nr_0a_divmmc_automap_en`, zxnext.vhd 5196), not bit 2; NR #B8-#BB reset to #83 #01 #00 #CD on every reset (zxnext.vhd 5087-5090), the automap enable only at power on. Nothing in the firmware's NEXLOAD writes NR #B8-#BB or NR #0A (nexload.asm 323-349 is NR #06 / #08), so "#82 #00 #00 #F0 and automap off" is CSpect's own NEX loader, not the board; NextZXOS's #82 #00 #00 #F2 is software. Ours matches ([audit-divmmc-gap-2026-10-10.md](audit-divmmc-gap-2026-10-10.md) D1-D10; `NextReset_Test.TheDivMmcEntryPointsReturnOnEveryResetAndTheAutomapEnableDoesNot`)
- [x] AY reset through NR #06 bits 1:0: fixed. aymode is bit 0 (modes 00 / 10 YM, 01 / 11 AY), mode 11 holds the chips in reset (zxnext.vhd 6379-6392), a soft / hard reset resets chips, pans, chip select and DACs (turbosound.vhd 128-136), reg 7 resets to #FF (ym2149.vhd 109), register addresses need bits 7:5 = 0 and addr(4) is not writable (turbosound.vhd 190, ym2149.vhd 123 / 159), ay_select survives turbosound off, the DAC sits at #80 while off. Stereo ABC / ACB / mono and the pan matched (turbosound.vhd 253-258 and the pan lines)
- [x] Multiface paged out on RETN (2.18.0) - only if we model Multiface on the Next (verified 2026-10-25: done, `NextMultiface::OnRetn`)
- [x] Sprites cleared on hard reset: the hard reset is the FPGA configuration load (zxnext_top_issue5.vhd 1095), sprite / copper RAM and palettes return to their power-on state, a soft reset keeps the RAMs and resets indices, mirror, status, palette index / control, copper mode / address / offset (fixed). "ULA line always cleared": the ULA has no line buffer in the RTL (video/zxula.vhd), a CSpect renderer detail
- [x] NR #02 hard reset (2.16.6) and the soft reset: reset-type read-back already matched (zxnext.vhd 1735); the soft reset's register list now follows the `if reset = '1'` block (4930-5106): NR #15 / #68 / #6A-#6C / #70 / #71 / #90-#93 / #A0 / #A2 / #D8 reset, NR #04 / #05 / #0A / #7F / #81 / #8F kept, NR #80 high nibble takes the low, NR #82-#89 by their reset-type bits, select register NR #24, CTC reset, `NextReset_Test`
- [x] 3.0.x: **ULA overlay** - 24 KB more RAM through banks 10, 11 and 14, **overscroll** modes 320x256 / 640x256 / 256x192, "layer 2 banking conflicts" fixes: this is core 3.02.xx behaviour we do not have documented; find it in the VHDL (the `zxnext` ULA bank / overscan registers) before doing anything (verified 2026-10-25: done, no such modes in zxnext.vhd or the changelog (research-fpga-vhdl.md section 25))

Where the wiki says CSpect is wrong, so the board does the opposite (our tests should assert the board side):
- [x] sprite collision bit exists on the board (ours sets it); sprites are one scanline delayed (the SprDelay question above); sprites in the border versus tiles in modes 3-5 are drawn "weirdly" by the hardware; sprite wrap-around of the 512x512 space (verified 2026-10-25: done, duplicate of the [x] item below; the scanline delay is modelled and the engine runs in machine time (f27f15edc))
- [x] DMA: **setting the WR3 enable bit starts a transfer** on the board (`dma.vhd` 495-503: `R3_dma_en_s <= d(6)`, `dma_seq_s <= START_DMA`); `NextDma::Write` did already, test `AWr3WithTheEnableBitStartsTheTransfer`. Read-back sequence, the status byte (`00 & endofblock_n & 1101 & atleastone`), the counter (0 / #FFFF by `dma_mode`) and the #0B / #6B mode latch (`zxnext.vhd` 1813-1818) compared line by line: match. One RTL quirk added: WR4 with only bit 4 set enters `R4_BYTE_2`, which the case statement does not handle, so the register interface is dead until the next reset (`AWr4WithOnlyBit4SetLocksTheRegisterInterfaceUntilReset`)
- [x] sprite collision bit exists on the board (ours sets it); sprites are one scanline delayed; sprites in the border versus tiles in modes 3-5; sprite wrap-around of the 512x512 space; over-border clip; too-many flag timing. RTL (`sprites.vhd`, measured in [POC 029](../../../tools/poc/029-next-sprite-engine-timing/README.md), GHDL): the engine always runs (NR #15 bit 0 gates only the output, `zxnext.vhd:6934`), collision is the write of an opaque pixel x < 320 onto an occupied buffer position BEFORE the clip window / the 224-line limit (`sprites.vhd:972,991`: ours checked after them and returned early with the sprites off); too-many = `1 + 128 + sum(16 << x scale)` >= 4 * the line's pixels (1792 / 1824; `:977`), the clocks after it are not drawn (ours kept a 1792 estimate and drew everything); a sprite at x 320..494 costs one clock, 495..511 wraps to x = 0 (`:855`). `NextSprites::DrawLine` now runs the engine clock by clock; `NextVideoInputs::lineClocks` = 8 * T-states per line. Border-vs-tiles in LUS / USL / ULS (`zxnext.vhd:7256-7278`) was already the `borderException` of the compositor (test added). Tests `NextSprites_Test.CollisionIgnoresTheClipWindowTheLowerBorderAndTheEnableBit`, `SpritesWrapAroundThe512Space`, `TooManyFlagAndTheCutOffFollowTheLineClocks`, `SpriteInTheBorderShowsThroughTheUlaInTheOrdersWithTheUlaBeforeIt`. The scanline delay is modelled (the fill of row R during row R - 1, 51c96f7ca) and the engine runs in machine time (2026-10-25, below)
- [x] DMA: **setting the WR3 enable bit starts a transfer** on the board (CSpect does not); read-back registers (we match the zilogDMA board lines); Z80-DMA (#0B) mode (verified 2026-10-25: done, duplicate of the [x] item above)
- [x] NR #09, #34, #41, #44, #8E read-back: #09, #41, #8E matched; fixed #34 (follows the port while tied, sprites.vhd 599-614), #44 (stored priority bits 7:6 of every palette), #28 (stored palette byte), #85 / #89 / #8A / #90 / #93 masks; #35-#39 / #75-#79 read 0 (not in the read mux). Open: NR #09 scanlines and NR #05 5060 / scandouble read the `eff_` copies that change at the frame sync (zxnext.vhd 6701)
- [x] Z80: `di : halt` must not loop waiting for an NMI (the DIHalt test: ours matches the photo); block instructions and prefixes must inhibit a masked interrupt correctly (verified 2026-10-25: DIHalt and block instructions done; EI / prefix inhibit tests in the Open list)
- [x] Debugger step-over runs the interrupt handler often (CSpect's own, not ours) (verified 2026-10-25: not ours (CSpect's debugger), nothing to do)

Not relevant to us (CSpect UI / plugin API / esxDOS emulation / assembler / DeZog / Boriel / printer plugin / NextZXOS streaming API).

## Remaining
- [x] Verification program: public suites collected and graded ([verification-program.md](verification-program.md)); esxDOS source availability checked ([esxdos-and-sd.md](esxdos-and-sd.md) section 1a)
- [x] N0 second pass (2026-10-08): ULA / Timex / ULA+ / ULAnext, LoRes, palettes and the layer compositor, audio (AY x 3, DAC, mixer), CTC, UART, SPI, DivMMC, keyboard, ZEsarUX comparison: [research-fpga-vhdl.md](research-fpga-vhdl.md) sections 16-22; [esxdos-and-sd.md](esxdos-and-sd.md); [design-integration.md](design-integration.md)
- [x] N0 first pass: FPGA VHDL (timing, contention, memory, ports, NextREG, tilemap, Layer 2, sprites, copper, DMA, IM2), `tbblue` firmware boot chain, ZXSpectrumNextTests inventory: [research-fpga-vhdl.md](research-fpga-vhdl.md). Closed: Q5, Q6, Q7
- [x] N0 remainder: the unread parts listed in research-fpga-vhdl.md section 16 (Multiface internals, Pi / I2S, expansion bus, membrane scan, keymap RAM format, NextREG read-back table, `ym2149` volume table), ZEsarUX `tbblue.c` diff, the wiki pages and the manual; Q1-Q4, Q8-Q12 ([requirements.md](requirements.md)) (verified 2026-10-25: Multiface, Pi / I2S / I2C, the membrane scan, the keymap RAM and the read-back table done (the list is research-fpga-vhdl.md section 23); the rest in the Open list)
- [x] N1-N12 as in [phases.md](phases.md) (verified 2026-10-25: the umbrella is replaced by the Open list)
- [x] PLAN.md row #106
- [x] Fragile golden: `testdata/slots/fitted-devices.txt` pins the size of the captured `NextState` blob (`62:<size>` in the `next` block), so any change of the Next's TTD state fails `Configs/SlotManagerShipped_Test.FitsTheDevicesOfMaster/next` until the golden is regenerated (`UNREAL_SLOTS_FITTED_UPDATE=1`); CI broke on it 2026-10-13 (`fced9a3da`). Until decided: regenerate in the same commit as the state change. To decide: compare presence only (`62:var`, as for `EthernetNics`) ([design-ttd.md](design-ttd.md) section 3) (verified 2026-10-25: still open, moved to the Open list)

## Open questions added in design
Q12: which NMOS/CMOS behaviors the Next's T80-based CPU shows (design-cpu section 1). Q1-Q12: requirements.md section 6.

## DMA / timing audit against the RTL (2026-10-09)

Done: DMA last-byte prescaler wait, auto-restart keeps the end-of-block flag, continuous mode keeps the bus in the wait, reset
(hard and soft) per the dma.vhd reset block, DMA cycles skip #6B/#0B, mode latch on reads, status bit 0, NR #CC/#CE read masks, DMA delay
(NR #CC-#CE), SPI waits for DMA to #EB, CTC interrupts in the pulse mode, Pentagon INT pulse 36, line interrupt 128 T into the row.

Done later the same day: NEXTREG n,v / n,A have 2 / 2 trailing MREQ reads in the RTL (t80n_mcode.vhd 1668-1712, NoRead = 0), so they are
contended memory cycles; the write is driven at the start of the first (+14 T, +11 T). Changing8kBank on the emulator, port-traced (OUT #FE
start/end of the green): contention ON 56817 T, OFF 42671 T, difference 14146 T = 62.0 lines (RTL arithmetic 61.4, the old 4-cycle model
47.7). The program's own logic agrees: 2048 NEXTREG x 20 T + 128 DJNZ = 42.6 kT uncontended (OFF), and the ON frame still fits the 311-line
frame. There are no real-board numbers; MAME has no contention (its two photos are identical).

Open (arithmetic only, no board numbers): 28 MHz SRAM read wait (+1 clock per read, zxnext.vhd 3171-3181); INT pulse in CPU clocks (not base T) at
turbo; CPU speed change applied at the next frame; NEXTREG write lands 3 T late; 60 Hz timing; NR03 timing decode (bit 3, lock, 101-111);
NR08 latch at hc(8); port-contention details (#BF3B, #FF3B); DMA bus contention.

## Automation gaps against other debuggers and the hardware (2026-10-11, [automation-gaps-2026-10-11.md](automation-gaps-2026-10-11.md))
- [x] Survey: jnext, ZEsarUX, MAME, CSpect (plugins only), DeZog/DZRP and the VHDL against our five planes; ranked gaps G1-G10, device gaps D1-D2, phases P1-P6
- [x] **P1 (G1)** SD/SPI journal and report on every plane: `state next sd`, `POST next/sd-journal`, MCP `next_sd`, Lua `next_sd()`, Python `next_sd()`; `SdCardSpi::setTraceListener`
- [x] **P2 (G2)** DivMMC report and journal on every plane: `state next divmmc`, `POST next/divmmc-journal`, MCP `next_divmmc`, Lua / Python `next_divmmc()`; the automap latch, NR #B8-#BB decoded, map in / out with the fetch address, RETN, disable, reset, #E3 writes and the **esxDOS call trace** (`RST $08`: name from the firmware's esxapi.def, return address, registers)
- [x] **P3 (G3)** NextREG, beam and copper-instruction breakpoints on every plane (`bnextreg`/`bbeam`/`bcopper`, `POST /breakpoints` types `nextreg*`/`beam`/`copper`, MCP `bp_add`, Lua/Python `bp_nextreg*`/`bp_beam`/`bp_copper`); copper watched on a copy after each instruction while such a breakpoint exists (zero cost otherwise); `reg-journal` carries the copper's own beam (`beam_line`/`beam_hc`); line interrupt + copper WAIT coexistence checked against the RTL (the CSpect report)
- [x] Copper variant B: the copper is the machine's (runs after every instruction and before every CPU NextREG write), the picture follows; the copper writes in time order with the program's; the probe is gone; the 28 MHz arbitration is the order copper-then-CPU
- [x] **P4 (G4, G5)** NMI sources, Multiface and the interrupt / NMI / reset journal on every plane: `state next nmi`, `POST next/nmi-journal`, MCP `next_nmi`, Lua / Python `next_nmi()`, `next_nmi_journal_control()`; per source whether it would fire and what blocks it; the interrupt accepted with its source and vector, RETI, an NMI request (accepted or why not), RETN, the reset with NR #02 bits 1:0. The +3 I/O trap (NR #D8-#DA) is listed, not modelled
- [x] **P5 (G6, G7, G8)** `state next audio` (chips, pan, registers, periods, the DAC), `state next input` (NR #05 / #0B decoded, the Kempston port #1F, what is not modelled), and the board block of `state next` (bus port enables NR #86-#89, debug LED NR #FF, the unmodelled +3 I/O trap) on every plane; the Kempston port #1F answers regardless of NR #05 (the report says so)
- [x] P6 magic-opcode breakpoint (`bmagic`, `magic_ed_ff`/`magic_dd_01`, `bp_magic`)
- [x] P6 DZRP for the Next: machine type ZXNEXT, eight 8K slots (NR #50-#57), `GET_TBBLUE_REG`, `SET_NEXTREGS`, `READ_BANK_MEM`/`WRITE_BANK_MEM` (8K bank, offset wraps; 0xFF the selected ROM), `READ_MEM_BLOCKS`; sprite commands 16-19 (palette, clip window and NR #15, attributes, patterns) done
- [x] P6 TTD: the NEXTREG instruction is in the TTD port-write journal as OUT #243B / OUT #253B (option a)
- [x] P6 TTD `NextState` blob (id 62): the board, memory map, video, sprites, copper, DMA, CTC, interrupts, I2C, Multiface and DivMMC latches restore on a seek
- [x] TTD `NextState` v2 carries the audio chips and DACs and the SD cards' protocol state; blob `NextSystemArea` (63) the DivMMC RAM (128 KB per checkpoint until the v2 engine takes it as a region)
- [x] TTD: PeripheralId 63 was the last id the 64-bit peripheral mask can hold: `TTDFileInfo::peripheralMask` is a `ttd::PeripheralMask` (any u8 id), the v1 dump is schema 3 (masks as word lists; schema 1 files and the corpus still load), the engine's controller facts are version 2 (read 1 too); ids 64 and 65 are taken (below); `ttd.ksy` and the format doc follow
- [x] TTD: after that, D23 carried through (2026-10-13, [d23-device-keys.md](../2026-09-25-ttd-v2-migration/d23-device-keys.md)): `PeripheralId` is frozen at 65 (v1's blob id only), a device is {`TTDDeviceType`, instance} in the registry, the engine, the slots and the controller's facts (version 3: keys; 1 and 2 read); a new device declares a type from 66 on, a second instance of a kind only an instance name; v1 cannot record such a device. The wide mask stays v1's file header (schema 3) and the `peripheral_mask*` fields of the automation surfaces
- [x] TTD: the system area (ROM pages 0-7 the firmware loads in config mode, DivMMC RAM) travels as blob `NextSystemArea` (63); measured cheap (unchanged pieces are stored once)
- [x] TTD: the UARTs' peers: UART 1's peer (the Pi's line) is blob `MachineSerialPeer2` (id 64) and the joystick connector's device `JoystickSerialPeer` (id 65), the same `netstate::Com` blob as the machine serial peer's (27); the NextUart break state is in image version 8; seek-restore test `TTDNextUartPeers_Test`
- [x] P6 magic output port (`state/next/magic-port`, `POST /next/magic-port`, every plane; the console is a bounded ring, off by default)
- [x] Joystick ports from the RTL: #1F answers for Kempston 1 / MD 1 and #37 for Kempston 2 / MD 2 by NR #05 on either side and NR #82 bits 6 / 7, bits 7:6 only for an MD pad, an unanswered port idles at #FF; the host joystick is the left connector (NR #05 reset 0x40 = joy0 Kempston 1)
- [x] Extended keys (NR #B0 / #B1) from the host's physical PC keys as keymaps.vhd places them, and the pads' MODE X Y Z (NR #B2; host pad = left connector, keypad 7 9 1 3); the Next is the PS/2 sink of the keyboard (NextExtendedInput); the state is in the TTD image (version 3); tests post PcKeyEvents through the MessageCenter
- [x] The right joystick connector and the 12-button pads: joystick verbs on every plane take a, c, start, x, y, z, mode and right.<button>; each change is a journaled TTDInputKind::NextPad event; the right pad answers #1F / #37 by NR #05 and shows in NR #B2; the TTD image (version 4) carries it
- [x] Next RAM sizes 1024 / 2048 KB (`ram_size`): MMU banks beyond the installed RAM are unmapped on a 1 MB machine; 4096 is accepted by the API only and created as 2048 with a `note` (the core addresses 2 MB; not in the menus or `available_ram_sizes_kb`, requirements Q4); the video, the pixel inspector, TTD follow it (TTD capped at the 128 addressable pages)
- [x] Copper cosim (scratch/cosim-copper/REPORT.md, em00k, jnext copper_demo, own hsplit NEX): CPU NextREG streams, copper MOVE positions and line-level pictures equal jnext / ZEsarUX / MAME and the copper.vhd formula. Finding 4 (the 28 MHz upload loop is longer in ours: 455 against 357 documented clocks per iteration) is the VHDL: `zxnext.vhd` 3175 gives every SRAM read at cpu_speed "11" one wait (86 reads in the loop: opcode, operand and data reads) and `t80n_mcode.vhd` X"91" / X"92" run two further 3 T memory-read cycles after the operands (the library's NEXTREG), each waited too: 6 NEXTREGs x 2 = 12, 357 + 86 + 12 = 455 (measured per instruction: +1 per read cycle, NEXTREG n,n +6 and n,a +5). jnext adds the wait on its reads but not on the NEXTREG dummy reads (443)
- [x] Copper cosim finding 1, settled against the RTL alone (MAME is no reference): a copper MOVE of NR #4A / #14 reaches the output 22 clocks after the WAIT is true (nine CLK_14 registers fallback_rgb_0..rgb_out_o behind the write, zxnext.vhd 6823-7406; scratch/cosim-copper/LATENCY.md), a palette value (NR #41 / #44) 16; ours drew them at the write. `ScreenNext::PixelLatencyClocks` adds the delay per register and the picture is drawn in 14 MHz pixels (half-pixel exact); a test pins image pixel 2 * thr + 53 for a fallback MOVE
- [x] Copper picture latency, the registers on the RTL's chains (counted from zxnext.vhd, scratch/cosim-copper/LATENCY.md): the layer enables (NR #68 bit 7, NR #15 bits 7 / 0, NR #6B bit 7), the palette selection (NR #43 bits 3:1, NR #6B bit 4) and the blend / stencil modes travel `*_0`, `_1a`, `_1`, `_2` like the fallback colour: 22 clocks; the layer order (NR #15 bits 4:2): 22 (measured; counted 24); ULANext (NR #43 bit 0, NR #42) is read where the ULA pixel is formed: 20. When one write changes bits with different counts the earliest decides. `ScreenNext::PixelLatencyClocks(reg, previous, value)`
- [x] Copper picture latency of the fetch-stage registers: measured on the RTL simulated whole ([POC 028](../../../tools/poc/028-next-video-pipeline-alignment/README.md): GHDL, the zxnext core with the top level's clocks and SRAM arbiter). `ScreenNext::PictureLatencyOf`: ULA clip / tilemap clip / Layer 2 palette offset 22 clocks per pixel, Layer 2 enable / scroll / clip 26 per pixel, ULA scroll 56 and tilemap scroll 53 at the next 8-pixel cell (fine scroll 70), the layer order 22 (not 24). Layer 2 and the ULA are aligned. Second and third set (differential runs, injected writes, the sprite RAMs modelled): the LoRes scroll and the sprite clip 22 per pixel, palette value writes 16 sprites / 17 tilemap / 18 ULA and Layer 2, the tilemap's control bits 53 at the cell, 80 columns 24, NR #4C 20, NR #6A 23, Layer 2 resolution 27; all in [copper-picture-latency-2026-10-12.md](copper-picture-latency-2026-10-12.md). The sprite fill is modelled (`ScreenNext` snapshots, rows draw from what the engine saw), the tilemap text mode bit is 53 (cell)
- [x] `ports.enforced` for the ports the Next decodes: #FF, #7FFD, #DFFD, #1FFD, #6B / #0B DMA, #1F / #37, I2C, sprites (#57 / #5B / #303B), #123B, #FFFD / #BFFD, CTC are gated by NR #82-#85 (a write is ignored, a read is the idle bus #FF; with the expansion bus on, NR #86-#89 are ANDed in: `PortDecoder_Next::PortEnabled`). The +3 floating bus, UART, Kempston mouse, ULA+ and #EFF7 are not decoded by the Next at all (devices D1 / D2): nothing to gate yet
- [x] NR read-back against `port_253b_dat`: #09 (bit 3 reads 0), #34, #41, #44, #8E were already RTL-exact; a test now holds them (`NextReadBack_Test`)
- [x] Layer 2 256x192: the row is `y(7:6) = y_pre(7:6)` (+1 from 192 up) over `y_pre(5:0)`, not a modulo 192: a scroll above 191 shows rows 192-254 of the bank (`NextVideoRenderer_Test.Layer2In256x192RowsAboveTheBottomAreTheVhdlsWrap`); inverted clip windows (left > right, top > bottom) show nothing (test)
- [x] DMA: WR3 with bit 6 starts a transfer - already so in `NextDma` (dma.vhd 576-580)
- [x] The NEX loader into a running machine keeps the previous program's NextREGs: that is NEXLOAD's own behaviour (nexload.asm "Reset All registers" resets the list `LoaderNex::ResetRegisters` has, not the whole file; NextZXOS leaves its own state before it); a clean start is a machine reset before the load. No change
- [x] D1 UARTs: `NextUart` (uart.vhd: FIFOs 64 / 512, prescaler, frame, hardware flow, status, interrupts as rising edges of the im2_int_req levels), peers by `[NETWORK] ComPort=` (ESP, UART 0) and `ComPort2=` (Pi, UART 1), `state/next/uart` on every plane, the UART state in the TTD NextState image (version 6; the peers' own state is the machine serial peer's blob, UART 1's peer is not saved). NR #C6 / #CA had UART 0 Tx / UART 1 Rx bits in the wrong places (fixed)
- [x] D1 ESP: the ESP-12 on UART 0 is fitted by default (ComPort AT, ESP8266 NonOS AT 1.7.4), the line told the nearest standard baud, NR #A8 / #A9 drive its GPIO0 (low at a boot = download mode), NR #A0 / #A2 / #A8 / #A9 read back as the VHDL has them
- [x] D1 (2026-10-12, cluster D): the joystick-port UART (NR #0B bits 7 and 5 = UART mode, bit 0 = which UART, [NETWORK] `ComPortJoy=` / `com_port_joy` = the device on the connector; the module of that UART is cut off as zxnext.vhd 3340-3350 has it; no RTR pin so a joystick device cannot be held off), a UART break from a peer (`ISerialPeer::BreakHeld`, uart_rx.vhd: framing error at the stop sample, break condition 8 bit times later, a short pulse is a byte of zero bits; `LoopbackPeer::SetBreak`, the PLUG echoes the transmitter's break) and the transmitter's break (frame bit 6: peer told, Tx empty reads 0)
- [x] D1 left (the Pi: [research-pi-accelerator.md](research-pi-accelerator.md); done 2026-10-13: `ComPort2=NEXTPI` stub peer, UART 1 gated by NR #A0 bits 4 / 5, NR #90-#9B masks / resets / pin read-back; open: a GPIO peer, the I2S path NR #A2 / #2C-#2E, the I2C mirror NR #A0 bit 3): the ESP flasher's protocol (the ROM's SLIP: design note [design-esp-flasher-2026-10-12.md](design-esp-flasher-2026-10-12.md)); NR #02 bit 7 (`o_RESET_PERIPHERAL`) is not wired to the ESP module's reset (verified 2026-10-25: NR #02 bit 7, the I2S path and the I2C mirror done; the GPIO / I2S peer and the SLIP flasher are closed on purpose)
- [x] D2 (2026-10-12): the Kempston mouse on `#FADF` / `#FBDF` / `#FFDF` (buttons in the board's order, NR #0A bit 3 reverse, idle without a mouse, NR #83 bit 5 gate), ULA+ (`#BF3B` / `#FF3B`: the CLUT in ULA palette entries 192-255, enable = NR #68 bit 3, flash off, border = paper half, ULANext wins, NR #85 bit 0 gate; image version 7), Radastan (NR #6A bit 5: 4-bit pixels, display file of #FF bit 0 xor NR #6A bit 4, ULA+ index); the `ports` report enforces bits 12 / 13 / 24 and lists the UART, mouse and ULA+ rules; tests `NextMouseUlaPlus_Test`, `NextVideoRenderer_Test` (Radastan, ULA+). Closed after it: the mouse DPI (ps2_mouse.v: x2, x1, half, quarter), the LoRes / Radastan Y scroll runs on past 192 as lores.vhd does, the ULA+ read wait (none up to 14 MHz, <= 1 T at 28 MHz, not modelled)

## Automation coverage - what is left (2026-10-10)

- [x] Per-layer capture and the pixel inspector (L0-L3 of [design-layer-capture.md](design-layer-capture.md)): **done 2026-10-10**, default ON (measured +4.0 % of a full emulated frame, +4.4 % of the bare render, gate 5 %); WebAPI + OpenAPI, MCP, CLI, Lua, Python; tests `NextLayerCapture_Test`, `NextLayerImage_Test`, `NextPixel_Test` (+ the live `TestNextLayerCapture`, Lua and Python checks in `test_api_next.py`).
- [x] Layer capture L4 (Qt, 2026-10-13): View -> Next Layers (`unreal-qt/src/nextlayers/nextlayerswindow.*`, docked on the right edge): the capture switch as a checkbox, a mode (Layers / Composed / Winner ids), a toggle for each of ULA, Layer 2, tilemap and sprites (stacked in a fixed order over a chequerboard: not the hardware priority, Composed is that), and the pixel inspector under the mouse (the `state/next/pixel` answer as text); refreshes at 10 Hz while shown; tests `NextLayersWindow_Test` in unreal-qt-tests (offscreen), `UNREAL_QT_STRESS_WINDOWS=nextlayers` opens it at start
- [x] Layer capture size (2026-10-13): `size=screen|grid|pixel` on `capture/screen?layer=` and `capture/next-layers` (640x512 / 640x256 / 320x256), MCP `capture_media size`, CLI `--size=`, Lua `size`, Python `size`; the smaller ones are cut from the rendered image. Recording the planes at 320 was tried 2026-10-16 and is worse (+4.6 % against +3.3 %, design-layer-capture.md section 10): not done
- [x] Lua / Python bindings of the new reports are verified in `tools/verification/webapi/src/test_api_next.py` (class `TestNextInterpreters`) against a live app, not in `core-tests` (the core library does not link the interpreters). Lua passes live; the Python test skips where the Python interpreter is off (the agent build).
- [x] Gate the remaining ports by NR #82-#85: done for every port the Next decodes (`next_ports.enforced` says which).

## DivMMC audit and the NextZXOS file-read corruption (2026-10-10)

[audit-divmmc-gap-2026-10-10.md](audit-divmmc-gap-2026-10-10.md): gap list D1-D14 against `divmmc.vhd` / `zxnext.vhd`; the answer to "which register disables the automap" (NR #0A bit 4; NEXLOAD's
`res 4` on NR #06 is the DRIVE button NMI, the comment is from before core 3.01.10).

Done (11 new tests): the SPI byte in flight across a CPU speed change is rescaled (NextZXOS reads a sector across the 14 MHz switch: three duplicated bytes made Next3D Cube "No such file or dir"
and corrupt NEX data in general), the DMA waits for the SPI byte (the unit was wrong), the ROM-3-only automap entries need the MMU to map ROM at the fetch (RAM in slot 0 / 1 is the program's own
code), NR #0A bit 4 / NR #83 bit 0 are `automap_reset` (the latch goes at once), CONMEM does not beat MAPRAM, NR #BB bits 1:0 decide the NMI entry, NR #02 resets clear the DivMMC and Multiface, #E3 / #E7 /
#EB follow NR #83, NR #0A bits 7:5 are config mode only, the NEX loader releases the DivMMC and writes NEXLOAD's NR #06 / #08.

- [x] D8: only `ED 45` is `retn_seen` on the board (`im2_control.vhd` 137 / 191): the library's aliases return like RETN but do not notify (`opcodes-ed.inc` `Z80nRetnBody(notify)`, `Z80nOpcodes_Test.OnlyEd45ReportsRetnSeen`); the engine-to-machine path is `Z80NEngine_Test.OnlyEd45IsSeenAsRetnByTheMachine`
- [x] D13: a read before the SPI byte is done returns the old `miso_dat` and starts nothing (`spi_master.vhd` 108-132): `PortDecoder_Next::SpiRead` returns `_spiRx` of the byte before, test `NextBoot_Test` (the early read). Open nuance: `spi_begin` also fires on the last state clock (16 clocks after the begin, `state_last`) while `miso_dat` is only loaded 2 clocks later; ours treats the whole 16 clocks as busy
- [x] The CPU speed change (NR #07) is taken over at the instruction boundary: `zxnext.vhd` 5810-5818 loads `cpu_speed` at the first clock without MREQ / IORQ / M1 after the write; `PortDecoder_Next::SetCpuSpeed` now marks it pending and the M1 chain applies it with `Z80::ApplyHardwareTurboNow` before the next fetch (a frame start that comes first takes it over as before). The SPI byte in flight is rescaled at that instant (`_speedChangedAt`), the frame-start rescale stays for host speed changes
- [x] Next3D Elite Wireframe (2026-10-13): no board photo is needed - the program's source (`source-code/Olifiers-Next3D/main.c`) fixes the steady picture, and the emulator's matches it at all eight points checked (background colour 15, the three vertices the program plots black, the green fill of the three triangles, the blue outside): `tools/machines/next/nex-checks/elite_wireframe_check.py` (run against `unreal-qt elite.nex`). The three independent emulators already agreed pixel for pixel; now the source agrees too. What stays unchecked is only the border at the very end (magenta; key 1 toggles black) and the exact edge pixels of the Bresenham in `Render.asm`
- [x] Browser walker: `UNREAL_NEXB_*` (`core/tests/loaders/nex/nexbrowser_test.cpp`) is the in-tree version of the Browser path; the walker of `tools/machines/next/browser-drive` and the test could share their navigation (verified 2026-10-25: still open, moved to the Open list)
- [x] Power-on palettes (2026-10-13): measured by running the real boot ROM + TBBLUE.FW from zeroed palettes (the RTL's RAMs have no init): ULA 0 / 4 the 16 colours repeated, Layer 2 / sprites colour = index, the tilemap palettes 3 / 7 stay zero; the hard reset holds that state (findings-2026-10-12-uart-esp-copper-d2.md, 4c)
- [x] I/O traps (2026-10-13): NR #D8 bit 0 arms the +3 FDC trap (zxnext.vhd 2578-2602, 3825-3896): a read of #2FFD or #3FFD and a write of #3FFD latch the cause in NR #DA (1 / 2 / 3; NR #02 bit 4 reads it as a flag, a write of bit 4 = 0 clears it) and the written byte in NR #D9, and take the M1 NMI path (NR #06 bit 3); reports show `io_trap` modelled. Approximation: the cause is latched while no Multiface / DivMMC NMI is on its way (the RTL's nmi_accept_cause is the state machine idle or fetching)
- [x] Port #BFF5 and the exact AY decode (2026-10-13): a read of #BFF5 (#BFFD with A3 = 0) returns `AY_ID & 0 & register` of the selected chip (11 / 10 / 01 for chips 0 / 1 / 2, ym2149.vhd 220); #BFFD reads like #FFFD on +3 timing only; the AY ports need A2 = 1 and A1:A0 = 01 (zxnext.vhd 2646-2649, 2771), not just A1 = 0 as before
- [x] Read-backs of the frame-synced bits and NR #81 (2026-10-13): NR #05 bits 2 / 0 and NR #09 bits 1:0 are the effective copies taken at video_frame_sync (zxnext.vhd 5896, 5909, 6700-6710), NR #81 reads `ROMCS_n & stored 6:3 & 0 & 00` (6126). Not modelled: eff_nr_08_contention_disable latched at hc(8) = 1 in an idle bus cycle (5822) - the contention switch applies at once; the effect is at most half a line of contention
- [x] Joystick connector pin 7 (2026-10-13): NR #0B mode 00 = bit 0, mode 01 toggled by CTC channel 3's ZC/TO (bit 0 clear: only 0 -> 1), modes 1x the UART's TX (idle high, the waveform is not modelled), reset 1 (zxnext.vhd 3507-3534); `state next input` shows `io_mode.pin7`
- [x] The Pi header (2026-10-13; research-pi-accelerator.md section 4): NR #98-#9B read the PIN state with the peripherals owning their pins by NR #A0 / #A2 (`NextBoard::GpioPins`; GPIO 2 / 3 pulled up; `SetGpioInput` is the peer's hook); NR #2C / #2D / #2E read the Pi's I2S sample (10 bit, #200 silence, the NR #A2 mute / mono / EAR rules, zxnext.vhd 2358-2373, 6007-6015); the sample mixes into the output (audio_mixer.vhd 89-100) and its Schmitt-triggered EAR ORs into port #FE bit 6; the I2C mirror ANDs GPIO 2 / 3 into #103B / #113B reads with NR #A0 bit 3. Not modelled: the waveforms of the peripherals' output pins, a peer that streams I2S (NextPiPeer has no player), the I2C master's drive on GPIO 2 / 3
- [x] NR #02 bit 7 and the ESP (2026-10-13): the FPGA top (zxnext_top_issue*.vhd `bus_rst_n_io`) drives ONE net from NR #02 bit 7, a hard reset and a soft reset with the expansion bus on; the ESP's reset is on that net (registers.txt: "reset to the expansion bus and the esp wifi", the top's own comment "makes more sense if exp bus reset and esp reset are separated"). The ESP module is held while bit 7 is set and restarts at the release, and restarts on a hard reset and on a soft reset with NR #80 bit 7 (`EspModule::SetResetPin`); the earlier 'outside the core' note was wrong: it is in the top level of the same repository
- [x] Sprites, CLK_28 and the membrane in machine time (2026-10-25):
  - The sprite engine runs in machine time (`ScreenNext` sprite passes, `NextSprites::Fill` / `Output` / `PostFill`): one pass per line of the
    frame, below the grid and in the blank too (`spr_cur_vcount` = wvc + 1, zxula_timing.vhd 494-507), started 84 CLK_28 before the line
    buffer swap. Collision and too-many are posted at the clock of the write that caused them; a #303B read latches and clears them, an
    event on the read's own clock is lost (sprites.vhd). The flags no longer depend on drawing: a turbo frame or ScreenHQ off sets them at
    the same clocks. The pending events are in the state image (version 13). Tests `NextMachineTime_Test.ACollisionIsInTheStatusFromItsLineOnAndARead`,
    `TheFlagsAreTheSameWhenTheBeamDraws`.
  - NR #11 (issue 2 core): written in config mode only, 7 (HDMI) is VGA 0, else bit 0 picks 28 / 28.571429 MHz (zxnext.vhd 5208-5217). A
    change runs the top level's power-on reset (zxnext_top_issue2.vhd 771-783): the core is reset as by a soft reset, NR #11 and config mode
    stay, the ESP's reset pulses. The machine counts the same T-states; the real time follows CLK_28: frame pacing (`frame_duration_us`), the
    sound's playback ratio (`SoundManager::setMachineClockScale`) and the UARTs' baud rates. A hard reset is VGA 0. A soft reset now keeps
    config mode as it is (`nr_03_config_mode` changes on NR #03 writes only, zxnext.vhd 5146-5151; it was taken from the machine type). Test
    `NextMachineTime_Test.Nr11MovesCLK28InConfigModeAndResets`.
  - The membrane's shift advance / hold (membrane.vhd 177-232): a scan is 9 steps of 512 CLK_28 (zxnext_top_issue2.vhd 1179); a composite
    key's own matrix key comes from the previous scan, its CAPS / SYMBOL SHIFT from any of the last four, so the shift is a scan ahead of
    the key and two scans after it. NR #68 bit 4 clears the history. Test `NextExtendedInput_Test.TheMembraneShowsACompositeKeysShiftAScanAheadAndTwoAfter`.
