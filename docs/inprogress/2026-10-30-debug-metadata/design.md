# Debug metadata: what the debugger knows about an address

Status: draft for the owner's review (2026-10-30), no phase implemented (2026-11-30). The M1 start on the branch
`label-routines` was never committed and is gone; `Label` has no `size` or `doc` yet. Tracked as [PLAN #126](../PLAN.md).

The Qt debugger (`debuggers/qt`, started as POC 041) now shows
labels next to the listing, a bank strip and one address menu. To get from there to what a modern IDE gives, it needs
more than names: where a routine starts and ends, what it takes and returns, what a byte is, who reads it, how often
it ran, which OS call a `RST #10` is, and which source line produced it. Most of these facts already exist somewhere in
the core, in separate places. This document lists them, names the gaps, and proposes one model and one query that
every view and every automation plane reads.

## 1. What exists

| Source | What it knows | Where |
|---|---|---|
| Symbols | name, place (CPU view or physical page + offset), kind (code, data, const, port, entry, local), size, parent, module, source position, short comment, aliases, provenance; sets with priorities (user 1000000, ROM bundles 50) | `unreal-asm` `symbols/symbol.h`, [symbols tdd](../2026-10-05-unreal-asm/symbols/tdd.md) |
| LabelManager | the CPU view of the symbols (`Label`), paged lookup, `NC_LABEL_CHANGED` | `core/src/debugger/labels/labelmanager.h` |
| SymbolControl | one surface layer for symbols behind WebAPI, CLI, MCP, Lua, Python, Qt | `core/src/debugger/labels/symbolcontrol.h` |
| ROM bundles | label files matched by ROM page SHA-256; the 48K map has a description on almost every entry | `data/symbols/manifest.json` |
| Listing | sjasmplus `.lst` lines, flat 64K; source stepping | `core/src/debugger/listing/listingparser.h` |
| Debug-info plan | modules, lines with macro origin, segments with hashes, types, SLD keywords, runtime bindings, staleness | [toolchain design §8](../2026-09-21-devtools-roadmap/unreal-ng-developer-toolchain-design.md), [reconciliation](../2026-09-21-devtools-roadmap/debuginfo-reconciliation.md) |
| Analysis L0 | per byte: fetched as opcode or operand, read, written, stack, by which instruction, when | [analysis-layers.md](../../emulator/analysis/analysis-layers.md#l0-access-facts) |
| Analysis L1 | routines (entries, blocks), call graph (call, rst, tail, dispatch, indirect, interrupt), loops, live-in / live-out registers, clobbers, read / write / exec ranges, ports, T-states, record fields, data flow, branch conditions | `core/src/debugger/analyzers/analysis/l1model.h` |
| Analysis L2, L3 | regions with a kind (code, text, font, sprite, records, pointer table, ...) and confidence; findings with a status (observed, inferred, confirmed, refuted); review decisions that become names, titles and comments | [analysis-layers.md](../../emulator/analysis/analysis-layers.md#l2-structure-and-the-draft) |
| OS analyzers | TR-DOS, DSS, NedoOS: detection by profile, decoded system calls, tasks, page ownership, file handles, findings | `core/src/debugger/analyzers/{trdos,dss,nedoos,osaware}` |
| OS descriptors (plan) | declarative task table, syscall entry and argument decoding, loader trap for module binding | [toolchain design §14](../2026-09-21-devtools-roadmap/unreal-ng-developer-toolchain-design.md#14-os-awareness) |
| Machine events | `esxdos_call`, `divmmc_map`, FDC commands, DMA, interrupts | [platform debugging](../2026-10-27-platform-debugging/README.md) |
| Counters | memory profiler (per page and per address R / W / X), coverage, port trace (with PC), call trace, opcode profiler, TTD coverage | [memory-counters](../../../.recipe/analysis/memory-counters.md), [port-trace](../../../.recipe/analysis/port-trace.md), [calltrace](../../../.recipe/analysis/calltrace-and-opcode-profiler.md) |

What is missing is not data but the joins: the debugger cannot ask "what is known about #0028" and get the ROM map's
description, L1's routine, the counters and the OS call in one answer.

## 2. What a modern IDE has that we lack

Measured against IDA, Ghidra and VS Code with DeZog, per entity.

### 2.1 Routines

| Need | Today | Proposed |
|---|---|---|
| Start and end | label only; L1 after a build | routine query (§4.2) with the bounds' origin |
| Several entries, shared tails, chunks | L1 (`shared`, blocks) | L1's blocks through the query |
| Signature: registers in, out, flags out, clobbered, stack effect | L1 observes live-in / live-out / not restored | `Signature` on the symbol, declared or taken from L1 (§3.3) |
| Inline arguments after the call (`RST #28` calculator bytes, `RST #08` error code, `CALL print` followed by a string) | none; the listing decodes the bytes as code | `inline` in the signature: what follows the call and how long it is; the disassembler and the static trace skip it |
| Does not return (`JP #0000`, error exits) | none | `noreturn` flag: the trace ends there, step over does not wait for a return |
| Error convention (`CF` set on error, `A` = code) | none | `errors` in the signature, used by the OS call decoder |
| Long description | none | `doc` (Markdown) on the symbol, from a bundle's docs folder or typed by the user |

### 2.2 Variables and data

| Need | Today | Proposed |
|---|---|---|
| Type: byte, word, pointer to X, string (with its terminator: zero, bit 7, length byte), array, record, table of pointers | L2 kinds without element types | `type` on the symbol: a reference into a type table (§3.4) |
| Records and structures (sjasmplus `STRUCT`, SDCC types) | L1 record fields; SLD skips `STRUCT` | type table filled from SLD, SDCC `.cdb`, and L1 fields after review |
| Enumerations and bit flags (`FLAGS` system variable, port bits) | none | enum / flag sets in the type table; the dump and the registers show `FLAGS = #0C (K-mode, new key)` |
| Who reads and writes it | L0 (last reader, writer), L1 ranges | cross references (§3.5) |
| Value history | TTD memory-at, write journal | link from the address menu |

### 2.3 Comments and navigation

| Need | Today | Proposed |
|---|---|---|
| Line comment, block comment above a routine, repeatable comment (shown wherever the address is used) | one short `comment` per symbol | comment kinds on a separate per-address store (§3.6) |
| Bookmarks, navigation history (back / forward) | none | per-program user data (§3.7); history in the UI |
| Cross references: who calls, who jumps, who reads, who writes, which `IN` / `OUT` | call trace, L1 call graph, L0 | `xrefs(address)` merging static (decoded operands) and dynamic (L0, L1, call trace) |
| An overview strip of the whole space (IDA's navigation band) | bank strip only | heatmap tabs and a navigation band (§5.3) |

### 2.4 Sources

| Need | Today | Proposed |
|---|---|---|
| Address to source line, macro origin | flat 64K listing table | the debug-info line table of the reconciliation plan, keyed by physical page + offset |
| A program loaded by an OS into pages it chose | none | module binding from the OS descriptor's loader trap (toolchain §8.3) |
| Stale sources (rebuilt, not reloaded; overwritten) | ROM bundles only (by hash) | segment hashes; the listing marks a stale binding instead of showing wrong lines |

### 2.5 OS-aware debugging (TR-DOS, esxDOS, DSS, NedoOS, CP/M)

| Need | Today | Proposed |
|---|---|---|
| A call gate shown as the call it is: `RST #10 ; DSS F_OPEN (C=#11) HL="FILE.TXT"` | DSS and NedoOS analyzers decode at run time, not in the listing | the descriptor's syscall table: number register, name, arguments, results, error convention; the listing decodes statically when the data flow gives the number (`LD C,#11` before `RST #10`), at run time from the registers |
| The OS's own symbols, tasks, pages | per OS in code | descriptor + bundles per OS build (TR-DOS 5.03/5.04T, esxDOS 0.8.x, DSS 1.70/1.71, NedoOS) |
| Per-task view: which task owns this page, a task's symbols | NedoOS / DSS analyzers know owners | the bank strip and the pages tab show the owner; module bindings per task |

### 2.6 Runtime facts in the listing

| Need | Today | Proposed |
|---|---|---|
| How often a line ran, its share of T-states | memory profiler, opcode profiler, L1 | a heat column in the listing (§5.2) |
| What a line read, wrote, which ports | L0, port trace | marks on the row, counts in the tooltip |
| Branch taken / not taken | L1 `BranchCondition` | arrow thickness or a `73 % taken` mark |
| Code never run in this session | coverage | a dimmed row (bounded claim: "not run in this session") |

## 3. The model

### 3.1 Layers and precedence

Every fact has a **source** and a **status**, the statuses of L3:

| Layer | Source examples | Status |
|---|---|---|
| user | typed in the debugger, a review decision | confirmed |
| declared | a label file, a ROM bundle, SLD, an OS descriptor | declared |
| observed | L0 / L1 from a recording, counters, call trace | observed |
| inferred | static trace, L2 detectors, the next label | inferred |

Where two layers disagree the higher row wins in the view, and the lower one stays visible in the tooltip and on the
automation planes (a conflict is reported, never dropped: symbols G-6).

### 3.2 Symbol additions (unreal-asm)

`Symbol` keeps its fields and gets:

| Field | Meaning |
|---|---|
| `doc` | long description, Markdown subset (headings, lists, code, links to other symbols as `[[NAME]]`, images relative to the bundle). Started in M1 |
| `signature` | §3.3, routines only |
| `type` | a type name from the type table (§3.4), data only |
| `flags` | `noreturn`, `interrupt`, `volatile` (a variable changed outside the code: a port mirror, a frame counter) |

`Label` (the CPU view) gets `size` and `doc` (M1) and the routine query; it stays a view, as decided in symbols P-3.

The native file (`*.usym.json`) writes them; the other codecs read what their format has: SkoolKit routine
descriptions and register sections (`R` lines: `R HL Address of the string`) map to `doc` and `signature`, SLD
`STRUCT` to the type table, the 48K map's text after `;` stays `comment`.

### 3.3 Signature

```json
{"in":  [{"reg": "HL", "doc": "address of the string"}, {"reg": "B", "doc": "length"}],
 "out": [{"reg": "A", "doc": "the key code"}, {"flag": "C", "doc": "set when no key"}],
 "clobbers": ["BC", "DE"], "preserves": ["IX"], "stack": 0,
 "inline": {"kind": "bytes", "length": 1, "doc": "error code"},
 "errors": {"flag": "C", "code": "A"}}
```

- `inline` kinds: `bytes` (fixed length), `until` (a terminator byte, or bit 7 set), `calculator` (the Spectrum
  FP calculator's literals up to `#38`), `table` (length from the first byte). The listing shows the inline bytes as
  data, the static trace resumes after them.
- L1 proposes a signature from what a build observed (live-in, live-out, not restored); a review accepts it into the
  user set. Declared signatures are checked against L1 and a mismatch is a finding.

### 3.4 Type table

One table per symbol set: `u8`, `u16`, `s8`, `s16`, `ptr<T>`, `char[n]`, `zstring`, `b7string` (last char with bit
7), `pstring` (length byte), `array<T, n>`, records (named fields at offsets with types), enums and flag sets (value
or bit to name). Sources: SLD `STRUCT`, SDCC `.cdb`, sjasmplus `ENUM` equivalents, L1 record fields after review, and
hand-written tables for the system variables (`FLAGS`, `TV_FLAG`, `MODE`, TR-DOS `#5D0E..`). The dump, the registers
and the address menu format a typed address by its type.

### 3.5 Cross references

`xrefs(location)` answers a list of `{from, kind, count, source}`: kinds `call`, `jump`, `rst`, `read`, `write`, `in`,
`out`, `pointer` (an immediate later used as an address, L1 data flow). Static references come from decoding the
operands of the listing around (cheap, always there); dynamic ones from L0, L1 and the call trace when a session has
them, with counts. The address menu gets "Who calls / jumps here", "Who reads / writes"; the result opens as a list
that navigates.

### 3.6 Comments

A per-address store next to the symbols (a set like the user set, so it saves, merges and exports): `line` (end of
the row), `before` (block above, IDA's anterior), `after`, `repeatable` (shown at every operand that points here).
`Symbol.comment` stays the short one-line description. Exporters write what their target takes (SkoolKit has all
four; a `.sym` file none).

### 3.7 Per-program user data

The user set, comments, bookmarks, types, review decisions and module bindings of one program persist together, keyed
by the content hash of the program's segments (and the ROM pages' hashes), so loading the same game again brings its
names back. Where it lives (next to the image, in the profile folder, in a project file) is an owner decision (§9).

## 4. The query

### 4.1 Describe

`DebugMetadata::Describe(location)` and `DescribeRange(from, to)` in core, one place that merges §3's layers for an
address (CPU view through the current mapping, or a physical page + offset): symbol(s), routine, type and value, comments,
OS call at this row, source line, counters, xrefs count. Each part says its source and status. The views paint from
it; the planes answer it. Reads never stop the emulation thread (the rule of polled WebAPI reads): it reads the
symbol index (lock-free), the analysis results (immutable after a build), and counters as a snapshot.

### 4.2 Routines

`RoutineAt(location)` and `Routines(from, to)` answer `{name, start, end, entries, bounds, status, doc?, signature?}`.
The bounds, by precedence:

1. **declared**: the symbol's `size` (SkoolKit, z88dk, SLD, user);
2. **observed**: L1's routine when a build covers the address (blocks, entries, shared tails);
3. **inferred, traced**: a static trace from the label (follows branches inside, stops at `RET`, `JP` out, a
   `noreturn` call, skips `inline` arguments), limited by the next routine start;
4. **inferred, next label**: up to the next code label; shown paler.

A routine start is a symbol of kind `entry` or `code`, not `local`; L1 entries and the call trace's CALL targets add
starts (the `analysis` set, auto-named `sub_8A3C`, priority below the bundles).

## 5. The debugger (`debuggers/qt`)

### 5.1 Listing

- Routine blocks: alternating light tints, a thin rule at the start, paler when the bounds are inferred.
- The label tooltip: name, comment, doc (plain text until the rich tooltip experiment chooses a renderer), signature,
  bounds and their source.
- Inline arguments shown as data rows under the call.
- OS calls decoded in the instruction column's comment.
- Source line as a second line or a split view when a module is bound.

### 5.2 Counters in the listing

A narrow column left of the address, and marks on the row, only while a counter session exists:

| Mark | From | Shown |
|---|---|---|
| execution heat | memory profiler X, or L1 | a bar, log scale, the count in the tooltip |
| reads / writes by this instruction | L0 | `R` / `W` dots, the target and count in the tooltip |
| port I/O | port trace (per PC) | `I` / `O` dot, port and count |
| branch | L1 | taken share on the arrow |
| not run | coverage | dimmed row |

The view reads the counters of its visible rows as a snapshot at a stop and at a low rate while running; nothing is
added to the emulation's hot path (the counters exist only while their session runs).

### 5.3 Heatmap tabs and navigation

A **Heat** tab in the memory pane, one map per measure:

- execute / read / write per address of the CPU view (256 x 256 cells), or per physical page (one row per page, the
  same layout as the pages tab's grouping);
- ports: a 256 x 256 map of the 16-bit port, IN and OUT;
- coverage and L2 region kinds as a colour layer.

Navigation: hover shows address, page, label and counts; a click opens the address in the listing or the dump (the
address menu's actions); "next hottest" / "next cold" keys; a top-N list next to the map. A slim **navigation band**
along the listing's scrollbar shows the same heat for the whole space, with the view's position on it.

## 6. Shared and per front end

A debugger front end is a consumable: a TUI, the ecat-based window, maybe Xpeccy's debugga, an HTML / Tauri client,
native iOS and Android. People pick what they like, and a new one should take days, not months. That holds only if
everything that is not presentation lives in the core and on the protocol, the rule of the
[debugger family](../2026-09-28-debugger-family/proposition.md#5-recommendation-one-engine-one-app-with-workspaces-satellites)
("the engine and the protocol are the product; skins only present it"), applied to metadata. The test for a feature:
**would a second front end have to write it again?** Then it goes to the core.

### 6.1 Shared: the core and the protocol

| What | Why it is shared |
|---|---|
| The metadata model and its queries: `Describe`, routines, xrefs, comments, types, signatures, revisions and change topics | the facts must be the same in every view |
| The listing as **structured rows**: address, bytes, label, instruction as tokens with a kind (mnemonic, register, number, address, label, string) and, for an address, its target; inline arguments as data rows; the OS call decoded; the routine block a row belongs to | a front end must not own a Z80 decoder (`debuggers/qt` has two: the shim's and `/disasm`'s); clicks on an operand need the target, not a re-parse |
| Typed value formatting (`FLAGS = #0C (K-mode, new key)`, a pointer as `#5C3A (ERR_SP)`) | same text in the dump, the registers, the tooltip, the CLI |
| The address windows and pages: a window's page name, its note (`128k with TR-DOS in menu`, `screen 0`), whether the ports can map another page there, the pages grouped by device and kind | today in the POC (`window_page`, `window_note`, the pages tree): every front end would repeat it |
| The **action catalog** of an address: id, title, enabled, and the command it runs (show code, show memory, show page, run to, set PC, breakpoint, xrefs, copy as) | the menus of all front ends offer the same actions and stay in step when one is added |
| Commands with clean semantics: a new run, step or run-to drops a stale run-to in the core | `debuggers/qt` had to work around it with sequence numbers on both adapters |
| Reductions of heavy data: heat grids as tiles (CPU view, physical pages, ports), routine blocks for a range, counters for a list of rows, coverage ranges | a phone or a browser cannot pull per-byte arrays; the core reduces, the client presents (family §7) |
| Persistent user data: the user set, comments, bookmarks, types, decisions (§3.7) | a bookmark made in the TUI shows up in the Qt window |
| Content: `doc` as a Markdown subset defined once, with links to symbols | each front end renders it as it can (rich, plain, or as a link) |
| Semantic roles for colour: `rom`, `ram`, `flash`, `changed`, `pc`, `breakpoint`, heat 0..1, routine parity, `inferred` | the meaning is shared; the colours are a skin's |
| A conformance kit: protocol scripts (like `tools/verification/mcp/`) that a front end's adapter passes | a new front end proves it reads the model correctly before it ships |

### 6.2 Per front end

| What | Notes |
|---|---|
| Widgets, layout, docking, workspaces | Qt, ncurses-style TUI, HTML, UIKit / Compose |
| Fonts, zoom classes, column widths, the label column's width | `debuggers/qt`'s `Debugger/label_chars` and zoom classes are front-end settings |
| Palette and skin for the semantic roles | dark, light, a TUI's 16 colours |
| Input: keys, mouse, touch, gestures, shortcuts | a phone has no right click: the action catalog becomes a long press |
| Tooltip / popover technology and how much of `doc` it renders | the rich tooltip POC is for Qt only |
| Navigation history (back / forward) and the current selection | session state of one window; bookmarks are shared data |
| Caching and painting: which rows are drawn again, row hashes, tile caches | each toolkit has its own cost model |
| Transport: in process (C++ API) or WebAPI / WebSocket | in-process clients use the same structures as the JSON, so both paths answer alike |

### 6.3 Adapters

`debuggers/qt` already has the shape: a front end talks to one interface (`shimapi/ecatshim.h`), with an in-process
adapter (`adapter/unrealmachine.cpp`) and a remote one (`adapter/remotemachine.cpp`). Xpeccy's debugga would get the same: a shim of its
debugger API over the protocol. What the adapters still compute themselves (window notes, the label view, run-to
bookkeeping) is the list of things to move into the core first.

## 7. Automation planes

Through the existing layers, no parallel API: `SymbolControl` for symbols, comments, types and routines; the
`analysis` verbs for L0-L3; the profiler routes for counters.

| Plane | Additions |
|---|---|
| REST | labels answer `size`, `kind`, `doc`, `signature`, `type`; `GET .../routines/at?address=&page=`, `GET .../routines?from=&to=`; `GET .../describe?address=&page=`, `GET .../xrefs?address=`; `GET\|PUT\|DELETE .../comments`; counters as a heat grid `GET .../profiler/memory/heat?space=&measure=` |
| WebSocket | every route as a `call`; topics `labels.changed {revision}`, `metadata.changed {revision, what}` |
| CLI | `labels routine`, `labels routines`, `labels doc`, `describe <addr>`, `xrefs <addr>`, `comment <addr> [kind] [text]` |
| Python / Lua | the same names |
| MCP | the `describe` answer as text first (an agent may see only `content[]`); routines and xrefs as actions of `manage_symbols` |
| Docs | command-interface.md, then the module doc, then each plane's doc |

## 8. Phases

| # | Phase | Done when |
|---|---|---|
| M0 | move out of `debuggers/qt` into the core: window names and notes, the pages grouping, the address action catalog, run-to semantics | the debugger's adapters lose that code; its self-check matrix stays green |
| M1 | `Symbol.doc`, bundle docs folders, `Label.size` / `doc`, a revision counter | tests: native round trip, bundle docs loaded, label view carries them |
| M2 | `RoutineAt` / `Routines` with declared, traced and next-label bounds (L1 when built) | tests on the 48K ROM and a synthetic routine set |
| M3 | REST + WebSocket for M1-M2, the listing as structured rows; POC: routine tint and plain tooltips; remote client gets labels | MCP / WebAPI verification scripts |
| M4 | counters in the listing, heatmap tabs, navigation band (POC) | self-check over the matrix; no measurable cost with no session |
| M5 | signatures, inline arguments, `noreturn`, comment kinds, xrefs | the 48K ROM's `RST #28` and `RST #08` listed correctly |
| M6 | OS descriptors and syscall decoding in the listing (TR-DOS, esxDOS, DSS, NedoOS) | one call of each OS decoded statically and at run time |
| M7 | debug-info line table, types from SLD / SDCC, module binding, staleness (the reconciliation plan) | a NedoOS app's lines at its runtime pages |
| M8 | per-program user data | names come back after reloading the same game |

## 9. Owner decisions

1. **Long descriptions**: `Symbol.doc` as text (proposed; bundles load it from a docs folder) or a reference to a file
   kept outside the symbol.
2. **Per-program user data**: next to the image, in a profile folder, or a project file.
3. **Auto-named routines** (`sub_8A3C`) in the label column, or only in the routine tint and tooltip.
4. **Rich tooltips**: a separate POC (renderer with few dependencies, cross-platform, no cost at run time).
