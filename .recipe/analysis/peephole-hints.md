# Recipe: Peephole hints from executed code (what the code does for nothing)

Goal: find instructions that, on every execution seen, did work the code did not need: a register loaded with the
value it already held, `OR A` with the carry already clear, `CALL X : RET`. Ranked by the T-states they would save
over the run. For tuning your own code, or for reading someone else's (an unrolled routine shows up as the same hint
at many addresses).

| Question | Use |
|:--|:--|
| Where does my code waste T-states, ranked? | `peephole start`, run the hot part, `peephole report` |
| Only speed, or only size? | `report profile=speed` / `size` |
| Which sites were left out as self-modifying? | `report smc=true` |
| Count a TTD replay of a recorded run too | `start replay=true` |

Reference: [docs/emulator/analysis/peephole.md](../../docs/emulator/analysis/peephole.md) (the rules, sites, pairs,
cost). Answers captured live (2026-12-11) on Binary Love I (`testdata/loaders/z80/Binary Love I.z80`, Pentagon).

> **How to use the sections:** [MCP](#mcp-preferred) is preferred. Use [WebAPI](#webapi) inside host-side
> Python/bash pipelines or when MCP is unavailable ([_common/transports.md](../_common/transports.md)).

## The rules in one place

- **Free when off.** On, the analyzer looks at every executed instruction (about +8 % host time a frame).
- **Evidence, not proof:** a hint holds for the runs seen. Another path, the flags or the timing (a raster effect that
  needs the exact T-states) may need the instruction. A hint on data that happens to execute is possible.
- **Self-modifying sites** (bytes that changed between executions) are left out of the ranking and counted.
- The rules: `redundant_load`, `load_from_register`, `inc_dec`, `ld_half`, `ld_pair`, `rr_no_carry`,
  `carry_already_clear`, `call_ret`.

## MCP (preferred)

```text
emulator_manage   {"action":"preset","model":"pentagon","replace":true}
load_software     {"path":"/abs/testdata/loaders/z80/Binary Love I.z80"}
peephole          {"action":"start"}
control_execution {"action":"run_frames","frames":1000}
peephole          {"action":"report","top":8}
```

```text
Peephole hints: 234 finding(s) over 866 instruction sites (1647549 instructions), min_ratio 1.00, profile both; 241644 T-states would be saved in this run
66 site(s) changed between executions (self-modifying code): left out (smc=true lists them)
  1. $5B13 RAM 5   STOO+3         ld b,h           -> drop it        redundant_load: B already equal to H (3340/3340); -13360 T (4 x 3340), -1 B
  2. $C27C RAM 6                  ld bc,$0000      -> drop it        redundant_load: BC already held $0000 (952/952); -9520 T (10 x 952), -3 B
  3. $C478 RAM 6                  ld bc,$0000      -> drop it        redundant_load: BC already held $0000 (952/952); -9520 T (10 x 952), -3 B
  4. $C250 RAM 6                  ld hl,$0000      -> drop it        redundant_load: HL already held $0000 (949/949); -9490 T (10 x 949), -3 B
  5. $C64B RAM 6                  ld hl,$0000      -> drop it        redundant_load: HL already held $0000 (949/949); -9490 T (10 x 949), -3 B
  6. $C1AE RAM 6                  ld a,$00         -> drop it        redundant_load: A already held $00 (952/952); -6664 T (7 x 952), -2 B
  7. $C3AA RAM 6                  ld a,$00         -> drop it        redundant_load: A already held $00 (952/952); -6664 T (7 x 952), -2 B
  8. $C5A9 RAM 6                  ld a,$00         -> drop it        redundant_load: A already held $00 (952/952); -6664 T (7 x 952), -2 B
... 226 more (top=N lists more, up to 1000)
Not proven: the instruction may matter on a path that did not run, its flags or timing may matter, it may be data. T-states exclude contention.
```

How to read it:
- **A line:** the site (address, page, label), the instruction, the suggestion, the rule with the evidence (952 of
  952 executions), then what it would save over this run (T-states = the instruction's cost x executions, bytes).
- **The same hint at `$C1AE`, `$C3AA`, `$C5A9`** (and `$C27C` / `$C478`, `$C250` / `$C64B`): one routine copied
  three times (an unrolled or generated loop). Fix the generator, not three places.
- **`ld b,h` at `$5B13`, 3340 times:** the hottest single site. `STOO+3` is the 128K ROM's paging routine at `$5B10`
  (a code label); the demo put its own code there, so the name means nothing here. Data labels of that area never
  name a site.
- `smc=true` lists the 66 self-modifying sites; `min_ratio` below 1 also shows hints that held on most executions.

Work loop for your own code: fix the top hints, reload, `peephole {"action":"start","reset":true}`, run the same
part, compare the total T-states saved; confirm the routine's time with [section-timer-markers](section-timer-markers.md).

## WebAPI

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/peephole/start" -H 'Content-Type: application/json' -d '{}'
curl -s -X POST "$BASE/emulator/$EMU_ID/run_frames" -H 'Content-Type: application/json' -d '{"frames":1000}'
curl -s "$BASE/emulator/$EMU_ID/peephole/report?top=8&profile=speed" | jq -r '.text'
curl -s -X POST "$BASE/emulator/$EMU_ID/peephole/stop"
```

## Pitfalls

- Timed code (multicolour, raster bars, beeper sound) needs its exact T-states: a "drop it" there breaks the effect.
- A hint seen 3 times is weak evidence; read the count against the routine's real workload.
- Run the part you care about only: a title screen's loop dominates a run that never left it.
