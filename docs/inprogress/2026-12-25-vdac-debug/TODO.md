# TODO — VDAC2 / VDAC4 debugging and profiling

Design and status: [README.md](README.md) (the status table there is the source). PLAN.md row #130. Items 4, 3 and 6
landed on master on 2026-12-25.

- [x] 1. FT812 display log (`displaylog`): each swap asked for and applied, how long each list was held (eve-emu
  b98ed81 vendored); landed
- [x] 1b. The callers of a host swap request and of a RAM_G writer (`callers`, `ShadowCallStack`); landed
- [ ] 1c. `eve-replay --display-log` (asked of eve-emu 2026-12-26), then vendor it
- [x] 2a. The shown display list decoded with the state at every vertex, CALL and MACRO expanded (`displaylog list`,
  eve-emu 88cb56c vendored); landed
- [x] 2b. The display log keeps each shown list: `displaylog list frame=N` / `event=N`; landed
- [x] 3. Wait accounting (`waits`), `frame_cost` wait / work, the HALT time restored
- [x] 4. `PM` / `PW` physical RAM in conditions, the progress compare of two builds
- [x] 5. RAM_G write hazard under the shown list: `displaylog start hazards=true` (eve-emu `1bd0912`); landed
- [x] 6. TS-Conf DRAM reads, writes and cache hits per instruction in `cpuprofile`, export `instructions`
- [x] 7. A picture of frame N of an `.evr`: `bin/eve-replay <file> --png N out.png` built with the emulator; landed

## Asked by the R-Type port (2026-12-26), not scheduled

The owner decides what is taken up.

- [x] R1. SPI / DMA conflicts: each bus finding carries the PC's physical page and label; new rule
  `dma_register_while_busy` (a DMA register written while the SPI DMA runs); a breakpoint on the machine event
  `bus_finding` stops at the instruction
- [x] R2. Two `.evr` captures compared picture by picture (per swap: the list up to `DISPLAY`, the coprocessor bytes,
  the `RAM_G` writes), aligned by best match: [`tools/vdac/evrcmp`](../../../tools/vdac/evrcmp/README.md) (the port's
  `streamcmp.py` made a tool: the same offset and verdict on R-Type's builds, each differing picture described)
- [ ] R3 (asked of eve-emu: `eve-replay --hazards`). `RAM_G` writes into memory the shown or pending list reads, the bitmap size from `BITMAP_SIZE` (the rows
  drawn), not the layout height: item 5 with the capture as input
- [x] R4. Input at a condition: the key schedule's gates `if(COND)` (a frame-end condition) and `bp(ID)#N` (N more
  hits of a breakpoint; a counting one is the N-th pass of the PC); the items after a gate count from it (every plane)
- [x] R5. Key names: the "Unknown key" error guesses a near name and lists the valid ones (every plane); `escape`,
  `alt`, `altgr`, `ctrl` accepted for the PC keys
- [ ] R6. Seen by the port, not looked into: with interleaved CPU / DMA bytes reaching the FT812 (a build broken on
  purpose), `run_frames` did not return within 10 s (about 4 s per 200 frames otherwise): find out whether the chip
  or the card spins on such a stream
