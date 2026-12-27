#!/usr/bin/env bash
# fetch-refs.sh: the MiSTer ZX-Spectrum core at the pinned commit into refs/ZX-Spectrum_MISTer (git-ignored)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
URL=https://github.com/MiSTer-devel/ZX-Spectrum_MISTer.git
COMMIT=cbcd87a  # the core the sweep in testdata/ports/mister-zx-spectrum-sweep.txt comes from
DIR="$HERE/refs/ZX-Spectrum_MISTer"

if [[ ! -d "$DIR/.git" ]]; then
    mkdir -p "$HERE/refs"
    git clone -q --filter=blob:none "$URL" "$DIR"
fi
git -C "$DIR" fetch -q origin
git -C "$DIR" -c advice.detachedHead=false checkout -q "$COMMIT"
echo "refs/ZX-Spectrum_MISTer at $(git -C "$DIR" rev-parse --short HEAD)"
