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
- `unreal-debug` names the interrupt counters of step 1 (`inspect_state` aspect `interrupts`, the plan metric
  `missed_interrupts`); the `irq` verb of step 2 is added there when step 2 lands.
- The agent A/B is ready but not run: it costs model use (about $13 and 20 minutes for the gate), so it waits for
  the owner's go. Until then the skills are unmeasured, and §3's rule stands: they are kept only if they do not make
  the agent worse.
