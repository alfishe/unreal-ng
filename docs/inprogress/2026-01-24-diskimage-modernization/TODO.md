# TODO — DiskImage modernization (2026-01-24)

**Status (2026-11-29):** mostly delivered by other tracks (media manager, storage manager, save policy). Left:
per-sector change tracking / heatmaps and the multi-instance sharing policy (owner decision). The README and
[implementation-plan.md](implementation-plan.md) are the original 2026-01-24 plan and its questions.

## Progress
- **Phase 2 (write protection): shipped** at the WD1793/DiskImage level with
  tests — see [`../2026-01-24-wd1793-test-coverage/DONE.md`](../2026-01-24-wd1793-test-coverage/DONE.md).
- **Phase 1 (variable sector sizes / non-standard layouts): superseded** by the
  universal track model (`../2026-09-02-universal-track-model/`, flux-level
  MFM/FM codecs, per-track geometry).
- Format conversion: partially covered by the track model + tape/disk
  inspection APIs (`tape_disk_api.cpp`, `basic_api.cpp`).

## Remaining (value order)
1. [x] **DiskManager** (Phase 4): the media manager owns every medium and slot, insert / eject / write protect shared
   by the GUI and every automation surface (`bcf783f90` 2026-09-28 and the storage manager phases,
   [2026-09-28-storage-manager](../2026-09-28-storage-manager/TODO.md)).
2. [x] **Safe-save modes** (Phase 5): the save policy on eject and close (strategies delta / commit / write-back /
   discard / ask, `onConflict` refuse / keep-both, D-8, `b39919c64` 2026-10-10) answers open questions 2 and 4.
3. [ ] **Change tracking / heatmaps** (Phase 3): only a dirty track count exists (`Medium`, `dirtyTrackCount`); no
   per-sector flags, no session heatmap (checked 2026-11-29, nobody on it).
4. [ ] Multi-instance sharing policy (open question 1): not decided, waits for the owner. ~~SD/HDD management (open
   question 5)~~: done by the storage manager's IDE / SD slots.

## Pointers
- Cumulative plan: [`../PLAN.md`](../PLAN.md) — DiskManager item (T4).
