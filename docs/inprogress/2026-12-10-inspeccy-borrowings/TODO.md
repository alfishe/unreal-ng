# TODO — Borrowings from Inspeccy

Design: [README.md](README.md). Steps, dependencies and states: [plan.md](plan.md) (the step table there is the
source; this list follows it).

- [x] 1. F4 interrupt counters: the per-frame pulse latch, edge / expiry / accept / NMI / rollover / wrapping windows
- [ ] 2. F4 event capture, guards, `irq` verb
- [x] 3. F3 section timer: accumulated clock, percentiles, budgets, period sections
- [x] 4. F2 shared check evaluator (L3 experiments moved onto it)
- [x] 5a. `BreakpointManager`: `stopsDirectRun` taps
- [ ] 5. F2 plan engine and the `plan` verb on every plane
- [ ] 6-7. `unreal-qt --headless --plan`, headless plan cases, determinism
- [ ] 8. F7 SSIM / WAV comparison library and tools
- [ ] 9. Acceptance on Across the Edge
- [ ] 10. F3 profile path trie and folded export
- [ ] 11. F6 live invariants
- [ ] 12. F5 peephole analyzer
- [ ] 13. F8 agent skill package
- Deferred: 14 (F9 asm layout), 15 (F1 Qt-free `unreal-run`)
