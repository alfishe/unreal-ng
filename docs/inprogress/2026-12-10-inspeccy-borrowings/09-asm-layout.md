# F9. Bank layout and paging contracts for assembly projects (deferred)

Part of [Inspeccy borrowings](README.md). Priority P3, deferred: written down so the idea is not lost; no work
planned before F1-F8.

## 1. What Inspeccy has

- `--asm-layout`: regions declared in a JSON file (page, start, end label, limit expression); the report shows used
  and free bytes per region and rejects overfull or inverted regions.
- `--asm-banks`: per-routine paging contracts (`requires`, `returns`, `clobbers` slot → page); a bounded control
  flow walk inside the declared ranges that follows immediate NEXTREG mapping changes and direct calls. It reports
  wrong mappings as errors and unknown ones as unverified.
- `--asm-query`: a symbol's source body, direct callers and callees, from SLD + sources.

## 2. Where it would fit in unreal-ng

- `core/src/3rdparty/unreal-asm` already computes layouts and converts symbol formats (`zxasm`, `symconv`). A
  layout report is a small addition there: regions + SLD → used / free.
- The paging contract checker fits the L2 static analysis (`analyzers/analysis/`). That code already follows
  control flow; it would gain slot-mapping state and contracts.
- The source query overlaps the planned `xrefs` (`docs/inprogress/2026-10-30-debug-metadata/design.md`). Do it
  there, not separately.

## 3. Cost and tests

Offline only, no emulator cost. Tests would follow Inspeccy's `test_asm_index.cpp` pattern: a generated SLD and
sources with known regions and contracts, each error kind once. Decision to start: when a real project (a NedoOS
program, a Next game) asks for it.
