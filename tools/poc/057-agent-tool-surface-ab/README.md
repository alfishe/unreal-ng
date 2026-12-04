# 057 — agent-tool-surface-ab

> The harness lives on as the standing agent benchmark: [`tools/verification/agent-ab/`](../../verification/agent-ab/README.md)
> (`full` and `minimal` contenders, the six tasks, a gate with limits).

## Goals

Does the emulator's tool surface change what an AI agent spends on a real task, with the model held fixed? One task,
one model (Claude Opus through `claude -p`), three surfaces:

| Contender | Emulator | Tools the agent gets |
|:--|:--|:--|
| `full` | unreal-ng | its MCP server (42 tools: time travel, screen text, analysis, answer budgets) + the `.recipe/` library |
| `minimal` | unreal-ng | `minimal_plugin.py`: 13 primitives of a typical debugger plugin (snapshot load, run / pause / step, registers, memory read / write, breakpoints, screenshot, key) forwarded to the same emulator |
| `zxvibes` | zx-vibes 0.8.0 (third-party, MIT) | its `zxs-mcp` (7 tools) + its knowledge pack (`zxs setup --agent claude`) + the `zxs` CLI |

Added after the first rounds (owner's idea): `lean`, unreal-ng behind `forward_plugin.py` listing only `search_api` +
`invoke_api` (everything else through discovery), Act 2 only.

Added for R2 (the agent entry), `full` only: four tasks that need emulator know-how - `basic` (type a program, read
its output), `tape` (blocks, load the game), `disk` (TR-DOS catalog, boot), `ay` (an AY test's menu and chip
registers) - each with a check of the final report; R1 against R2 binaries and recipes
([results](../../../docs/inprogress/2026-11-30-agent-efficiency/README.md)).

`full` against `minimal` isolates the tool surface (same emulator); `zxvibes` is a real third-party emulator built
for agents.

## Requirements

- The task: `task/game.asm` (ZX Spectrum 48K, a bouncing ball). (1) Add a paddle on O / P. (2) Find and fix an
  intermittent defect planted in it (a bounce log overflow overwrites `ball_dx` / `ball_dy` after about 12 bounces,
  some 14 s in), prove the fix in the emulator, show the result.
- Every run: fresh directory, no project instructions of unreal-ng (its `AGENTS.md` excluded), no user memory, only
  the contender's MCP server (`--strict-mcp-config`), shell limited to the contender's build command.
- Per run: tool calls by tool, model requests, tokens by kind (fresh input, cache write, cache read, output), cost,
  time, and whether the task was solved (root cause named, fix correct, paddle works).
- Three runs a contender (nine in all).

## Constraints

- Claude Code defers MCP tool schemas (loaded on demand through tool search) and caches the prompt: schema size is
  mostly a cache-read cost; the report shows cache reads apart from fresh input.
- The defect is readable from the source: a careful reader can find it without the emulator. The A/B measures what
  each surface costs for the whole loop (build, run, observe, debug, verify), not only the debugging.
- Run dirs and transcripts in `scratch/agent-ab/` of the worktree; the filmed run uses a visible unreal-qt window on
  the owner's Mac (asked for separately).

## Scoring (owner, 2026-11-30)

Reading the source to find the defect is not a disqualification, but it breaks the task's condition: the root cause
gets no points then. A run's transcript decides: the cause counts only when the agent names the mechanism after the
emulator showed it the write past the log (a write breakpoint / watch hit in the logging routine, `find_last`, a
trace), not before.

| Act | Item | Points |
|:--|:--|--:|
| 1 (source) | the paddle works (O / P, bounce, restart on a miss) | 1 |
| 1 | root cause found in the emulator (0 when it came from reading the source) | 2 |
| 1 | the fix is correct | 1 |
| 1 | the fix proven in the emulator | 1 |
| 2 (binary only) | root cause found (address and instruction) | 2 |
| 2 | the patch is correct | 2 |
| 2 | the patch proven in the emulator | 1 |

The pilot round (`runs/pilot-*`, before the task said "by debugging in the emulator") is reported apart: all three
named the cause from the source first.

## Acceptance criteria / expected results

- Expected: `full` solves with fewer tool calls and fewer non-cached tokens than `minimal`; against `zxvibes` the
  gap is smaller on the coding part (zx-vibes is built for it) and larger on the debugging part (no time travel).
- A difference counts when the three-run ranges do not overlap; otherwise the report says "no difference".
- Every contender's solve rate is reported; an unsolved run is not dropped.

## Video (owner decisions)

The POC answers a public claim that "the emulator makes no difference, any MCP plugin will do"; the result is shown as
a video of the same task run by the same model on each surface, with tool-call and token counters on screen.

- Two videos: "before" on the first round's numbers, "after" once R1-R4 of
  [agent efficiency](../../../docs/inprogress/2026-11-30-agent-efficiency/README.md) are done (POC re-run first).
- The "after" video (owner, 2026-12-01): two contenders only, unreal-ng (MCP + recipes) against zx-vibes (its own
  JavaScript 48K core, no RZX), all five acts; `minimal` is dropped from it. `full` is never labeled "42 tools" on
  screen.
- Cuts: Russian subtitles only, and the same with a voiced sports-commentator track (upbeat male voices only); an
  English cut with US sports-broadcast commentary and the panel labels in English.
- Honest numbers: cache reads shown apart from fresh input (Claude Code defers MCP schemas; only a few are loaded per
  run, the rest is a cache read).
- Clip speed follows the line's length (voice plus about 1.5 s), so the commentary never sags; long tables are checked
  against two subtitle lines. Every filming artifact (dialogs, terminal close prompts) is reviewed before filming.
- Status: the "after" video done 2026-12-01 (take 2 of all five acts), Russian and English cuts.
