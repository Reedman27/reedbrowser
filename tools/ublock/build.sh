#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
#
# Build ReedBrowser's uBlock Origin fork: upstream gorhill/uBlock at a pinned
# release tag, plus any patches in tools/ublock/patches/*.patch (applied in
# name order). Produces a Firefox (MV2) .xpi that ReedBrowser installs with
#   reedbrowser --install-extension dist/uBlock0_<version>.reedbrowser.xpi
#
# uBlock Origin is GPL-3.0-or-later; the result stays under that licence.
# Upstream: https://github.com/gorhill/uBlock
#
# Usage: tools/ublock/build.sh [output-dir]   (default: ./dist)
set -euo pipefail

UBO_TAG="${UBO_TAG:-1.77.4}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$(mkdir -p "${1:-dist}" && cd "${1:-dist}" && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

for tool in git python3 zip; do
    command -v "$tool" >/dev/null || { echo "missing: $tool" >&2; exit 1; }
done

echo "*** Fetching uBlock Origin $UBO_TAG"
git clone --quiet --depth 1 --branch "$UBO_TAG" https://github.com/gorhill/uBlock.git "$WORK/uBlock"
cd "$WORK/uBlock"

shopt -s nullglob
for p in "$HERE"/patches/*.patch; do
    echo "*** Applying $(basename "$p")"
    git apply --whitespace=nowarn "$p"
done

echo "*** Fetching filter-list assets (uBlockOrigin/uAssets)"
bash tools/pull-assets.sh >/dev/null

echo "*** Building the Firefox package"
bash tools/make-firefox.sh all >/dev/null

xpi="$OUT/uBlock0_${UBO_TAG}.reedbrowser.xpi"
cp dist/build/uBlock0.firefox.xpi "$xpi"
echo "*** Done: $xpi"
echo "    Install: reedbrowser --install-extension \"$xpi\""
