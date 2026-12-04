# Phase 1 debug info: implementation plan

Status: phase 1 done 2026-12-02 (S1-S3 a0dc6324f, S4-S5 7e0a17428, landed with 6f4492e98), except SDCC `.cdb` /
`.adb` ([TODO.md](TODO.md)); the next roadmap phase is `unreal-devd` / DAP. Started 2026-12-02. Builds Phase 1 of [prioritized-roadmap.md](prioritized-roadmap.md) the way
[debuginfo-reconciliation.md](debuginfo-reconciliation.md) recommends: on unreal-asm, not beside it. Model:
[unreal-ng-developer-toolchain-design.md](unreal-ng-developer-toolchain-design.md) §8.1-8.2.

## 1. Goal

A program built with sjasmplus is debugged by its source: every row of the disassembly shows its source line, a
step goes one source line, a run goes to a source line, all of it right for code in any RAM page, and a row whose bytes
in memory are not the bytes the build emitted says so instead of showing the wrong line.

Out of scope here: SDCC `.cdb` / `.adb` (a codec when a C project needs it), OS loader binding (§8.3, Phase 6),
triggers from `K` records (Phase 3: the records are read and kept, not acted on).

## 2. What the two debug files give

Measured on sjasmplus 1.23.1 (`DEVICE ZXSPECTRUM128`, a macro, an INCLUDE, a `:`-joined line, code in page 3):

| | SLD (`--sld`) | listing (`--lst`) |
|---|---|---|
| page of each instruction | yes (`T` record, page in the `DEVICE` model) | no |
| address | yes | yes |
| bytes | no | yes (all of them: long `DB` rows wrap, instructions fit) |
| file, line | yes, columns too (`15:1:18` for each part of a `:` line) | yes, line only |
| macro origin | yes (definition file and line) | `>` rows under the line that calls it |
| memory model | `Z` record: page size, page count, slot addresses | no |
| labels | `L` records with module, traits | label column |
| comment keywords | `K` records (`SLDOPT COMMENT break, log`; keywords cannot start with `@`) | no |

So one build gives a full model only from both: SLD for where, the listing for what. Either alone still works: SLD
alone has no byte check (lengths come from the next record, at most 4), a listing alone is a 64K CPU view.

## 3. Design

### 3.1 Library: `unrealasm/debuginfo/` (std-only, next to `symbols/`)

```text
DebugModule (unrealasm/debuginfo/module.h)
  files[]                          paths as the debug files name them
  model                            CompileMemoryModel {pageSize, pageCount, slots[]}; pageSize 0 = no device
  spans[]                          LineSpan {page (-1 = CPU address), address, length, data, source {file, line,
                                             columnBegin, columnEnd}, definition (macro origin), bytes (from the
                                             listing; empty for an SLD alone)}, in emission order
  lines[]                          SourceLine {file, line, text, address, spans[]}: the listing's rows
  keywords[], keywordNames[]       Keyword {source, page, address, text}: SLDOPT COMMENT keyword comments
  symbols                          SymbolSet (the existing sjasmplus-sld / sjasmplus-lst label codecs)
  index                            (page + 1) << 16 | offset, offset = address & (pageSize - 1) with a device
```

- `ReadSld(bytes)`: `Z` whole, `T` into spans (columns, macro origin), `K` into keywords, `L` through the existing
  codec and as length boundaries. Lengths: up to the next instruction or label of the same page, at most 4.
- `ReadListing(bytes)`: the row grammar of the old `ListingParser` moved in (both row forms, `# file opened`, merged
  continuation rows, labels), giving lines with bytes and spans of page -1.
- `Merge(sld, listing)`: in each listing byte run, the SLD spans of the same (file, line) take their bytes and exact
  lengths; bytes no instruction holds become `data` spans in the page of the code around them. SLD spans the
  listing lacks stay, with the warning "N SLD instructions are not in the listing (another build?)".
- `Find(page, address)` / `FindAll(address)`: the span covering a byte, binary search over the index.

### 3.2 Emulator: binding and staleness (`core/src/debugger/listing/`)

- Binding: a compile page is the machine's RAM page of the same number when the page sizes match. For 8K pages
  (Next): physical 8K page p → 16K page p/2, offset (p & 1) * 8K. A module without a device (listing alone, or
  SLD with page -1) is bound to the CPU view: an address is looked up whatever is mapped there.
- Lookup by CPU address: the page mapped at the address's window (`Memory`) → (page, offset) → line. Code in page 3
  shows its lines only while page 3 is at `#C000`.
- Staleness, per line: the line's listing bytes compared with memory at the bound place. A line whose bytes differ
  is `stale` (rebuilt binary not loaded, overwritten, self-modified); without listing bytes it is `unchecked`. A
  module check (`CheckBytes`) counts the spans: matching / differing / unmapped (a page the machine lacks) /
  unchecked; it reads each span where the build put it, whatever is mapped now.
- A listing alone (no pages): of the lines covering an address, the one whose bytes are in memory wins (code of
  pages 1 and 3 both at `#C000`).
- `ListingParser` stays the one owner (`DebugManager::GetListingParser`), now a facade over `DebugModule`: its
  current API keeps working, `LoadListing` takes `.lst` or `.sld` by content and pairs the sibling (`x.sld` with
  `x.lst`) when it is there.

### 3.3 One surface layer

`step_line` and `run_to_line` were written four times (RunControl, CLI, Lua, Python) and `source_at` in each plane.
Now: `SourceControl` (`core/src/debugger/listing/sourcecontrol.h`: Load, SourceAt, Status, LineNode) and
`RunControl::StepLine` / `RunToLine`; every plane (CLI `listing`, Python / Lua `listing_*`, REST `/listing/*` with
the new `GET /listing/status`, WebSocket through REST, MCP `manage_symbols` with the new `listing_status`) turns its
input into a call and the reply into its output. A line node: line, file, has_code, address, address_end, size,
source, page, column, column_end, macro_file, macro_line, data, check (match / differs / unchecked), stale.

StepLine compares lines by identity (the old code compared numbers only: line 10 of an included file equalled line
10 of the main one); RunToLine stops at the line's first byte in its page.

### 3.4 Debuggers

- Embedded disassembler (unreal-qt) and eCat: a source column (`file:line` and the source text) when debug info is
  loaded; stale rows marked and the reason in the tooltip; a menu toggle, on by default once a module is loaded.

## 4. Steps (each one landed on its own after its checks)

| # | Step | Checks |
|---|---|---|
| S1 | Library module: `ReadSld` in full, `ReadSjasmplusListing`, `Merge`, lookup; fixtures made by sjasmplus | unreal-asm tests |
| S2 | `ListingParser` facade, page binding, staleness; the existing listing tests unchanged | core tests |
| S3 | One surface layer and the new fields on all planes; MCP `manage_symbols` | core + MCP live tests |
| S4 | Source column in both debuggers | Qt tests (Mac + Linux), eCat self-check |
| S5 | Recipe and docs: `.recipe/` source-level debugging, command-interface chain | path fixer |

## 5. Status

| # | State |
|---|---|
| S1 | landed a0dc6324f (2026-12-02): unreal-asm `DebugInfo_*` tests |
| S2 | landed a0dc6324f: `ListingBinding_Test` (page binding, stale, listing alone, SLD alone), old listing tests unchanged |
| S3 | landed a0dc6324f: SourceControl, RunControl line identity, CLI / Lua / Python / REST / MCP moved; MCP live 48/48 incl. test_debuginfo.py |
| S4 | landed 7e0a17428 (2026-12-02): `ListingParser` reads under a shared lock (`SourceInfoAt` never waits: busy during a load), the Qt disassembler's source column (`DisassemblySourceColumn`, Debug > Metadata > Source Lines, GUI plane `metadata.set` `source`), eCat's listing (`--debug-info`, self-check); the tooltip of both: the source line highlighted amid ±4 lines (`sourcetip.h`); Qt tests Mac + Linux |
| S5 | landed 7e0a17428: recipe `.recipe/analysis/symbols-listings-and-source-stepping.md`, command-interface §7.4, WebAPI / CLI / Python / Lua / MCP docs, toolchain design §9 keywords without `@` |
