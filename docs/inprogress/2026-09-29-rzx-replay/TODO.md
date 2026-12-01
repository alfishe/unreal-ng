# TODO — RZX replay integration (2026-09-29)

> TTD index: [docs/emulator/design/debugger/time-travel-debug/README.md](../../emulator/design/debugger/time-travel-debug/README.md)

**Status (2026-11-30):** R0-R3 (playback) done 2026-09-29; TTD records while an RZX plays since 2026-10-04 (`030e83cf0`); R4 (recording) done 2026-11-30 except RZ-F18 (rollback points). Left: the rest of R5 (import, export) possibly later, low priority; the RZ-N1 / RZ-N2 benchmark gate for playback not measured (recording off: design §12 as built). PLAN row **#27** (T2).

## Documents
- [requirements.md](requirements.md) — why a loader is not enough (four run-time mechanisms), scope, functional (RZ-F1…F21), non-functional (RZ-N1 zero cost when off … RZ-N7), automation / UI, tests and acceptance.
- [design.md](design.md) — the design, the decisions (§17) and what was built (§18 As built).
- [step-work-gate.md](step-work-gate.md) — how RZX sits on master's per-step gate (applied).

## Done
- [x] §17 decisions (recommended options; miniz shared with SZX).
- [x] R0: `RzxReader` / `rzx::File`, bounded inflate, parser tests and fuzzing.
- [x] R1: player on the per-step gate (`kStepWorkRzx`), `IN` substitution, fetch count from R, forced interrupts, strict / tolerant desync, shortcut and live-input locks, start snapshot of every format (SZX included), model check.
- [x] R2: `RzxLauncher` (model switch), WebAPI + OpenAPI, MCP `rzx_playback`, CLI `rzx`, Lua, Python, Qt (open, stop, status bar), `NC_RZX_PLAYBACK`, docs, recipe `.recipe/media/play-rzx.md`.
- [x] Seek: keyframes owned by the player (budget, thinning, freed on stop), `SeekRzx` on every surface, Qt popover on the status bar label (user request).
- [x] Qt status bar `TTD nn%` while positioned in TTD history (user request).
- [x] R3: the SNA and Z80 loaders read from memory too (`Emulator::LoadSnapshotData`, `ApplySnapshotData`); start snapshots without a temporary file; snapshot blocks between input blocks applied at the frame boundary (RZ-F9), checked against SkoolKit on a two-block recording (`cases/multiload-join.rzx`, `rzxjoin.py`).
- [x] Fixtures `testdata/loaders/rzx` (6 archive recordings, SkoolKit expected states, external snapshot, MEMPTR case); tools `tools/verification/rzx`.

## Next
- [ ] Benchmark gate (RZ-N1 zero cost when off, RZ-N2 overhead while playing) - measured when the shared machine is quiet (result goes to design §18).
- [x] R4: recording (RZ-F16, RZ-F17), 2026-11-30: `RzxWriter` in the codec (`loaders/rzx/rzxwriter.h`), `RzxRecorder` on the player's hooks (`IN` through the shared `IRzxInTap` pointer `rzxIn`, the R-delta fetch count and the frame close behind its own step-work bit `kStepWorkRzxRecord`), SZX start snapshot, `RzxSession::StartRecording` / `StopRecording`; a reset, a snapshot load, a model / ROM change, a state transfer and the emulator's end write the file (coordinator `EndRecording`). Every plane: CLI `rzx record` / `rzx stop`, REST `rzx/record` (+ OpenAPI), MCP `rzx_playback` `record`, Lua / Python `rzx_record`, actions `rzx.record`, readout `media.rzx`. Tests: writer round trip, recorder bookkeeping, record → strict play to the same state (registers, R, RAM, `#7FFD`) on 48K programs (DI across the pulse, EI : NOP : DI, HALT with and without interrupts, keyboard and floating-bus `IN`s), 128K and Pentagon ROMs with keys; session rules. Design §12 as built.
- [ ] RZ-F18: snapshot blocks during a recording (insert / roll back).
- [ ] An RZX written here played in Fuse / SkoolKit (cross-emulator check of the frame close rule).
- [ ] R5: TTD interop - possibly later, low priority. Done: the player state as a TTD blob (`RzxPlayback`, id 57) and TTD while playing, seeks inside the playback (`030e83cf0`, 2026-10-04). Left: RZX -> TTD import, TTD -> RZX export (also PLAN #122 F4). Not planned (owner 2026-11-17): `rzx/seek` through the engine (RZX keeps its own key-frame store), a session replayable without the RZX file.
- [ ] More real recordings for +3 and Scorpion (none found yet; RZX Archive reachable only through the Internet Archive, rate-limited).

## Pointers
- Cumulative plan: [`../PLAN.md`](../PLAN.md) — #27, #64, #40.
- SZX: [../2026-09-29-szx-snapshots/](../2026-09-29-szx-snapshots/DONE.md).
- TTD port journals: [ttd-port-read-journal.md](../../emulator/design/debugger/time-travel-debug/ttd-port-read-journal.md).
- Research: `docs/inprogress/2026-09-28-debugger-family/rzx-ttd.md` (not yet in master).
