---
name: unreal-reverse
description: Understand an unknown ZX Spectrum program in the Unreal NG emulator - what code runs, where its state lives, which routine does what - from recordings and the analysis layers (coverage, code/data split, review queue, exports to sjasmplus / SkoolKit / symbols). Use for reverse engineering a game or demo, not for fixing a known bug.
---

# Reverse engineering in Unreal NG

Preconditions: an `unreal-qt` over MCP ([setup](../../../../.recipe/_common/setup.md)); the program's medium
(tape, disk, snapshot). `help:true` on any tool lists its actions.

## Pick the depth

| Goal | Start with |
|:--|:--|
| One question (where is the score, what does this key do) | [program-state-reverse](../../../../.recipe/articles/program-state-reverse.md): run it, find the state by the write history, not by diffing screenshots |
| A reviewed disassembly with names | [reverse-engineering](../../../../.recipe/analysis/reverse-engineering.md): capture, coverage, review queue, experiments, export, gates |
| Sources that rebuild byte for byte | [game-reverse-pipeline](../../../../.recipe/articles/game-reverse-pipeline.md), the case layout in [game-reverse-case](../../../../.recipe/articles/game-reverse-case.md) |

## Rules

- **Capture from the program's own medium**, the way a user loads it: loaders, decrunchers and relocations run, and
  the recording shows where the code really lands ([analysis layers](../../../../docs/emulator/analysis/analysis-layers.md)).
- **Run answers what reading cannot.** Which code ran, which bytes were only read, who wrote a byte: coverage, the
  write journal, `find_last`. Read the code to name what the run proved, not to guess what it does.
- **One L1 over several recordings** (title, play, death, level 2) before calling code dead.
- **Experiments on clones**: a muted clone of the machine for "what if this byte were 0", never the reference run.
- **Interrupt handlers** are found and costed by the layers; do not hunt them by breakpoints.
- **Symbols**: import what exists before naming ([symbols-import-export](../../../../.recipe/analysis/symbols-import-export.md)).
- **Banked code**: an address alone is not a routine on a 128K; keep the page with it.

## Cheapest calls

A script or an access trace answers in one call what an MCP call per frame answers in hundreds. Prefer
`run_until` with a condition, a recording with a query, and `analysis` exports over stepping. Coverage and
analyzers: [code-coverage-and-analyzers](../../../../.recipe/analysis/code-coverage-and-analyzers.md); memory search
and named regions: [memory-search-map-and-regions](../../../../.recipe/analysis/memory-search-map-and-regions.md).

## Report

What is known with the evidence for each claim (a recording, a query, a rebuild check), what is only named by
reading, and what is left: unreviewed ranges and code no recording reached.
