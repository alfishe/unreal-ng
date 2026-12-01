# TODO — Realtime monitoring / segmentation (2026-02-23)

**Status:** the design here is not built (no `SEGMENTATION_MAP` SHM section, no
`GenericTagClassifier`, no widget; verified 2026-11-29). Its target app,
`unreal-log-viewer`, is no longer in the tree. Code / data classification landed by
another route: the layered memory markup (`core/src/debugger/markup/`), whose
runtime layer comes from the L0 access facts and whose analysis layer comes from the
L2 runs (`b5806b33b`, `dc688c5c0`, on every plane `d15b88305`, all 2026-11-05).

## Progress
- [segmentation_analysis.md](segmentation_analysis.md) — idle-loop ground
  truth (48K/128K), two concrete classifier bugs specified (wrong sysvars
  range `$5B00–$5CBF`, model-blindness) with the exact required fix.
- [segmentation_widget_design.md](segmentation_widget_design.md) — Qt widget
  design (222 lines).

## Remaining (value order)
1. [x] **Segmentation engine**: superseded by the memory markup's runtime and
   analysis layers (code / data / instruction starts from the access facts and the
   L2 claims; `b5806b33b`, `dc688c5c0`, 2026-11-05). The SHM classifier of the
   analysis is not planned.
2. **Live segmentation widget**: a realtime CODE/DATA view over the memory
  markup. The design targets the removed `unreal-log-viewer` and needs a new host;
  nobody on it.
3. Feeds from memory tracker / TTD — long-run segmentation over recorded
   sessions (natural follow-on, not designed yet).

## Pointers
- Cumulative plan: [`../PLAN.md`](../PLAN.md) — segmentation widget + analyzers
  items (T4).
- Related design: [`../2026-01-14-analyzers/block-segmentation.md`](../2026-01-14-analyzers/block-segmentation.md).
