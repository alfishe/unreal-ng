# Release Guidelines

Rules for the GitHub release builds (`.github/workflows/release.yml`): the rolling snapshot `continuous` (Actions >
Release Build > Run workflow on `master`) and the milestone releases (a pushed `v*` tag). How-to steps and
troubleshooting live in the recipe [testing/release-build.md](../../.recipe/testing/release-build.md); the pipeline
itself in [docs/github-release/](../github-release/README.md).

## No workflow changes while a release builds

- A release run takes about 3-4 hours (the macOS Intel job is the longest). While it runs, do not land a commit that
  changes `.github/workflows/*` on `master`. Code, CMake, docs and tools are fine.
- Why: the `release` job publishes with the run's own `GITHUB_TOKEN`, and GitHub refuses that token a tag on a commit
  whose workflow files differ from `master`. `gh release create` then fails with
  `HTTP 403: Resource not accessible by integration`, although the job's token shows `Contents: write`.
- By then the job has already deleted the previous `continuous` release and its tag: the download page stays empty
  until a run publishes again.
- Publishing stays on `GITHUB_TOKEN` (owner decision 2026-12-01): no personal access token or GitHub App token for it.

## When the publish fails with 403

- Re-running the failed job does not help: it builds and tags the same commit, the files still differ.
- Check the drift: `git diff --stat <run's head SHA> github/master -- .github/workflows`. Non-empty: dispatch a new run
  on `master` (`gh workflow run release.yml --ref master`) and keep workflow changes out until it has published.

## A flaky package step is re-run, not ignored

- A build job that fails in its packaging step for a runner reason (macOS `hdiutil: create failed - Resource busy`,
  a download time-out) is re-run once the whole run has finished (`gh run rerun <id> --failed`; GitHub refuses while
  any job still runs). The `release` job needs every build job green: one red platform publishes nothing.
- A failure that comes back on the re-run is a real defect: fix it in the build, do not re-run again.
