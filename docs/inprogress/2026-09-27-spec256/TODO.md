# TODO — Spec256 research complete, implementation not started

**Folder status (checked 2026-11-29):** research delivered 2026-09-27; no code (no `spec256` anywhere in `core/` or
`unreal-qt/`). Nothing blocks Phase R + E1; nobody on it.

## Delivered

- Full technical reference of the format and the Z80_GFX lockstep execution
  model ([spec256-format-and-mechanics.md](spec256-format-and-mechanics.md)).
- Resource catalog: emulators, FPGA cores, ~47-game catalog, tools, community
  links ([spec256-resources.md](spec256-resources.md)).
- Reference-implementation survey, primarily the local zxpoly tree with
  file/line evidence ([spec256-emulator-survey.md](spec256-emulator-survey.md)).
- unreal-ng integration analysis: 10 design decisions, 4-phase plan
  (R → E1 → E2 → I), extension-point checklist with file/line refs, risks,
  open questions ([unreal-ng-integration-analysis.md](unreal-ng-integration-analysis.md)).

## Not started

Everything else: no model, config, loader, renderer, TTD or automation code.

## Decisions needed before any implementation

1. **Track A vs B**: standalone `SPEC256` model now (Phase R is ~1–2 weeks,
   low risk) vs waiting for ZX-Poly Phase 1–2 and doing Spec256 as its
   Phase 4 ([2026-09-27-zxpoly](../2026-09-27-zxpoly/) §4, PLAN #43).
   The analysis recommends: Phase R + E1 can proceed independently; E2
   should ride the ZX-Poly scheduler if that program is approved.
   Update 2026-11-29: the ZX-Poly machine landed as four stock instances
   (`f680b0583` 2026-09-28), not as a lockstep core, so E2 needs its own look at
   that scheduler.
2. **TTD v2 Phase 1 first** (PLAN #40) if Phase I TTD capture is in scope —
   512 KB shadow RAM needs memory regions. Satisfied: engine memory regions
   on master since TTD v2 Phase 1 (2026-10-02).
3. ~~Fixture licensing~~ dropped: owner rule, no license questions; the
   zxpoly test ZIPs may be committed under `testdata/`.

## Next concrete steps (when picked up)

1. Fixture day: extract zxpoly's three test archives; freeze pixel bit order
   and palette triplet order by diffing against zxpoly renders.
2. Phase R slice list is §4 of the integration analysis; extension points in
   §5.
