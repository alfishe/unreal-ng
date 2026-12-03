# TODO: unreal-ng Developer Toolchain Implementation

## Status
Design only (checked 2026-11-29): architecture and roadmap written; no `unreal-devd`, `libunreal-debuginfo`, DAP, LSP or VS Code extension code. Pieces built by other work are checked off below. PLAN #51; nobody on it.

## Design References
- [unreal-ng-developer-toolchain-design.md](unreal-ng-developer-toolchain-design.md)
- [prioritized-roadmap.md](prioritized-roadmap.md)

## Implementation Roadmap & Progress

- [ ] **Phase 0 — Core Automation API & Deterministic Mutation Foundations**
  - [ ] R1: Owner-scoped declarative object sets (`devd:proj`, `mcp:sess`)
  - [x] R2: Event stream (WebSocket/SSE lifecycle & debug notifications) - WebSocket side on master: debugger events `edc7b0237` 2026-10-03, the topic hub (PLAN #23, 2026-10-27); SSE not built
  - [ ] R3: Lifecycle semantics & object persistence rules
  - [ ] R4: Safe-point journaled mutations (`TTDExternalEvent`)
  - [ ] R8: Version negotiation & API schema handshake

- [ ] **Phase 1 — Normalized Debug-Info Engine (`libunreal-debuginfo`)**
  - [x] Reconciled with unreal-asm (2026-10-09, [debuginfo-reconciliation.md](debuginfo-reconciliation.md)): `.sym`, `.map`, `.lst` labels, SLD labels and the containers exist; build on the library, not beside it
  - [x] unreal-asm `debuginfo/` module: SLD v1 `T` / `K` / `Z` / `L` / `F` in full, sjasmplus `.lst` lines, merged into one `DebugModule` (a0dc6324f, [phase1-debuginfo-plan.md](phase1-debuginfo-plan.md) S1)
  - [ ] SDCC `.cdb` / `.adb` into the same module
  - [x] Core normalized debug-info model (R5) for sjasmplus: `DebugModule` (files, lines, spans with page, columns, macro origin, bytes)
  - [x] (Compile page, address) → line lookup through the page mapped now; StepLine compares line identity (S2-S3)
  - [x] Module load binding & staleness: the build's bytes against memory per span, `stale` on every plane (S2-S3)
  - [x] `ListingParser` as a facade over the model, `SourceControl` one layer for CLI / WebAPI / MCP / Python / Lua (S2-S3)
  - [x] Source column in the Qt disassembler (Debug > Metadata > Source Lines) and eCat (`--debug-info`) (S4); recipe and docs (S5)

- [ ] **Phase 2 — `unreal-devd` Daemon MVP, DAP Adapter & VS Code VSIX**
  - [ ] Standalone `unreal-devd` executable core & IPC client
  - [ ] Project model & zero-config parser (`DEVICE`, `SAVETRD`, `SAVESNA`, `SAVENEX`)
  - [ ] DAP server (launch, attach, breakpoints, stepping, TTD reverse step, memory inspector)
  - [ ] Headless emulator runner orchestration
  - [ ] Platform-specific VSIX bundling & extension MVP

- [ ] **Phase 3 — Source-Declared Trigger Engine & Action Classes**
  - [ ] Registry-driven trigger engine generalization
  - [ ] Trigger compiler over the SLD `K` records (read since phase 1): `break`, `log`, `watch`, `assert`, `budget`, `trace` (plain words: sjasmplus refuses keywords starting with `@`)
  - [ ] Action classification & determinism matrix (observe, annotate, mutate, control, delegate)
  - [ ] Retroactive query backend over TTD timeline

- [ ] **Phase 4 — Z80 / sjasmplus Language Server Protocol (LSP)**
  - [ ] LSP server implementation in `unreal-devd`
  - [ ] AST parsing & structured build diagnostics
  - [ ] Go-to-definition, references, symbol rename, completion
  - [ ] Model-aware hover stats (T-states, flags, contention, struct layouts)
  - [ ] Real-time coverage & T-state gutter overlays

- [ ] **Phase 5 — Advanced Developer Workflows & Quality Assurance Tools**
  - [ ] Edit-and-replay pipeline & first-divergence detector
  - [ ] Host-directory virtual FAT/TRD volume with TTD COW overlay
  - [ ] Asset pipeline & `INCBIN` safe-point hot-swap
  - [ ] Z80 unit test runner & pytest plugin
  - [ ] `unreal-dev bisect` regression tool

- [ ] **Phase 6 — Declarative OS Awareness & Multi-Task Debugging**
  - [ ] Declarative OS descriptor specification & parser (NedoOS descriptor)
  - [ ] Module-load binding & loader traps
  - [ ] Task-as-thread mapping (`qXfer:threads`, `qXfer:osdata`)
  - [ ] Page-ownership violation triggers & argument-decoded syscall event stream

- [ ] **Phase 7 — Visual Tooling, Webviews & Custom Editors**
  - [ ] Low-latency shared memory 50fps screen/audio stream (`R6`)
  - [ ] VS Code webviews: live screen, raster timeline (code vs beam), TTD timeline
  - [ ] Custom editors for TRD, SCL, TAP, and SCR image formats
  - [ ] Notebook API integration for interactive playbooks
