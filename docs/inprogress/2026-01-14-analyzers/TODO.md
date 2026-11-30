# TODO — Analysis tools beyond TRDOS analyzer (2026-01-14)

**Status (2026-11-29):** partially done — the analyzer framework and the TRDOS analyzer shipped;
the CPU time profile (`5b02bc85b`, 2026-11-06) books interrupt entries to their routines and has per-routine beam
bins (1/64 of the frame), a first coarse piece of item 3. The four analyzers below are still design-only; nobody on
them.

## Progress
- Analyzer architecture landed (analyzer manager + WebAPI/CLI analysis surface).
- TRDOSAnalyzer shipped and verified — tracked in
  [`../2026-01-21-trdos-analyzer/DONE.md`](../2026-01-21-trdos-analyzer/DONE.md).
- Data-collection extensions largely delivered by the automation program
  (memory-management commands, port tracing, call trace, opcode profiler).

## Remaining (value order)
1. **Interrupt analyzer** — [interrupt-analyzer.md](interrupt-analyzer.md) design
   (699 lines), zero code. Highest remaining value: explains IRQ storms/latency
   in automation triage sessions.
2. **Routine classifiers** — [routine-classifiers.md](routine-classifiers.md)
   design (984 lines): library/SMC/self-modifying classification. No code.
3. **Beam-to-execution correlation** — two designs
   ([beam-to-execution-correlation.md](beam-to-execution-correlation.md),
   ...-alt.md); no correlation engine. Pairs naturally with the ULA beam widget that exists. The CPU profile's
   `beam` bins (`5b02bc85b`) give per-routine time by frame position only.
4. **Block segmentation** — [block-segmentation.md](block-segmentation.md);
   overlaps `../2026-02-23-realtime-monitoring/` (also TODO).

## Pointers
- Cumulative plan: [`../PLAN.md`](../PLAN.md) — segmentation/analyzers items (T4).
- Raw session data captured in [session-ses_4416.md](session-ses_4416.md) is the
  natural test corpus for any of the above.
