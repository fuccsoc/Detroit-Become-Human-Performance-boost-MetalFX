#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
CACHE_DIR="${1:-$PROJECT_DIR/cache/detroit-msl-library-cache}"
JOBS="${2:-8}"
COMPILE_SCRIPT="$PROJECT_DIR/backends/moltenvk-detroit/Detroit-MoltenVK-unofficial-0.03/Scripts/compile_msl_library_cache.sh"

# On Xcode 26/27+, MetalToolchain is a separate cryptex component;
# auto-detect its Toolchain Identifier if default xcrun cannot run metal.
if ! xcrun -sdk macosx metal --version >/dev/null 2>&1; then
    TC_ID="$(xcodebuild -showComponent MetalToolchain 2>/dev/null | awk -F': ' '/Toolchain Identifier:/ {print $2; exit}')"
    if [[ -n "$TC_ID" ]]; then
        export TOOLCHAINS="$TC_ID"
        echo "Using MetalToolchain: $TOOLCHAINS"
    fi
fi

xcrun -sdk macosx metal --version
exec bash "$COMPILE_SCRIPT" -j "$JOBS" "$CACHE_DIR"
