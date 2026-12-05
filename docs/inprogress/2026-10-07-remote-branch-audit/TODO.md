# Remote branch audit (GitHub and origin)

| | |
|---|---|
| **Created** | 2026-10-07 |
| **PLAN row** | [#100](../PLAN.md) |
| **Decision** | Owner, 2026-10-07: review first, **delete nothing yet** |

Branches on both remotes, checked against master `d59959065` (2026-10-07). "Merged" = the branch
tip is an ancestor of master: deleting it loses no commit. "+N" = commits on the branch that are
not on master. The origin list is from the local tracking refs; origin (the owner's own server) was
unreachable on 2026-10-07, so re-fetch before acting.

## GitHub (`github`, github.com/alfishe/unreal-ng)

| Branch | Tip | Last commit | State | Check |
|---|---|---|---|---|
| `claude/great-dijkstra-3wy88q` | `6b61226c3` | 2026-10-06 | merged | - [ ] still used by a cloud session? |
| `claude/happy-ritchie-370vaz` | `192be7bdd` | 2026-10-06 | merged | - [ ] still used by a cloud session? |
| `media-multisource` | `c09447767` | 2026-10-07 | merged | - [ ] work continues on it (#95)? |
| `claude/funny-brahmagupta-1gh91b` | `a2314f223` | 2026-10-06 | +1 | - [ ] land or drop the commit |
| `automation-batch-mode` | `9717e1f82` | 2026-08-09 | +17 | - [ ] differs from origin's (`7e6cab770`, +19) |
| `crt-effects` | `7c1c38e66` | 2026-09-12 | +6 | - [ ] |
| `disasm-table` | `428566b6c` | 2026-09-21 | +59 | - [ ] |
| `frame-diagnostics` | `815c79453` | 2026-09-17 | +5 | - [ ] |
| `ios-client` | `4c07d5176` | 2026-09-21 | +16 | - [ ] ported to `apps/ios-client/` 2026-12-04; delete after the owner's OK |
| `master-z80lib` | `315983e14` | 2026-09-25 | +6 | - [ ] differs from origin's (`20efff9c7`, +2) |
| `new-gui` | `5c64c5f73` | 2026-09-14 | +33 | - [ ] |
| `nvenc-zero-copy` | `cb9f266a0` | 2026-10-05 | +4 | - [ ] |
| `recording-quicksync` | `9d909f01b` | 2026-08-19 | +6 | - [ ] |
| `uns-snapshots` | `e12204a51` | 2026-09-18 | +28 | - [ ] |
| `visualizations` | `233ffdaa7` | 2026-09-21 | +36 | - [ ] |

## origin (`origin`, the owner's server)

| Branch | Tip | Last commit | State | Check |
|---|---|---|---|---|
| `ttd-engine` | `9b2d2a555` | 2026-10-05 | merged | - [ ] |
| `automation-batch-mode` | `7e6cab770` | 2026-08-11 | +19 | - [ ] which copy is current (GitHub has `9717e1f82`) |
| `crt-effects` | `7c1c38e66` | 2026-09-12 | +6 | - [ ] same tip as GitHub |
| `disasm-table` | `428566b6c` | 2026-09-21 | +59 | - [ ] same tip as GitHub |
| `frame-diagnostics` | `815c79453` | 2026-09-17 | +5 | - [ ] same tip as GitHub |
| `ios-client` | `4c07d5176` | 2026-09-21 | +16 | - [ ] same tip as GitHub |
| `master-z80lib` | `20efff9c7` | 2026-09-24 | +2 | - [ ] which copy is current (GitHub has `315983e14`) |
| `new-gui` | `5c64c5f73` | 2026-09-14 | +33 | - [ ] same tip as GitHub |
| `nvenc-zero-copy` | `cb9f266a0` | 2026-10-05 | +4 | - [ ] same tip as GitHub |
| `recording-quicksync` | `9d909f01b` | 2026-08-19 | +6 | - [ ] same tip as GitHub |
| `uns-snapshots` | `e12204a51` | 2026-09-18 | +28 | - [ ] same tip as GitHub |
| `visualizations` | `233ffdaa7` | 2026-09-21 | +36 | - [ ] same tip as GitHub |

## Recheck 2026-11-29 (`git ls-remote`, against master `adc9c3287`)

Nothing was decided or deleted by the owner; the checks above stay open. Changes since 2026-10-07:

- origin `ttd-engine` is gone. origin is reachable; its other heads have the tips listed above.
- GitHub `nvenc-zero-copy` moved to `105c6314a` and is merged now (origin's `cb9f266a0` is merged too).
- New on GitHub, merged (deletable after the check): `examples-interrupt-exact` (`1589e5c26`), `perf/frame-profile-benchmarks`
  (`754f05c0d`), `tui-sdl-packages` (`938a6745f`), `zx-next` (`34e83ef95`).
- New on GitHub, not merged: `pgo-ci` (`5a776f301`, 2026-11-21, +9).
- Unchanged and not merged: `automation-batch-mode` (+17; origin +19), `claude/funny-brahmagupta-1gh91b` (+1),
  `crt-effects` (+6), `disasm-table` (+59), `frame-diagnostics` (+5), `ios-client` (+16), `master-z80lib` (+6; origin
  +2), `new-gui` (+33), `recording-quicksync` (+6), `uns-snapshots` (+28), `visualizations` (+36). Still merged:
  `claude/great-dijkstra-3wy88q`, `claude/happy-ritchie-370vaz`, `media-multisource`.

## Cleanup 2026-11-30 (owner decision)

Deleted on GitHub, merged: `claude/great-dijkstra-3wy88q`, `claude/happy-ritchie-370vaz`, `media-multisource`,
`nvenc-zero-copy`, `examples-interrupt-exact`, `perf/frame-profile-benchmarks`, `tui-sdl-packages`, `zx-next`.

Deleted on GitHub, not merged, reviewed as obsolete (superseded on master or abandoned):
`automation-batch-mode` (`9717e1f82`), `claude/funny-brahmagupta-1gh91b` (`a2314f223`), `crt-effects` (`7c1c38e66`),
`disasm-table` (`428566b6c`), `master-z80lib` (`315983e14`; its docs moved to master as
[2026-09-24-z80-core-upgrade](../2026-09-24-z80-core-upgrade/DONE.md)), `uns-snapshots` (`e12204a51`), `new-gui`
(`5c64c5f73`, kept as the tag `archive/new-gui`), `visualizations` (`233ffdaa7`, kept as the tag
`archive/visualizations`). origin was not touched: its copies stay until the owner decides on origin.

Left on GitHub, not merged, each waiting for an owner decision: `frame-diagnostics` (+5: two deferred `qWarning`
calls in `soundmanager.cpp` worth salvaging), `ios-client` (+16: the only copy of `core/embed/` and the iOS app),
`pgo-ci` (+9: PGO builds), `recording-quicksync` (+6: native Quick Sync; does not build on master).

## How to recheck

```bash
git fetch github --prune && git fetch origin --prune
for r in github origin; do
  git for-each-ref --format='%(refname:short) %(objectname:short)' refs/remotes/$r | grep -v '/HEAD\|/master ' |
  while read b sha; do
    git merge-base --is-ancestor $sha master && echo "$b merged" || echo "$b +$(git rev-list --count master..$sha)"
  done
done
```

Delete a merged branch only after the check above: `git push <remote> --delete <branch>`.
