# TODO — Borrowings from Inspeccy

Design: [README.md](README.md). Steps, dependencies and states: [plan.md](plan.md) (the step table there is the
source; this list follows it).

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
- [x] 13. F8 agent skill package (package, installer, link test, the agent A/B contender `skills`; the A/B run itself waits for the owner: it costs model use)
- [x] 16. Field trials on real games and demos, recipes ([10](10-field-trials.md)): 6 faults fixed (section timer
  period nesting and budget, invariants places, MCP format enum, MCP plan description, plan failure digits), 6 new
  recipes, the section timer recipe updated
- Found in the trials, outside this plan (not done):
  - `analyze_performance coverage_read` and `capture_media audio_status` answer a header line only in text; the data
    is in `structuredContent`, which agents do not get by default (`response_format: json` works around it)
  - the 128K ROM's work-area labels (`$5B00-$5BFF` in RAM 5: `STRIP2`, `STOO`, `OLDAF`) name a program's own code
    placed there (irq report, peephole report)
- Deferred: 14 (F9 asm layout), 15 (F1 Qt-free `unreal-run`)
