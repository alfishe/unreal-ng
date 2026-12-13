# Unreal NG agent skills

Five skills for Claude Code and Codex that load on demand and point an agent at the right part of the recipe library
([`.recipe/`](../../.recipe/README.md)) and the analysis references:

| Skill | When it applies |
|:--|:--|
| [`unreal-debug`](skills/unreal-debug/SKILL.md) | reproduce and diagnose a wrong behaviour of a Spectrum program: time travel, test plans, live invariants, interrupt statistics |
| [`unreal-speed`](skills/unreal-speed/SKILL.md) | where the guest's CPU time goes, does a routine fit its budget, did a change pay off: CPU profile, section timer, plans, peephole hints |
| [`unreal-reverse`](skills/unreal-reverse/SKILL.md) | understand an unknown program: recordings, analysis layers, review, exports |
| [`unreal-media`](skills/unreal-media/SKILL.md) | load, run and inspect tapes, disks, snapshots, RZX and composite media |
| [`unreal-regression`](skills/unreal-regression/SKILL.md) | golden runs: headless plans from a fixed snapshot, screen and sound comparison, determinism |

The skills drive a running `unreal-qt` over its MCP server; they need the emulator, not Python or another adapter.
Each `SKILL.md` is a short entry (at most 80 lines) that links to recipes and references in this checkout by
relative path; the recipes stay the single source and the skills never copy them.

## Using them

As a plugin, from this checkout (the links stay relative):

```text
claude --plugin-dir plugins/unreal-ng-skills          # skills appear as /unreal-ng-skills:unreal-debug, ...
```

Codex reads [`.codex-plugin/plugin.json`](.codex-plugin/plugin.json), Claude Code
[`.claude-plugin/plugin.json`](.claude-plugin/plugin.json).

As personal skills, copied out of the checkout:

```text
python3 tools/install_agent_skills.py --client both     # ~/.claude/skills and ~/.agents/skills
python3 tools/install_agent_skills.py --client claude --update
```

The installed copies link to this checkout's absolute path, so keep the checkout where it is (or install again
after moving it). The installer checks every destination before it copies anything, never deletes a file or
follows a symlink, keeps a different file it did not install, and with `--update` refuses a file edited since
its last installation. Start a new client session afterwards.

## Checks

- `python3 tools/verification/skills/test_skills.py`: manifests, front matter (`name` = the folder,
  `description`), the size limit, every link and anchor resolving in the checkout, the installer's refusals.
- The agent benchmark's `--contender skills` ([agent-ab](../../tools/verification/agent-ab/README.md)) measures
  the agent with the skills against the recipes alone: calls, cost, time, solved tasks.

The installer is adapted from Inspeccy's (BSD 2-Clause, [notice](../../tools/compare/LICENSE-inspeccy)).
