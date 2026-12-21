#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

TRACE="${1:?Usage: $0 <trace.gfxr> [moltenvk|detroit-mvk|kosmickrisp] [loop_count]}"
DRIVER="${2:-moltenvk}"   # moltenvk | detroit-mvk | kosmickrisp
LOOP_COUNT="${3:-0}"      # 0 = replay frames 1-6 once; >0 = loop frame 3 N times

OUT_DIR="$PROJECT_DIR/benchmarks/replay_${DRIVER}$([ "$LOOP_COUNT" -gt 0 ] && echo "_loop${LOOP_COUNT}" || echo "")"
mkdir -p "$OUT_DIR"

case "$DRIVER" in
    moltenvk)
        export VK_DRIVER_FILES="/usr/local/share/vulkan/icd.d/MoltenVK_icd.json"
        export MVK_CONFIG_LOG_LEVEL=2
        ;;
    detroit-mvk)
        export VK_DRIVER_FILES="$PROJECT_DIR/backends/moltenvk-detroit/detroit_mvk_icd.json"
        export VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR="$PROJECT_DIR/cache/detroit-msl-library-cache"
        export MVK_CONFIG_LOG_LEVEL=2
        ;;
    kosmickrisp)
        export VK_DRIVER_FILES="/usr/local/share/vulkan/icd.d/libkosmickrisp_icd.json"
        ;;
    *)
        echo "Unknown driver: $DRIVER" >&2
        exit 1
        ;;
esac
export VK_ICD_FILENAMES="$VK_DRIVER_FILES"
export DYLD_FALLBACK_LIBRARY_PATH="/usr/local/lib:${DYLD_FALLBACK_LIBRARY_PATH:-}"

ARGS=(
    --opcd
    --remove-unsupported
    --sfa
    -m rebind
    --log-level info
    --measurement-file "$OUT_DIR/measurement.json"
)

if [[ "$LOOP_COUNT" -gt 0 ]]; then
    ARGS+=(--loop-frame 3 --loop-count "$LOOP_COUNT")
else
    ARGS+=(--mfr 1-6 --screenshots 3 --screenshot-format png --screenshot-dir "$OUT_DIR" --screenshot-prefix "${DRIVER}")
fi

echo "=== Native arm64 gfxrecon-replay: driver=$DRIVER loop=$LOOP_COUNT ==="
echo "VK_DRIVER_FILES=$VK_DRIVER_FILES"
echo "OUT_DIR=$OUT_DIR"
arch -arm64 /usr/local/bin/gfxrecon-replay "${ARGS[@]}" "$TRACE" 2>&1 | tee "$OUT_DIR/replay.log"
echo "=== Measurement JSON ==="
cat "$OUT_DIR/measurement.json" 2>/dev/null || true
