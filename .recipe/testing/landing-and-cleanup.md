# Recipe: Landing a task on master and cleaning up after it

Goal: land a finished task from its worktree, then remove everything the task left behind, locally and on the build
hosts, in the same turn. Rules: [docs/guidelines/landing-guidelines.md](../../docs/guidelines/landing-guidelines.md);
the script: [tools/build/README.md](../../tools/build/README.md#landing-on-master). No MCP / WebAPI call is involved.
Host addresses and accounts are not in the repo: take them from your environment.

## 1. Land

```bash
cd scratch/wt-<name>
# plans first: status rows of docs/inprogress/<task>/, the index that lists the task; commit them with the task
git fetch github master && git merge --no-edit github/master
tools/build/build.sh && tools/build/land.sh --push "$(git rev-parse master)"
```

`land.sh` ends with the cleanup checklist below; it is not optional. The script removes nothing itself: the steps are
yours. A branch the owner keeps for a series of landings stays (skip step 4 for it, still do 3, 5 and 6 for the step).

## 2. The master cache

Skipped when `land.sh` printed `[-] ccache-master: not needed (docs only)` (only `docs/`, `.recipe/`, `*.md` landed).

```bash
tools/build/ccache-master.sh > /dev/null 2>&1 &                    # on each build host the task built on
# Windows clone host: powershell -File tools\build\ccache-master.ps1
```

## 3. Processes the task started

Find them by working directory (the worktree) or by the ports they were given, then stop only those:

```bash
for p in $(pgrep -f 'unreal-|ffmpeg'); do
  lsof -a -p "$p" -d cwd -Fn 2>/dev/null | grep -q "scratch/wt-<name>" && echo "$p $(ps -o command= -p "$p")"
done
kill <pids>                                     # only the ones listed above
```

On a host: the same over ssh; on Windows `tasklist` / `Stop-Process -Id`, by the ids the task's script printed.

## 4. Keep what the owner asked for, then remove the worktree

```bash
mkdir -p scratch/<topic> && mv scratch/wt-<name>/scratch/<kept files> scratch/<topic>/   # in the main checkout
git worktree remove --force scratch/wt-<name> || rm -rf scratch/wt-<name>    # a held file can leave the directory
git worktree prune
git branch -d <branch>                                                       # refuses if not in master
```

## 5. The build hosts

```bash
# Every build host (Linux, macOS, Windows from Git Bash), in the host's main checkout:
git worktree remove --force scratch/wt-<name>; rm -rf scratch/wt-<name>; git worktree prune
git branch -D <branch> 2>/dev/null                 # only a branch the task created there
docker rm <the task's containers>; docker rmi <the task's images>
# Windows host, a task that made its own clone (the layout before the main checkout): remove that clone
```

List first (`git worktree list`, `ls -d scratch/wt-*`) and remove only names of this task.

## 6. Report

What was removed (processes, worktrees, branches, host clones, images) and what was kept with its path and the
reason. "Landed" without this list is an unfinished landing.
