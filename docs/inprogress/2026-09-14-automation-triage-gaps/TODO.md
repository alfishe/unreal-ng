# TODO — Automation triage gaps program (2026-09-14) — ACTIVE UMBRELLA

**Status:** active. This folder is the live gap tracker for the automation
program; it supersedes `../2026-08-26-automation-gaps/`. Items checked against
the code 2026-11-29 (PLAN #4, #9, #14, #15, #16); [recommendations.md](recommendations.md)
was last synced 2026-09-15.

## Progress
- **Done:** P0-1..P0-4 (model/session attribution, `34546478` + `cab13b99`),
  P1-2 (PortTag/paging state across all interfaces, `fde6f905`), P1-3, P1-5,
  P2-1 (mouse routing + `mouse` aspect); four-interface parity replication of
  all done surfaces (2026-09-15); `GetVideoModeName` identity fix with
  regressions.
- **Done (TTD coverage evaluation):** TD-2 (`212b7098`), TD-3 phase 1
  (`372c3840`), TD-4 bookmarks (`f4fdcf74`).

## Remaining (priority order from recommendations.md)
1. ~~**P1-1** — mode-aware screen state~~ — done in `f0ff08e5`: one
   `DeviceState::Screen` report on every surface, `/state/screen` no longer
   returns the literal `"standard"` (PLAN #3 / #42a retired).
2. ~~**TD-1** — finish first-class TTD in MCP~~ — done in `2d7f6030` /
   `e6c9f21b` (every TTD route in `time_travel`, `inspect_state` `ttd` aspect,
   `docs/features/mcp` section); PLAN #2 retired.
3. ~~**TD-6** — TTD docs truth pass~~ — done in `57947394` / `730487d4`
   (interface references rebuilt from the code, shared TTD Session Rules);
   PLAN #1 retired.
4. **P1-4** — porttrace rules (noise filtering per decode semantics).
5. ~~**P2-2** — MoonSound automation section~~ — state reports on every
   surface 2026-09-28, control by the slot card and the mixer rows; the
   remainder (port-map rows) is in the [MoonSound TODO](../2026-09-13-moonsound/TODO.md).
6. **P2-3** — capabilities discovery endpoint (`GET /capabilities`, PLAN #9):
   not built (checked 2026-11-29), nobody on it. ~~**P2-4** — GS/Covox device
   state~~ — `/state/audio/gs` (+ `/stats`) on every surface.
7. **P3-1..P3-3** — per-machine resources, triage recipes, ROM catalog
   (checked 2026-11-29):
   - [ ] P3-1 (PLAN #14): `unreal://machine/profi`, `tsconf`, `sprinter`, `p2666`, `gmx` are served
     (`mcp-resources.cpp`); `atm-turbo`, `zx-evo`, `pentagon1024`, `moonsound` are missing (nobody on it)
   - [x] P3-3 tape-load ordering rule (G-7 docs half): load the media before `ttd/start`, documented in
     `.recipe/analysis/ttd-recording.md` and `ttd-visual-inspection.md` (TD-6 `579473943` 2026-09-28); the
     record-then-reverse pattern in `.recipe/analysis/ttd-reverse-debugging.md`
   - [ ] P3-3 optional `machine_selftest` MCP tool (PLAN #15): not built, nobody on it
   - [ ] P3-2 (PLAN #16): ROM page titles on WebAPI / CLI / MCP (`de7252636` 2026-11-02); the `rom` aspect is
     missing on Lua / Python, the catalog (`ROM::_signatures`, 28 entries) has not grown to every shipped ROM, no
     `unidentified` report
8. TTD coverage gaps G-1..G-10 remainder: TD-3 phase 2 (`POST /memory/dump` +
   `TempFileTracker` → PLAN #4; not built, checked 2026-11-29, nobody on it), ~~TD-5 timeline~~ (done 2026-11-01, `b0615018a`), ~~TD-7~~ (coverage
   `probe` / `scan` / `summary` built 2026-09-17; nothing more planned, owner 2026-11-27), TD-8 (code half -
   search-window reporting - done 2026-09-28, PLAN #25 retired; the recipe
   half: record-then-reverse in `.recipe/analysis/ttd-reverse-debugging.md`, the load-before-start rule in
   `ttd-recording.md`).

## Pointers
- Cumulative plan: [`../PLAN.md`](../PLAN.md) — item #4 (T1) lives here; #1 and #2 are retired.
