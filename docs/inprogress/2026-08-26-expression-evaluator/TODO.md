# TODO — Expression evaluator (2026-08-26)

**Status (2026-11-29):** the evaluator exists as the breakpoint condition engine
(`core/src/debugger/breakpoints/breakpointcondition.*`: tokenizer, compiler, stack VM; `87beafff2`, 2026-10-26),
not as a separate `ExpressionEvaluator`. Left: watch expressions in the debugger (surface #2); nobody on it.

## Progress
- [design.md](design.md) complete (324 lines): C-like expression language
  (registers, flags, memory derefs, labels, arithmetic/comparison), tokenizer /
  parser / evaluator split, integration points for watch, conditional
  breakpoints and DeZog conditions.
- Consumer waiting on it: `../2026-08-17-conditional-breakpoints/` Phase 1
  (slices 1a–1h) and the debugger watch/UI surfaces.

## Remaining (value order)
1. ~~**Core evaluator**~~ - done 2026-10-26 (`87beafff2`) as `breakpointcondition.*`. (`expressionevaluator.{h,cpp}`): parse → evaluate →
   value/error channel, per design; unit tests with the design's grammar
   examples.
2. ~~**Surface #1: conditional breakpoints**~~ - done 2026-10-26 (`87beafff2`), Qt field 2026-11-05 (`2320bcd26`). — the design's first consumer and
   the reason this ranks in PLAN T2 (see `../PLAN.md` item #6).
3. **Surface #2: watch expressions** in the debugger (evaluate-on-break,
   change highlighting).
4. ~~**Surface #3: DeZog condition expressions** (DZRP parity)~~ - done 2026-10-26 (`87beafff2`: `dezogcondition.cpp`; GDB agent expressions and ZRCP too).

## Pointers
- Cumulative plan: [`../PLAN.md`](../PLAN.md) — item #6 (T2).
- Hot-path cost budget already established by the conditional-breakpoints
  performance work — evaluate on break only, cache per-stop.
