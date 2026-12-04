# Bug Registry

> ### 📌 Registry System Rules & Annotations
> 1. **Grouping & Numbering:** Bugs are grouped chronologically by their discovery date. The bug number (`#X`) increments sequentially within that specific date group.
> 2. **Retention Policy:** A bug is removed from this tracker once it is fixed and verified; its history is in git (the fix commits reference `BUGS.md <date> #N`). A fix still waiting for a verification run is tracked in `PLAN.md` until then.
> 3. **Related Documents:** If a bug relates to functionality that is currently in progress, you must update the corresponding files in `docs/inprogress/*.md` and `PLAN.md` with relevant details or task dependencies.
> 4. **Methodology:** The tracking process (triage → confirmation → root cause → fix verification ladder) and the agent permission rules are defined in [`docs/testing/bug-tracking-guide.md`](../testing/bug-tracking-guide.md). Status markers: 🔴 Open → 🟠 Confirmed → 🔵 In Progress → 🟣 Fix Proposed → 🟢 Fixed (set by developer only).

---

## 2026-12-02

### 2026-12-02 #1 TTD coverage index not rebuilt after `SetEnableCoverageIndex(false)` (to verify)
Found during the test CPU cuts (owner's build-speed series): `TimeTravelController::SetEnableCoverageIndex(false)`
clears `coverageIndex`, and switching it on again does not rebuild it for the frames already recorded, so a query with
the index after an off / on toggle may see an empty index. The `TTD_ReverseSearchIndex` and coverage integration tests
toggle it (off, then on) inside one session. Status: open, to verify whether the queries fall back correctly or the
index must be rebuilt.

## 2026-11-30

### 2026-11-30 #1 gui_state `zoom` reports the logical zoom on a fractional DPR
On a 125 % desktop, after Scale 1, `gui_state` gives `zoom` 0.8 (logical widget size over the native size,
`guicontrol/src/screenbinding.cpp` `ScreenBinding::Publish`) while the picture is drawn at a whole device-pixel scale.
Known since the HiDPI scaling landing (`f8a544da6`). Status: open (the code still divides logical sizes).
