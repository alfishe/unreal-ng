# TODO — ZX DLSS GigaScreen / Temporal Effects (2026-09-27)

**Status (2026-11-29):** requirements and designs done. On master: plane B in the ZX renderer with `capture/planeb`
and the server-side TTD clip export (`a1af7e743`, 2026-09-28); the core `TemporalEffects` with the fixed ZX DLSS
de-flicker algorithms (mod-tpgw family) on a worker thread, A/V-synced, on every surface (`fa7f7a0e2`, 2026-09-30;
thread pool `bc0930786`, SIMD `a4cb5f5c5` / `3c8d74e54`; Sprinter ZX mode `4bcde3680`, 2026-10-03). Not built: the
`blend` mode in the core (frame blending stays in unreal-qt `FrameHistory`), `adaptive`, the GigaScreen analyzer,
the mixer store, P0c / P0d and everything from P1 on; nobody on it.

## Documents
- [requirements.md](requirements.md) — R-1..R-30
- [design-analysis.md](design-analysis.md) — analysis algorithm, case catalog
- [design-mixers.md](design-mixers.md) — mixer store, formula language, calibration
- [temporal-effects-manager.md](temporal-effects-manager.md) — one core manager, modes off/blend/adaptive/dlss
- [test-plan.md](test-plan.md) — inputs, generators, gates, goldens, benchmarks
- [prior-art.md](prior-art.md) — other emulators' de-flicker
- [optimization-ideas.md](optimization-ideas.md) — backlog + SIMD candidates
- [rollout.md](rollout.md) — phases P0–P10, T0–T4, flags, exit criteria
- [reference-across-the-edge.md](reference-across-the-edge.md) — recording, clip, first-pass effect map, golden clip candidates

## Next (value order, per rollout.md)
1. ~~Record the full Across the Edge TTD; first-pass effect map~~ (done 2026-09-28, prototype extractor in scratch). P0b: clip format + extractor in the tree; synthetic generator (periods 3–5 needed: the demo is period-2 material).
2. P0a: plane B capture + raw frame copy + `capture/screen/raw`, `capture/planeb` - plane B and `capture/planeb` done 2026-09-28 (`a1af7e743`); `capture/screen/raw` not built.
3. P0e: Temporal Effects Manager skeleton; `blend` mode ported with parity test; `adaptive` baseline - the manager with the `dlss` mode done 2026-09-30 (`fa7f7a0e2`); `blend` port and `adaptive` not built.
4. P1 → P2: Metadata Manager core, then GigaScreen analyzer in observe-only mode; whole-demo statistics.

## Related
- [Look-Ahead Manager](../2026-09-27-lookahead-manager/TODO.md)
- [Metadata Manager](../2026-09-27-metadata-manager/TODO.md)
- Roadmap: [04 §3.1](../2026-09-21-roadmap/04-zxdlss-semantic-layer-and-multiplayer.md)
