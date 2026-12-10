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
