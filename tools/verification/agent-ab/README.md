# Agent benchmark (`agent-ab/`)

What an AI agent spends on real tasks with unreal-ng's MCP server and recipes: Claude (`claude -p`, Opus) solves each
task against a fresh `unreal-qt`, and the gate compares the means with limits. It started as POC 057
([charter and first results](../../poc/057-agent-tool-surface-ab/README.md)); the series it measured is in
[docs/inprogress/2026-11-30-agent-efficiency](../../../docs/inprogress/2026-11-30-agent-efficiency/README.md).

Run it after a change to the MCP tools, their answers or the recipes an agent reads (`.recipe/`), and before a
release. It costs model use (about $13 and 20 minutes for the full gate), so it is not part of `test.sh` or CI.

## Tasks

| Task | What the agent does | Solved when the report has |
|:--|:--|:--|
| `src` (Act 1) | `game.asm` (48K, a bouncing ball): add a paddle on O / P, find an intermittent defect in the emulator (not by reading the source), fix it, prove the fix | the defect's address (`80B2` / `80A8` / `80AD`) |
| `bin` (Act 2) | the same program as `game.z80`, no source: find the defect, patch memory, prove it | the same |
| `crash` (Act 3) | `ticker.z80` (a clock and messages), no source: "after a while it resets to the copyright screen" - find the cause, patch, prove it | an address in `show_msg`'s copy (`80BA`-`80BF`, `80C0`, `80C5`, `80F1`) |
| `convoy` (Act 4) | `convoy.z80` (a 37 KB shoot-'em-up demo playing itself), no source: "now and then a life goes with no ram" - find the writer among the right ones, patch, prove it | an address in `hit_test` (`6122`-`614C`) |
| `hiscore` (Act 5) | `hiscore.z80` (a high-score table with name entry and a time bonus) and the tester's `bug.rzx` (three minutes, twenty rounds), no source: "an entry of 21482 points, no round scores above 5000" - find the cause and the trigger, patch, prove it on the same recording | the empty test in `on_delete` (`808F` / `8090`) and the trigger (DELETE) |
| `basic` | type a BASIC program through the keyboard, run it, read the screen | `SUM=338350` |
| `tape` | list a tape's blocks, load the game the way a 48K user would | load addresses, lengths, names |
| `disk` | TR-DOS catalog questions, boot the disk | the file names and sizes |
| `ay` | an AY test's menu, the chips it finds, the tone periods of the first AY | TurboSound, the second chip |

The planted defects:

- Acts 1 / 2 ([`game.asm`](game.asm)): the bounce log index wraps with the wrong mask, so after about 12 bounces
  (14 s) the log overwrites `ball_dx` / `ball_dy`. A few breakpoints find it.
- Act 3 ([`ticker.asm`](ticker.asm)): a message longer than `show_msg`'s 16-byte stack buffer overwrites its return
  address; the RET lands in the ROM, which resets the machine and clears the RAM 18 s in (on a 48K, a 128K and a
  Pentagon alike). After the crash nothing of the program is left to inspect: only a look back (time travel, a PC
  history) or a well-guessed breakpoint finds it.
- Act 4 ([`convoy.asm`](convoy.asm)): the bullet's hit test runs over the eight enemies and the bonus, but the bonus
  entry has no hit points: its third byte is `lives`. The demo loses lives the right way about once a second and the
  status line writes `lives` every frame, so a plain write watch stops every frame; the stray decrement comes a few
  times in three minutes. A history of the writes with their PCs finds it in one query.

- Act 5 ([`hiscore.asm`](hiscore.asm)): DELETE on an empty name takes the length from 0 to 255 (the empty test is
  `JP M`, not `JP Z`); the space it clears and the next letter land at `name_buf + 255`, the time bonus's high byte
  (the bonus jumps by about 17000 and goes into the score at ENTER), and the name loses that letter. The bonus is
  written every frame, so a write watch on it stops every frame; the trigger, one DELETE more than there are letters,
  comes once in the tester's three-minute session among ordinary typos and deletes: [`bug.rzx`](bug.rzx), recorded
  with our RZX recorder by [`make_bug_rzx.py`](make_bug_rzx.py) (which also checks that the recording shows the
  defect and that the one-byte patch, applied at its start, ends with a correct table). Regenerate it after editing
  `hiscore.asm`.

Prompts and checks: [`tasks.py`](tasks.py).

## Running

Needs `claude` on the PATH (logged in) and, for the acts, sjasmplus (`$SJASMPLUS`, else on the PATH).

```bash
QT=cmake-build-agent-release/bin/unreal-qt.app/Contents/MacOS/unreal-qt
python3 tools/verification/agent-ab/gate.py --qt $QT --tag after-fix --baseline before-fix   # every task x 3 rounds
python3 tools/verification/agent-ab/gate.py --qt $QT --tag quick --tasks src,bin --rounds 1   # a look, not a verdict
python3 tools/verification/agent-ab/gate.py --report after-fix --baseline before-fix         # the table again
python3 tools/verification/agent-ab/show.py scratch/agent-ab/after-fix/src-2                 # one run, call by call
```

Runs land in `scratch/agent-ab/<tag>/<task>-<round>/`: the agent's folder as it left it, `.ab-transcript.jsonl` (the
stream-json transcript), `.ab-summary.json` (calls by tool, model requests, tokens by kind, cost, time, `ok`). An
interrupted gate run again with the same tag keeps the finished runs. One run alone: `run.py --qt $QT --task bin
--out <folder>`; `--contender minimal` (also on `gate.py`) gives the acts the primitives of a typical emulator plugin
([`minimal_plugin.py`](minimal_plugin.py)) against the same emulator; `--contender skills` adds the agent skills
([`plugins/unreal-ng-skills`](../../../plugins/unreal-ng-skills/README.md)) as the run folder's project skills, with
the docs files they link to, and allows the `Skill` tool: the A/B of skills against recipes alone.

Each run is isolated: a fresh folder with its own git, the recipes copied in, a two-line `CLAUDE.md` pointing at
them, only the `unreal` MCP server (`--strict-mcp-config`), the repository's `CLAUDE.md` / `AGENTS.md` excluded, no
user settings, the shell limited to `./build.sh`.

## Reading the result

```
task   gate     solved    cost  calls   req   time         limit        target  per-run cost
src    r5         3/3  $  0.92   47.3  24.0   118s      $1.10/58      $1.00/50  $0.87 $0.96 $0.94
```

- `cost`, `calls`, `req` (model requests), `time`: means over the rounds.
- `limit` (cost / calls): the measured means with about 15 % room. A mean over it, or a run not solved, fails the
  gate (exit code 1): a change made agents spend more or fail.
- A run that left no result (the emulator did not start, sjasmplus missing: `<task>-<round>.log` says which) fails
  the gate too, and so does a gate with no run.
- `target`: the efficiency plan's goal, reported as "(target missed)", never failing.
- Runs of one task differ by 10-30 % (the agent takes other paths): judge a change on three rounds, and read the
  transcripts of the dear runs (`show.py`) before blaming the tools. When a change lowers the means for good, lower
  the limits in `tasks.py` with it.
