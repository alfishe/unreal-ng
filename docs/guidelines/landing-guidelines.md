# Landing Guidelines

Rules for getting a task onto `master`: the worktree it is done in, the checks before the landing, the landing itself
and the cleanup after it. **The cleanup is part of the landing**: a task is done when master moved, the plans say so
and nothing of the task is left running or lying around, not when `land.sh` printed `master: old -> new`. Commands:
the recipe [testing/landing-and-cleanup.md](../../.recipe/testing/landing-and-cleanup.md); the script itself:
[tools/build/README.md](../../tools/build/README.md#landing-on-master).

## Before the landing

- One worktree per task, `scratch/wt-<name>`, its own branch; never a branch switched in the main checkout.
- The checks of [AGENTS.md](../../AGENTS.md#before-any-commit) for what changed, on every platform the change can
  break (a Qt app on Linux too, C++ under gcc and MSVC): the build hosts, each in a worktree or clone of the task.
- Merge `github/master`, never local master (it may hold another session's unpushed commits).
- **The plans move in the landing itself**: the status rows of the task's plan (`docs/inprogress/<task>/`), the index
  that lists it (e.g. the TTD index), TODO / DONE. A landing that leaves "not landed" in its plan is not finished.

## The landing

- `tools/build/build.sh && tools/build/land.sh --push "$(git rev-parse master)"`: chained with `&&`, compare-and-swap
  on master, the push publishes exactly the landed SHA. Only your own commits.
- `origin` is pushed by the owner; the landing ends with the github push.

## After the landing: the cleanup (mandatory)

Done in the same turn as the landing, before the report. Only what this task made: another session's worktree,
branch, process or file is never touched, even when it looks stale.

1. **The master cache follows**: `tools/build/ccache-master.sh` (background) on every build host the task built on;
   on the Windows clone host `tools/build/ccache-master.ps1`. Not when the landing changed only files no build reads
   (`docs/`, `.recipe/`, `*.md`): `land.sh` then prints `[-] ccache-master: not needed (docs only)`.
2. **Processes**: every emulator, studio, viewer, server or `ffmpeg` the task started, locally and on the hosts
   (found by their working directory or the ports they were given, never by name alone).
3. **Artifacts the owner asked to keep** (a recorded session, a video, a dump) move out of the worktree first, to the
   main checkout's `scratch/<topic>/` (or where the owner said), and the report names the path.
4. **The worktree and its branch**: `git worktree remove --force scratch/wt-<name>` (the directory too, if a file
   held it), `git worktree prune`, `git branch -d <branch>` (it is in master now; `-d` refuses when it is not).
5. **The build hosts**: the task's worktrees and branches there, its build folders,
   its Docker containers and images, its files in shared places.
6. **Temporary files**: test-only sources added for a visual check, scratch scripts, logs, bundles, patches.
7. **The report** says what was removed and what was kept on purpose, and why (an artifact the owner wants, a
   worktree kept for a next step the owner named).

## Who decides, and why it is not automatic

`land.sh` does not remove anything: it prints the checklist, the agent does the steps. The script cannot know which
processes, host copies and artifacts belong to the task, which artifact the owner wants kept, or that the branch goes
on (a series that lands step by step, e.g. a perf branch). So:

- A finished task: its worktree, branch and host copies go with the landing.
- A series the owner named (each tested step landed, the work goes on in the same branch): the worktree and branch
  stay until the series ends; the processes and temporary files of the landed step still go, and the report says the
  worktree is kept and for what.
- Keeping anything else for a follow-up is the owner's call; the report names it.
