# Release Documentation

This directory contains documentation for the UnrealNG release process.

## Contents

| Document | Description |
|----------|-------------|
| [Release Strategy](./release-strategy.md) | Overall release process, versioning, and build matrix |
| [Release Testing](./release-testing.md) | How to test and validate the release workflow |

## Two Ways to Build a Release

```mermaid
flowchart LR
    subgraph Test["Testing (anytime, no tag needed)"]
        T1["Manual Dispatch"]
        T2["Builds main HEAD"]
        T3["Draft release<br/>(hidden, cleanup anytime)"]
        T1 --> T2 --> T3
    end

    subgraph Prod["Production (tag-triggered)"]
        P1["Push tag v*"]
        P2["Builds tagged commit"]
        P3["Public release"]
        P1 --> P2 --> P3
    end

    Test -->|"Everything works?"| Prod
```

### Quick Test (No Tag Needed)

**Run workflow** on `master` (Actions → **Release Build**, or `gh workflow run release.yml --ref master`) builds all
platforms and replaces the rolling pre-release `continuous` (`/releases/tag/continuous`). On any other branch it builds
and verifies the packages without publishing. A run takes about 3-4 hours (macOS Intel is the longest job).

While it runs, land no change to `.github/workflows/*`: the publish step would fail with a 403 after the previous
snapshot is already deleted. Rules: [Release Guidelines](../guidelines/release-guidelines.md); steps and
troubleshooting: [the release build recipe](../../.recipe/testing/release-build.md).

See [Release Testing](./release-testing.md) for detailed options.

### Production Release

```bash
# 1. Tag the release
git tag -a v1.0.0 -m "Release v1.0.0"

# 2. Push the tag (triggers build)
git push origin v1.0.0

# 3. Monitor at: https://github.com/alfishe/unreal-ng/actions
```

## Architecture Overview

```mermaid
flowchart TB
    subgraph Trigger["Triggers"]
        T1["Tag Push<br/>v*"]
        T2["Manual Dispatch<br/>(no tag needed)"]
    end

    subgraph Build["Parallel Builds"]
        B1["Linux"]
        B2["Windows<br/>MSVC"]
        B3["Windows<br/>MinGW"]
        B4["macOS<br/>Intel"]
        B5["macOS<br/>ARM64"]
    end

    subgraph Release["GitHub Release"]
        R1["5 Packages"]
        R2["Checksums"]
        R3["Release Notes"]
    end

    T1 --> Build
    T2 --> Build
    Build --> Release
```

## Related Files

| File | Location | Purpose |
|------|----------|---------|
| Release Workflow | `.github/workflows/release.yml` | Main release automation |
| CI Workflow | `.github/workflows/cmake-ci.yml` | Continuous integration |
| Docker Build | `.github/workflows/docker-build.yml` | Build container |
| Dockerfile | `docker/Dockerfile.universal` | Linux build environment |
| CMakeLists.txt | `CMakeLists.txt` | Build configuration |
