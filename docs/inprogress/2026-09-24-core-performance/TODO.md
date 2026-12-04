# TODO — Core performance and gating review

**Status (2026-11-29):** partly done through later perf work (below); the rest open, nobody on it. This folder holds
one large review document
([unreal-ng-core-perf-and-gating-review.md](unreal-ng-core-perf-and-gating-review.md))
covering ~50 findings across CPU hot path, peripheral gating, sound-device
quiescence, port I/O and feature-gating defects (sections A–I). Priority
order is §I in the review doc itself.

## Done and verified

- **E1 — TurboSound `handleFrameEnd()` called twice per frame.** Fixed in
  `soundmanager.cpp` (removed the redundant second call at the former
  `:652`, kept the first which drains TSFM's word queues before the mix).
  Verified with a new regression test,
  `core/tests/emulator/sound/audioactivityindicators_test.cpp`
  (parameterized AY/FM), confirmed to catch the exact duplicate-post
  regression when the removed call is reintroduced. Full suite green
  (3299/3299). Committed in `5f965a07` (2026-09-24).

## Done by later work (checked against the code 2026-11-29)

- **§B quiescence (G1, M1/M3, TSFM):** idle cards in standby, GS / NeoGS / MoonSound / TSFM advance in closed form
  while idle (`bd4692633`, 2026-10-13; NeoGS idle sleep `92ab8dc1f`, 2026-10-09). G2's IFF guard is in the sleep
  check (`Z80CpuIntPossible`).
- **§B.3 / B.4 (T1 / T2):** the AY and the TSFM sleep through silence, quiet runs rendered in one go (`7a0b15608`,
  `3c7a3fdf2`, 2026-10-17/18; decimator quiet runs `c75b89351`, `1aa3565ee`).
- **D1 (b), (c):** the port decoders' page text and the WD1793 status text are built only when the level logs
  (`851c0df76`, 2026-10-18). D1 (a), the module check in `MLOGINFO` / `MLOGWARNING` / `MLOGERROR`, is not done.
- **C.1, partly:** contended and overlay fast reads without the virtual call (`b0516da09`, `f864d8619`, `0b7161714`,
  2026-10-18/19); the debug read's bookkeeping inlined (`8ad71cf48`, 2026-11-21).
- **§A, partly re-done another way:** the ZX renderer draws whole cells (`f4c8f1ca0`) with NEON / SSE2
  (`1c79a3f14`, 2026-10-19).

## CPU step / HALT idle cycle (paused by the owner 2026-10-21)

Landed (2026-10-21): `84bd01d6e` (the opcode fetch inlined into `Z80Step`), `460a4bbbe` (halted idle fetches in one
go on the plain step), `629e43bfa` (halted idle in one go through the Profi v5 video wait: the bus overlay's
`RepeatFetchPureUntil` stretches), `82efbc98c` (halted idle on TS-Conf: `NextAssertT`, `IdleFetchesUntil` /
`OnIdleFetches`; 3.5 MHz BASIC idle 921 -> 332 us a frame).

Deferred to a later cycle (owner: "more cycles later"):
- rare instruction-start checks;
- HALT phase B: contended 48K / 128K (the ULA period-8 pattern per line window, reusing the stretch mechanism);
- inner-loop redesign; prefix-handler inlining;
- TS-Conf HALT at 14 MHz (arbiter waits).

Dropped: removing the `LatchFramebuffer` copy (not worth it; reasons in
[heavy-machines-perf analysis §5](../2026-10-13-heavy-machines-perf/analysis.md#not-proposed)).

Measuring: interleaved base / prototype rounds ([performance-guidelines.md](../../guidelines/performance-guidelines.md));
the second binary of a pair read about 1.8 % faster in an A/A run: correct for it.

## Checked open on 2026-11-29

- E2: `Memory::SyncToDisk` still runs twice per frame (`Core::FinishCPUFrame` and the main loop), with `msync`.
- F8: `isEnabled` still on the fast-load trap paths (`diskfastload.cpp`, `tapefastload.cpp`).
- C.2: per-instruction `OnCPUStep` stepping is still the model (no catch-up sync).

## Everything else in the review

Not re-checked item by item since the review (2026-09-24) — see the review doc's own executive summary (§0) and suggested
order of work (§I) for the full, prioritized list (re-landing the lost
2026-08-04 perf round in §A, sound-device quiescence in §B, the per-
instruction catch-up sync rework in §C, port I/O path fixes in §D, the
remaining §E per-frame overheads, and the feature-gating defects in §F).
