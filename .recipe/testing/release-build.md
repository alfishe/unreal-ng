# Recipe: A release build, from dispatch to the published snapshot

Goal: start the rolling snapshot `continuous` on `master`, follow it, and get it published when a job or the publish
step fails. Rules behind it: [docs/guidelines/release-guidelines.md](../../docs/guidelines/release-guidelines.md); the
pipeline: [docs/github-release/](../../docs/github-release/README.md). No MCP / WebAPI call is involved; everything is
`gh` against `alfishe/unreal-ng`.

## 1. Start it

```bash
gh workflow run release.yml --repo alfishe/unreal-ng --ref master
gh run list --repo alfishe/unreal-ng --workflow release.yml --limit 1 \
  --json databaseId,headSha,status,url --jq '.[0]'
```

Note the run id and its `headSha`: the run builds and tags that commit, not the `master` of later. From now until it
has published, land no change to `.github/workflows/*` (section 4).

Jobs: `metadata`, `build-linux` (+ `verify-linux-deb` on Ubuntu 24.04 / 26.04), `build-windows-msvc` (x64, arm64),
`build-windows-mingw`, `build-macos` (arm64, Intel), then `release`. About 3-4 hours: macOS Intel takes the longest
(2 h 50 min on 2026-11-21), macOS arm64 about 1 h 30 min.

## 2. Follow it

Wait in the background, not in a polling loop of short calls:

```bash
R=<run id>
while [ "$(gh run view $R --repo alfishe/unreal-ng --json status --jq .status)" != "completed" ]; do sleep 120; done
gh run view $R --repo alfishe/unreal-ng --json conclusion,jobs --jq '.conclusion, (.jobs[] | "\(.name): \(.conclusion)")'
gh release view continuous --repo alfishe/unreal-ng --json publishedAt,targetCommitish,assets \
  --jq '.publishedAt, .targetCommitish, (.assets | length)'
```

Published: `targetCommitish` is the run's `headSha`, 15 assets (2026-12-01).

## 3. A build job failed

Read the failed step's log. `gh run view --log-failed` may print nothing while other jobs run; the job log API works:

```bash
gh run view $R --repo alfishe/unreal-ng --json jobs \
  --jq '.jobs[] | select(.conclusion=="failure") | .databaseId, .name, (.steps[] | "\(.number) \(.name): \(.conclusion)")'
gh api --allow-escape-sequences repos/alfishe/unreal-ng/actions/jobs/<job id>/logs \
  | sed 's/\x1b\[[0-9;]*m//g' > scratch/<topic>/job.log
grep -n '##\[error\]\|##\[group\]Run' scratch/<topic>/job.log | tail
```

- A runner hiccup in packaging (macOS `hdiutil: create failed - Resource busy`: the disk image service or XProtect
  still held the staging folder; the job's end kills an orphan `diskimages-help`): re-run once the whole run is done.
  GitHub refuses a re-run while any job still runs:

  ```bash
  while [ "$(gh run view $R --repo alfishe/unreal-ng --json status --jq .status)" != "completed" ]; do sleep 60; done
  gh run rerun $R --repo alfishe/unreal-ng --failed
  ```

  The dmg step retries by itself since 2026-12-01 (`cmake/HdiutilCreate.cmake`: five tries 5-40 s apart), so this
  should be rare now.
- The same failure on the re-run: a real defect, fixed in the build like any other.

## 4. The publish step failed with 403

`release` > *Create Rolling Snapshot* ends with
`HTTP 403: Resource not accessible by integration (https://api.github.com/repos/alfishe/unreal-ng/releases)`, the job's
*GITHUB_TOKEN Permissions* group showing `Contents: write`. The previous `continuous` is already deleted at this point.

```bash
git fetch github master
git diff --stat <run's headSha> github/master -- .github/workflows
```

Non-empty (2026-12-01: `8ef1dfa1e ci: the Linux build jobs compile through ccache` landed during the run): GitHub
refuses the run's token a tag on a commit whose workflow files differ from `master`. A re-run tags the same commit and
fails the same way; start a new run on `master` (section 1) and keep workflow changes out until it publishes.

Empty: check the repository's rulesets and tag protection (`gh api repos/alfishe/unreal-ng/rulesets`) and immutable
releases (`gh api repos/alfishe/unreal-ng/immutable-releases`) before anything else.
