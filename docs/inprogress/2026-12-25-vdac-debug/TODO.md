# TODO — VDAC2 / VDAC4 debugging and profiling

Design and status: [README.md](README.md) (the status table there is the source). PLAN.md row #130. Items 4, 3 and 6
landed on master on 2026-12-25.

- [x] 1. FT812 display log (`displaylog`): each swap asked for and applied, how long each list was held (eve-emu
  b98ed81 vendored); on branch `vdac-debug`
- [x] 1b. The callers of a host swap request and of a RAM_G writer (`callers`, `ShadowCallStack`); on branch `vdac-debug`
- [ ] 1c. `eve-replay --display-log` (asked of eve-emu 2026-12-26), then vendor it
- [x] 2a. The shown display list decoded with the state at every vertex, CALL and MACRO expanded (`displaylog list`,
  eve-emu 88cb56c vendored); on branch `vdac-debug`
- [x] 2b. The display log keeps each shown list: `displaylog list frame=N` / `event=N`; on branch `vdac-debug`
- [x] 3. Wait accounting (`waits`), `frame_cost` wait / work, the HALT time restored
- [x] 4. `PM` / `PW` physical RAM in conditions, the progress compare of two builds
- [x] 5. RAM_G write hazard under the shown list: `displaylog start hazards=true` (eve-emu `1bd0912`); on branch
  `vdac-debug`
- [x] 6. TS-Conf DRAM reads, writes and cache hits per instruction in `cpuprofile`, export `instructions`
- [x] 7. A picture of frame N of an `.evr`: `bin/eve-replay <file> --png N out.png` built with the emulator; on branch
  `vdac-debug`

## Asked by the R-Type port (2026-12-26), not scheduled

The owner decides what is taken up.

- [ ] R1. SPI / DMA conflicts: the bus analyzer's `dma_collision` already reports CPU `#57` / `#77` accesses during an
  SPI DMA (pc, frame); missing: the PC's physical page, DMA register writes (`#1AAF..#28AF`) while a DMA is active,
  a break on a finding
- [ ] R2. Two `.evr` captures compared picture by picture (per swap: the list up to `DISPLAY`, the coprocessor bytes,
  the `RAM_G` writes), aligned by best match; the port's prototype `streamcmp.py` (in the port's own repository,
  `scratch/tools/`: best offset within +-60 pictures by brute force; a `RAM_G` write on the other side of a swap
  shows as two differing pictures)
- [ ] R3. `RAM_G` writes into memory the shown or pending list reads, the bitmap size from `BITMAP_SIZE` (the rows
  drawn), not the layout height: item 5 with the capture as input
- [ ] R4. Input at a condition (a memory word reaches a value, a PC hit the N-th time) instead of a frame number
- [ ] R5. Key names: the "Unknown key" error lists the valid names; `escape`, `altgr`, `alt` accepted as aliases
- [ ] R6. Seen by the port, not looked into: with interleaved CPU / DMA bytes reaching the FT812 (a build broken on
  purpose), `run_frames` did not return within 10 s (about 4 s per 200 frames otherwise): find out whether the chip
  or the card spins on such a stream
