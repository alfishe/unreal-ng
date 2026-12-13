# F8. An agent skill package built from `.recipe/`

Part of [Inspeccy borrowings](README.md). Priority P3, after F1-F4 (the skills describe them).

## 1. Goal

Package unreal-ng's agent knowledge as skills that Claude Code and Codex load on demand. Each skill has a short
entry point (`SKILL.md`) that loads detailed recipes only when needed. Inspeccy ships four skills: debug, Z80
layout, Next graphics, speed optimizing. They use only its CLI.

unreal-ng already has the knowledge: `.recipe/` (analysis, media, machines, run, articles), `AGENTS.md`, the MCP
server's answer budgets, and the measured agent A/B harness (POC 057, `tools/verification/agent-ab/`). What is
missing is the package format and a selection that fits a skill's size.

## 2. Design

`plugins/unreal-ng-skills/` with `.claude-plugin/plugin.json`, `.codex-plugin/plugin.json` and these skills:

| Skill | When it applies | Main tools |
|:--|:--|:--|
| `unreal-debug` | reproduce and diagnose a wrong behaviour of a Spectrum program | `unreal-qt --headless --plan` and plans on MCP (F2), MCP debugger, TTD (cause chain, find event, backtrace), interrupt diagnostics (F4) |
| `unreal-speed` | does a routine fit its frame / budget, did a change pay off | section timer spans (F3), CPU profile + folded paths, plans with `last_tstates` |
| `unreal-reverse` | understand an unknown program | analysis layers L1-L3, exports, the reverse-engineering cases' workflow |
| `unreal-media` | load, convert, inspect disks / tapes / snapshots | disk / tape managers, converters, `/snapshot/formats` |
| `unreal-regression` | golden runs across builds or emulators | `--headless --plan`, F7 compare tools, determinism rules |

Rules:
- Each `SKILL.md` stays under about 80 lines and links to `.recipe/` files by relative path. Recipes stay the single
  source; skills point at them and never copy them.
- Each skill names its preconditions: the plan and analyzer versions the instance reports, and the MCP port when a live instance is used.
- Installer: `tools/install_agent_skills.py` (copy to `~/.claude/skills`, `~/.agents/skills`; refuse to overwrite
  unknown or edited files). Inspeccy's installer logic can be reused (BSD-2, notice kept).

## 3. Tests and measurement

| Test | What |
|:--|:--|
| `tools/verification/skills/test_skills.py` | manifests valid; every `SKILL.md` link resolves; front matter has `name` and `description`; size limit |
| Agent A/B (POC 057 harness, one-off, recorded) | the Act 1 / Act 2 tasks with MCP + `.recipe/` vs MCP + skills: calls, cost, time, score. The skills are kept only if they do not make the agent worse; the agent-efficiency post-mortem showed that more surface can cost more |

## 4. Implementation (step 13, 2026-12-11)

| Part | Where |
|:--|:--|
| Package | `plugins/unreal-ng-skills/`: `.claude-plugin/plugin.json`, `.codex-plugin/plugin.json`, [README](../../../plugins/unreal-ng-skills/README.md), five skills (`unreal-debug`, `unreal-speed`, `unreal-reverse`, `unreal-media`, `unreal-regression`), 39-60 lines each |
| Installer | `tools/install_agent_skills.py` (Inspeccy's, BSD-2 notice kept): rewrites the skills' relative links (`../../../../` = the checkout) to the checkout's absolute path in the installed copy; `--root` for another checkout |
| Check | `tools/verification/skills/test_skills.py`: manifests, front matter, 80-line limit, every link and anchor resolving, install / repeat / local edit / foreign file |
| A/B | `tools/verification/agent-ab/run.py` / `gate.py` `--contender skills`: the `full` contender plus the skills as the run folder's project skills (links into the run folder, the docs files they name copied in) and the `Skill` tool |

Differences from §2:
- The skills link into `docs/` as well as `.recipe/`: the analysis references (CPU profile, invariants, peephole,
  test plans) have no recipe of their own yet. The A/B contender copies those files into the run folder.
- Preconditions are capability checks (`plan validate`, the tools' `status`), not version numbers: the instance
  reports no plan or analyzer version.
- `unreal-debug` names the `irq` tool of step 2 (status, capture, report, the plan metrics `irq:<field>`).
- The agent A/B ran after step 16 (§5).

## 5. Agent A/B (2026-12-11)

Acts 1 (`src`) and 2 (`bin`), three rounds each, Opus, one macOS build of the branch (`078dd88ca` plus the
`class EmulatorContext` forward declarations), `gate.py --contender full` (MCP + `.recipe/`) against
`--contender skills` (the same plus the five skills and the `Skill` tool):

```
task   gate             solved    cost  calls   req   time         limit        target  per-run cost
src    skills-ab-full     3/3  $  1.02   42.3  28.7   138s      $1.10/58      $1.00/50  $0.89 $1.13 $1.04
src    skills-ab-skills   3/3  $  0.93   38.7  28.3   122s      $1.10/58      $1.00/50  $1.00 $0.97 $0.83
bin    skills-ab-full     3/3  $  0.43   16.3  12.7    41s      $0.50/21      $0.40/20  $0.40 $0.46 $0.41
bin    skills-ab-skills   3/3  $  0.41   14.0  12.0    37s      $0.50/21      $0.40/20  $0.40 $0.42 $0.41
```

- Every run solved on both sides; $8.37 in all.
- With the skills: cost -9 % (src) / -5 % (bin), tool calls -9 % / -14 %, time -12 % / -10 %. That is inside the
  10-30 % spread of one task's runs, so the honest reading is "no worse, maybe a little better", not a proven gain.
- Five of six skills runs loaded `unreal-debug` first (one call), the sixth read the recipes directly; the skills
  runs made fewer doc reads (`cat` / `Read` / `Grep`: 0-3 against 1-6).
- By §3's rule the skills stay: they do not make the agent worse.
- Found on the way: the first gate run started no agent at all (the fresh macOS binary answered MCP after the 30 s
  `mcplib.launch` waits, four started at once) and still printed PASS on 0 runs. `gate.py` now fails a run that
  left no result (with its log's last line) and a gate with no run; `mcplib.launch` waits up to a minute; the table
  prints the whole tags (`skills-ab-full` and `skills-ab-skills` were both `skills-a`).

