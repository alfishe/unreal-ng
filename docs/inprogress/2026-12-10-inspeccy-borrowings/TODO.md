# TODO — Borrowings from Inspeccy

Design: [README.md](README.md). Steps, dependencies and states: [plan.md](plan.md) (the step table there is the
source; this list follows it). Landed on master on 2026-12-11 (all but the deferred 14 and 15).

- [x] 1. F4 interrupt counters: the per-frame pulse latch, edge / expiry / accept / NMI / rollover / wrapping windows
- [x] 2. F4 event capture, guards, `irq` verb
- [x] 3. F3 section timer: accumulated clock, percentiles, budgets, period sections
- [x] 4. F2 shared check evaluator (L3 experiments moved onto it)
- [x] 5a. `BreakpointManager`: `stopsDirectRun` taps
- [x] 5. F2 plan engine and the `plan` verb on every plane
- [x] 6-7. `unreal-qt --headless --plan`, headless plan cases, determinism
- [x] 8. F7 SSIM / WAV comparison library and tools
- [x] 9. Acceptance on Across the Edge
- [x] 10. F3 profile path trie and folded export
- [x] 11. F6 live invariants
- [x] 12. F5 peephole analyzer
- [x] 13. F8 agent skill package (package, installer, link test, the agent A/B contender `skills`; the A/B ran after step 16: skills no worse, cost -9 % / -5 % within the spread, 08 §5)
- [x] 16. Field trials on real games and demos, recipes ([10](10-field-trials.md)): 6 faults fixed (section timer
  period nesting and budget, invariants places, MCP format enum, MCP plan description, plan failure digits), 6 new
  recipes, the section timer recipe updated
- Found in the trials, outside this plan, fixed after step 16:
  - MCP reads that answered a headline only (`coverage_read`, `coverage_gaps`, `audio_status`, `audio_result`,
    `vdac2_capture_status`, the assembler and symbol scans, `models`, ZX-Poly, flash): the route's own text, else
    its fields; `coverage_read` lists the ranges (`McpTools_Test.ReadsAnswerTheirDataInTheText`)
  - a data label (the 128K ROM's work area: `STRIP2`, `OLDAF`) no longer names a code address in the `irq`,
    peephole and profile reports (`LabelManager::CodeWhere`, `LabelManager_test.CodeWhereNamesCodeNotData`); the
    ROM's paging routines there are code labels and still name what sits at their addresses
- Deferred: 14 (F9 asm layout)
- 15 (F1): built as `unreal-runner` on 2026-12-12 (branch `unreal-runner`); the design items it does not cover yet are listed in [01 Implementation](01-headless-runner.md#implementation-2026-12-12)
