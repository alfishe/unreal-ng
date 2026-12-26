# TODO — VDAC2 / VDAC4 debugging and profiling

Design and status: [README.md](README.md) (the status table there is the source). PLAN.md row #130. Items 4, 3 and 6
landed on master on 2026-12-25.

- [x] 1. FT812 display log (`displaylog`): each swap asked for and applied, how long each list was held (eve-emu
  b98ed81 vendored); on branch `vdac-debug`
- [ ] 1b. The callers of a host swap request (the PC is the game's shared SPI routine), and `eve-replay --display-log`
- [x] 2a. The shown display list decoded with the state at every vertex, CALL and MACRO expanded (`displaylog list`,
  eve-emu 88cb56c vendored); on branch `vdac-debug`
- [ ] 2b. The display log's entries carry the decoded list (after 1)
- [x] 3. Wait accounting (`waits`), `frame_cost` wait / work, the HALT time restored
- [x] 4. `PM` / `PW` physical RAM in conditions, the progress compare of two builds
- [ ] 5. RAM_G write hazard under the shown list (needs eve-emu RAM_G hazard ranges)
- [x] 6. TS-Conf DRAM reads, writes and cache hits per instruction in `cpuprofile`, export `instructions`
- [ ] 7. A picture of frame N of an `.evr` (eve-emu b01ea45 vendored: `eve-replay --png`; the unreal-ng side next)
