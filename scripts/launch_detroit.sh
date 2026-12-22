#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

# Auto-detect CrossOver (Preview or standard) vs Sikarugir
USE_CROSSOVER=0
CX_APP="${DETROIT_CROSSOVER_APP:-}"
if [[ -z "$CX_APP" ]]; then
    if [[ -d "/Applications/CrossOver Preview.app" ]]; then
        CX_APP="/Applications/CrossOver Preview.app"
    elif [[ -d "/Applications/CrossOver.app" ]]; then
        CX_APP="/Applications/CrossOver.app"
    fi
fi
CX_BOTTLE_NAME="${DETROIT_CX_BOTTLE:-Steam}"
CX_BOTTLE_DIR="${DETROIT_CX_BOTTLE_DIR:-$HOME/Library/Application Support/CrossOver/Bottles/$CX_BOTTLE_NAME}"

WRAPPER="${DETROIT_WRAPPER:-$HOME/Applications/Sikarugir/Steam.app}"
if [[ -z "${DETROIT_WRAPPER:-}" && ! -d "$WRAPPER" && -n "$CX_APP" && -d "$CX_BOTTLE_DIR" ]]; then
    USE_CROSSOVER=1
fi

if [[ "$USE_CROSSOVER" -eq 1 ]]; then
    CX_SHARED="$CX_APP/Contents/SharedSupport/CrossOver"
    WINE_BIN="$PROJECT_DIR/bin/wine"
    WINEPREFIX_DIR="$CX_BOTTLE_DIR"
else
    WINE_BIN="$WRAPPER/Contents/SharedSupport/wine/bin/wine"
    WINEPREFIX_DIR="$WRAPPER/Contents/SharedSupport/prefix"
fi

GAME_DIR="${DETROIT_GAME_DIR:-$WINEPREFIX_DIR/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human}"
GAME_EXE="$GAME_DIR/DetroitBecomeHuman.exe"
LOG_DIR="$PROJECT_DIR/logs"
BENCH_DIR="$PROJECT_DIR/benchmarks"
PROXY_DIR="$PROJECT_DIR/build/proxy"

BACKEND="detroit-mvk"
DEBUG_VULKAN=0
DEBUG_MVK=0
PRINT_LIBS=0
HUD=1
TELEMETRY=1
DRAW_STATS=0
TIMEOUT_SEC=0
NO_STEAM_OVERLAY=0
LABEL=""
VK_LAYERS=""
GFXR_FRAMES=""
GFXR_TRIGGER=""
OPT_POOL_SCALE=1
OPT_SANITIZE_BLEND=0
OPT_SKIP_PCACHE=0
OPT_FAST_PCACHE=0
OPT_NOOP_PCACHE_SAVE=0
OPT_SUBMIT_BATCH=0
OPT_FAST_MATH=0
OPT_METALFX_SCALE="0"
OPT_METALFX_RETINA=0
AUTO_SEED_KK=1
EXEC_MODE=0

usage() {
    cat <<EOF
Usage: $0 [options]
  --backend <wrapper-cx|wrapper-mvk|sdk-mvk|detroit-mvk|loader-mvk|loader-detroit-mvk|kosmickrisp|custom:/path/to/libMoltenVK.dylib>
  --wrapper <path>     Path to Sikarugir Steam.app wrapper (default: \$HOME/Applications/Sikarugir/Steam.app)
  --no-auto-seed       Do not auto-seed 320B QDCH VkPipelineCache.bin on KosmicKrisp (runs full 99k precompile)
  --no-telemetry       Bypass C++ Vulkan telemetry proxy (load backend directly)
  --draw-stats         Count per-frame draw/dispatch/bind calls in telemetry proxy
  --opt-pool-scale <N> Pre-size VkDescriptorPool by Nx (e.g. 4 or 8)
  --opt-sanitize-blend Disable invalid blendEnable on integer VkFormat attachments
  --opt-skip-pcache    Skip loading 994MB VkPipelineCache.bin (use .metallib cache directly)
  --opt-fast-pcache    Cache repeated vkGetPipelineCacheData(pData=NULL) size polls
  --opt-noop-pcache-save Return minimal empty pipeline cache header on save (avoids multi-GB KosmicKrisp save stalls)
  --opt-submit-batch   Coalesce consecutive fence-less, semaphore-less vkQueueSubmits
  --opt-fast-math      Enable MVK_CONFIG_FAST_MATH_ENABLED=1 (note: changes .metallib cache key)
  --opt-all            Enable safe Track A v2 bundle (pool-scale=4, sanitize-blend, fast-pcache, submit-batch)
  --metalfx <scale>    Enable Apple MetalFX Spatial Scaler (e.g. 0.67=Quality, 0.59=Balanced, 0.50=Perf, 1.0=Retina)
  --metalfx-retina     Output 2x physical Retina resolution from MetalFX Spatial Scaler
  --vk-layers <list>   Enable Khronos Vulkan layers (uses loader-detroit-mvk if backend not loader-*)
  --gfxr-frames <A-B>  Capture Vulkan frames A-B via VK_LAYER_LUNARG_gfxreconstruct (trimmed)
  --gfxr-trigger <key> Trigger GFXReconstruct capture on hotkey (e.g. F10)
  --debug-vulkan       Enable full WINEDEBUG=+vulkan trace and MVK_CONFIG_LOG_LEVEL=3
  --debug-mvk          Enable WINEDEBUG=err+all,warn+vulkan,fixme+vulkan and MVK_CONFIG_LOG_LEVEL=3
  --print-libs         Enable DYLD_PRINT_LIBRARIES=1 (only on Wine process)
  --no-hud             Disable MTL_HUD_ENABLED (default: enabled)
  --no-steam-overlay   Disable Steam Vulkan overlay/fossilize layers
  --timeout <sec>      Kill DetroitBecomeHuman.exe after <sec> seconds (0 = interactive)
  --exec               Replace shell process via exec (preserves LaunchServices PID for macOS Game Mode)
  --label <name>       Optional label for log & benchmark run directory
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --backend) BACKEND="$2"; shift 2 ;;
        --wrapper)
            USE_CROSSOVER=0
            WRAPPER="$2"
            WINE_BIN="$WRAPPER/Contents/SharedSupport/wine/bin/wine"
            WINEPREFIX_DIR="$WRAPPER/Contents/SharedSupport/prefix"
            GAME_DIR="${DETROIT_GAME_DIR:-$WINEPREFIX_DIR/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human}"
            GAME_EXE="$GAME_DIR/DetroitBecomeHuman.exe"
            shift 2 ;;
        --no-auto-seed) AUTO_SEED_KK=0; shift ;;
        --no-telemetry) TELEMETRY=0; shift ;;
        --draw-stats) DRAW_STATS=1; shift ;;
        --opt-pool-scale) OPT_POOL_SCALE="$2"; shift 2 ;;
        --opt-sanitize-blend) OPT_SANITIZE_BLEND=1; shift ;;
        --opt-skip-pcache) OPT_SKIP_PCACHE=1; shift ;;
        --opt-fast-pcache) OPT_FAST_PCACHE=1; shift ;;
        --opt-noop-pcache-save) OPT_NOOP_PCACHE_SAVE=1; shift ;;
        --opt-submit-batch) OPT_SUBMIT_BATCH=1; shift ;;
        --opt-fast-math) OPT_FAST_MATH=1; shift ;;
        --opt-all)
            OPT_POOL_SCALE=4
            OPT_SANITIZE_BLEND=1
            OPT_FAST_PCACHE=1
            OPT_SUBMIT_BATCH=1
            shift ;;
        --metalfx) OPT_METALFX_SCALE="$2"; shift 2 ;;
        --metalfx-retina) OPT_METALFX_RETINA=1; shift ;;
        --vk-layers) VK_LAYERS="$2"; shift 2 ;;
        --gfxr-frames) GFXR_FRAMES="$2"; shift 2 ;;
        --gfxr-trigger) GFXR_TRIGGER="$2"; shift 2 ;;
        --debug-vulkan) DEBUG_VULKAN=1; shift ;;
        --debug-mvk) DEBUG_MVK=1; shift ;;
        --print-libs) PRINT_LIBS=1; shift ;;
        --no-hud) HUD=0; shift ;;
        --no-steam-overlay) NO_STEAM_OVERLAY=1; shift ;;
        --timeout) TIMEOUT_SEC="$2"; shift 2 ;;
        --exec) EXEC_MODE=1; shift ;;
        --label) LABEL="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown arg: $1"; usage; exit 1 ;;
    esac
done

if [[ -n "$GFXR_FRAMES" || -n "$GFXR_TRIGGER" ]]; then
    if [[ -z "$VK_LAYERS" ]]; then
        VK_LAYERS="VK_LAYER_LUNARG_gfxreconstruct"
    elif [[ "$VK_LAYERS" != *VK_LAYER_LUNARG_gfxreconstruct* ]]; then
        VK_LAYERS="${VK_LAYERS}:VK_LAYER_LUNARG_gfxreconstruct"
    fi
fi

if [[ -n "$VK_LAYERS" && "$BACKEND" != loader-* ]]; then
    if [[ "$BACKEND" == "sdk-mvk" ]]; then
        BACKEND="loader-mvk"
    else
        BACKEND="loader-detroit-mvk"
    fi
fi

mkdir -p "$LOG_DIR" "$BENCH_DIR"
STAMP="$(date +%Y%m%d_%H%M%S)"
SAFE_BACKEND="${BACKEND//[:\/]/_}"
RUN_ID="${STAMP}_${SAFE_BACKEND}${LABEL:+_$LABEL}"
LOG_FILE="$LOG_DIR/${RUN_ID}.log"
RUN_BENCH_DIR="$BENCH_DIR/${RUN_ID}"

if [[ "$USE_CROSSOVER" -eq 1 ]]; then
    BASE_DYLD="$CX_SHARED/lib/x86_64:/usr/local/lib:/usr/lib:/usr/libexec:/usr/lib/system"
    # Ensure ad-hoc signed CrossOver wine loader (with allow-dyld-environment-variables) is up to date
    if [[ ! -x "$WINE_BIN" || "$CX_SHARED/lib/wine/x86_64-unix/wine" -nt "$WINE_BIN" ]]; then
        mkdir -p "$PROJECT_DIR/bin"
        cp -f "$CX_SHARED/lib/wine/x86_64-unix/wine" "$WINE_BIN"
        chmod 755 "$WINE_BIN"
        cat > "$PROJECT_DIR/bin/wine-cx.entitlements" <<'ENTEOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>com.apple.security.cs.allow-unsigned-executable-memory</key>
    <true/>
    <key>com.apple.security.cs.disable-executable-page-protection</key>
    <true/>
    <key>com.apple.security.cs.disable-library-validation</key>
    <true/>
    <key>com.apple.security.cs.allow-dyld-environment-variables</key>
    <true/>
</dict>
</plist>
ENTEOF
        codesign --remove-signature "$WINE_BIN" >/dev/null 2>&1 || true
        codesign --force --sign - --entitlements "$PROJECT_DIR/bin/wine-cx.entitlements" "$WINE_BIN" >/dev/null 2>&1
    fi
else
    BASE_DYLD="$WRAPPER/Contents/SharedSupport/wine/lib:$WRAPPER/Contents/SharedSupport/wine/lib64:$WRAPPER/Contents/Frameworks:$WRAPPER/Contents/Frameworks/GStreamer.framework/Libraries:/opt/wine/lib:/usr/lib:/usr/libexec:/usr/lib/system"
fi

REAL_ICD=""
case "$BACKEND" in
    wrapper-cx)
        if [[ "$USE_CROSSOVER" -eq 1 ]]; then
            REAL_ICD="$CX_SHARED/lib/x86_64/libMoltenVK.dylib"
            BACKEND_DIR="$CX_SHARED/lib/x86_64"
        else
            REAL_ICD="$WRAPPER/Contents/Frameworks/moltenvkcx/libMoltenVK.dylib"
            BACKEND_DIR="$WRAPPER/Contents/Frameworks/moltenvkcx"
        fi
        ;;
    wrapper-mvk)
        REAL_ICD="$WRAPPER/Contents/Frameworks/libMoltenVK.dylib"
        BACKEND_DIR="$WRAPPER/Contents/Frameworks"
        ;;
    sdk-mvk)
        REAL_ICD="/usr/local/lib/libMoltenVK.dylib"
        BACKEND_DIR="/usr/local/lib"
        export VK_DRIVER_FILES="/usr/local/share/vulkan/icd.d/MoltenVK_icd.json"
        export VK_ICD_FILENAMES="/usr/local/share/vulkan/icd.d/MoltenVK_icd.json"
        export MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM="${MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM:-3}"
        export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION="${MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
        ;;
    loader-mvk)
        # Route through Khronos Vulkan Loader (libvulkan.1.dylib) -> Stock MoltenVK 1.4.2
        REAL_ICD="/usr/local/lib/libvulkan.1.dylib"
        BACKEND_DIR="/usr/local/lib"
        TELEMETRY=1
        export DETROIT_INJECT_PORTABILITY_ENUM=1
        export VK_DRIVER_FILES="/usr/local/share/vulkan/icd.d/MoltenVK_icd.json"
        export VK_ICD_FILENAMES="/usr/local/share/vulkan/icd.d/MoltenVK_icd.json"
        export VK_LAYER_PATH="/usr/local/share/vulkan/explicit_layer.d"
        if [[ -n "$VK_LAYERS" ]]; then
            export VK_INSTANCE_LAYERS="$VK_LAYERS"
        fi
        export MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM="${MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM:-3}"
        export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION="${MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
        ;;
    loader-detroit-mvk)
        # Route through Khronos Vulkan Loader (libvulkan.1.dylib) -> MoltenVK-Detroit v0.03
        REAL_ICD="/usr/local/lib/libvulkan.1.dylib"
        BACKEND_DIR="$PROJECT_DIR/backends/moltenvk-detroit/Detroit-MoltenVK-unofficial-0.03"
        TELEMETRY=1
        export DETROIT_INJECT_PORTABILITY_ENUM=1
        export VK_DRIVER_FILES="$PROJECT_DIR/backends/moltenvk-detroit/detroit_mvk_icd.json"
        export VK_ICD_FILENAMES="$PROJECT_DIR/backends/moltenvk-detroit/detroit_mvk_icd.json"
        export VK_LAYER_PATH="/usr/local/share/vulkan/explicit_layer.d"
        if [[ -n "$VK_LAYERS" ]]; then
            export VK_INSTANCE_LAYERS="$VK_LAYERS"
        fi
        export MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM="${MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM:-3}"
        export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION="${MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
        export VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR="${VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR:-$PROJECT_DIR/cache/detroit-msl-library-cache}"
        mkdir -p "$VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR"
        if [[ -f "$PROJECT_DIR/scripts/sync_mvk_cache_registry_id.py" ]]; then
            python3 "$PROJECT_DIR/scripts/sync_mvk_cache_registry_id.py" "$VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR" || true
        fi
        ;;
    kosmickrisp)
        # Route through Khronos Vulkan Loader (libvulkan.1.dylib) -> Universal (x86_64+arm64) KosmicKrisp (Mesa 27 / Metal 4)
        if [[ -f "$PROJECT_DIR/backends/vulkan-loader/libvulkan.1.dylib" ]]; then
            REAL_ICD="$PROJECT_DIR/backends/vulkan-loader/libvulkan.1.dylib"
            BACKEND_DIR="$PROJECT_DIR/backends/vulkan-loader:$PROJECT_DIR/backends/kosmickrisp-universal"
        else
            REAL_ICD="/usr/local/lib/libvulkan.1.dylib"
            BACKEND_DIR="$PROJECT_DIR/backends/kosmickrisp-universal"
        fi
        KK_DIR="$PROJECT_DIR/backends/kosmickrisp-universal"
        TELEMETRY=1
        export DETROIT_INJECT_PORTABILITY_ENUM=1
        export VK_DRIVER_FILES="$KK_DIR/kosmickrisp_universal_icd.json"
        export VK_ICD_FILENAMES="$KK_DIR/kosmickrisp_universal_icd.json"
        if [[ -f "$KK_DIR/libvulkan_kosmickrisp.dylib" ]]; then
            cat > "$KK_DIR/kosmickrisp_universal_icd.json" <<EOF
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "$KK_DIR/libvulkan_kosmickrisp.dylib",
        "api_version": "1.4.335",
        "is_portability_driver": false
    }
}
EOF
        fi
        export VK_LAYER_PATH="/usr/local/share/vulkan/explicit_layer.d"
        export MESA_SHADER_CACHE_DIR="$PROJECT_DIR/cache/mesa-kosmickrisp-cache"
        export MESA_SHADER_CACHE_MAX_SIZE="${MESA_SHADER_CACHE_MAX_SIZE:-4G}"
        export MESA_KK_MTL4_ARCHIVE_DIR="$PROJECT_DIR/cache/kosmickrisp-mtl4-archives"
        export MESA_KK_MTL4_FLUSH_EVERY="${MESA_KK_MTL4_FLUSH_EVERY:-1500}"
        export MESA_KK_LIB_CACHE_MAX="${MESA_KK_LIB_CACHE_MAX:-4096}"
        export MESA_KK_MAXIMIZE_CONCURRENT_COMPILATION="${MESA_KK_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
        export DETROIT_OPT_FIX_HDR_FORMATS="${DETROIT_OPT_FIX_HDR_FORMATS:-1}"
        mkdir -p "$MESA_SHADER_CACHE_DIR" "$MESA_KK_MTL4_ARCHIVE_DIR"
        # Prune stale empty (<1MB) MTL4 archive shards so startup lookup stays fast
        find "$MESA_KK_MTL4_ARCHIVE_DIR" -maxdepth 1 -type f \( -name 'session_*.mtlarc' -o -name '*.metallib' \) -size -1024k -delete 2>/dev/null || true
        if [[ -n "$VK_LAYERS" ]]; then
            export VK_INSTANCE_LAYERS="$VK_LAYERS"
        fi
        ;;
    detroit-mvk)
        BACKEND_DIR="$PROJECT_DIR/backends/moltenvk-detroit/Detroit-MoltenVK-unofficial-0.03"
        REAL_ICD="$BACKEND_DIR/libMoltenVK.dylib"
        export MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM="${MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM:-3}"
        export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION="${MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
        export VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR="${VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR:-$PROJECT_DIR/cache/detroit-msl-library-cache}"
        mkdir -p "$VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR"
        if [[ -f "$PROJECT_DIR/scripts/sync_mvk_cache_registry_id.py" ]]; then
            python3 "$PROJECT_DIR/scripts/sync_mvk_cache_registry_id.py" "$VK_DTR_MSL_LIBRARY_DISK_CACHE_DIR" || true
        fi
        ;;
    custom:*)
        CUSTOM_PATH="${BACKEND#custom:}"
        if [[ -d "$CUSTOM_PATH" ]]; then
            BACKEND_DIR="$CUSTOM_PATH"
            REAL_ICD="$CUSTOM_PATH/libMoltenVK.dylib"
        else
            REAL_ICD="$CUSTOM_PATH"
            BACKEND_DIR="$(dirname "$CUSTOM_PATH")"
        fi
        export MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM="${MVK_CONFIG_SHADER_COMPRESSION_ALGORITHM:-3}"
        export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION="${MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
        ;;
    *)
        echo "Unsupported backend: $BACKEND"
        exit 1
        ;;
esac

if [[ ! -f "$REAL_ICD" ]]; then
    echo "ERROR: Real Vulkan ICD not found: $REAL_ICD" >&2
    exit 1
fi

if [[ "$TELEMETRY" -eq 1 && -f "$PROXY_DIR/libMoltenVK.dylib" ]]; then
    mkdir -p "$RUN_BENCH_DIR"
    EFFECTIVE_REAL_ICD="$REAL_ICD"
    if [[ "$USE_CROSSOVER" -eq 1 ]]; then
        # CrossOver's win32u.so has LC_RPATH pointing to stock libMoltenVK.dylib, so we use
        # DYLD_LIBRARY_PATH to intercept libMoltenVK.dylib. Symlink the real ICD under a
        # distinct filename so dyld doesn't redirect the proxy's dlopen back to itself.
        if [[ "$(basename "$REAL_ICD")" == "libMoltenVK.dylib" ]]; then
            mkdir -p "$PROJECT_DIR/bin"
            EFFECTIVE_REAL_ICD="$PROJECT_DIR/bin/libMoltenVK_real_icd.dylib"
            ln -sf "$REAL_ICD" "$EFFECTIVE_REAL_ICD"
        fi
        export DYLD_LIBRARY_PATH="$PROXY_DIR:$CX_SHARED/lib/wine/x86_64-unix"
        export DYLD_FALLBACK_LIBRARY_PATH="$BACKEND_DIR:$BASE_DYLD"
    else
        export DYLD_FALLBACK_LIBRARY_PATH="$PROXY_DIR:$BACKEND_DIR:/usr/local/lib:$BASE_DYLD"
    fi
    export DETROIT_REAL_VK_ICD="$EFFECTIVE_REAL_ICD"
    export DETROIT_TELEMETRY_DIR="$RUN_BENCH_DIR"
    export DETROIT_RUN_LABEL="$RUN_ID"
    export DETROIT_TELEMETRY_DRAW_STATS="$DRAW_STATS"
    export DETROIT_OPT_POOL_SCALE="$OPT_POOL_SCALE"
    export DETROIT_OPT_SANITIZE_BLEND="$OPT_SANITIZE_BLEND"
    export DETROIT_OPT_SKIP_PIPELINE_CACHE_LOAD="$OPT_SKIP_PCACHE"
    export DETROIT_OPT_FAST_PCACHE_SIZE="$OPT_FAST_PCACHE"
    export DETROIT_OPT_NOOP_PCACHE_SAVE="${DETROIT_OPT_NOOP_PCACHE_SAVE:-$OPT_NOOP_PCACHE_SAVE}"
    export DETROIT_OPT_SUBMIT_BATCH="$OPT_SUBMIT_BATCH"
    export DETROIT_METALFX_SCALE="$OPT_METALFX_SCALE"
    export DETROIT_METALFX_RETINA="$OPT_METALFX_RETINA"
    if [[ "$OPT_METALFX_SCALE" != "0" ]]; then
        # Ensure perceptual sRGB output matching MTLFXSpatialScalerColorProcessingModePerceptual
        export DETROIT_OPT_FIX_HDR_FORMATS="${DETROIT_OPT_FIX_HDR_FORMATS:-1}"
        # Keep MoltenVK queue commits synchronous on CPU so MetalFX encodes strictly in-order on MTLCommandQueue
        export MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS="${MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS:-1}"
    fi
else
    if [[ "$USE_CROSSOVER" -eq 1 ]]; then
        export DYLD_LIBRARY_PATH="$BACKEND_DIR:$CX_SHARED/lib/wine/x86_64-unix"
        export DYLD_FALLBACK_LIBRARY_PATH="$BASE_DYLD"
    else
        export DYLD_FALLBACK_LIBRARY_PATH="$BACKEND_DIR:/usr/local/lib:$BASE_DYLD"
    fi
fi

if [[ -n "$GFXR_FRAMES" || -n "$GFXR_TRIGGER" ]]; then
    GFXR_DIR="$PROJECT_DIR/traces"
    mkdir -p "$GFXR_DIR"
    export GFXRECON_CAPTURE_FILE="$GFXR_DIR/${RUN_ID}.gfxr"
    export GFXRECON_CAPTURE_FILE_TIMESTAMP=false
    export GFXRECON_CAPTURE_COMPRESSION_TYPE=LZ4
    # Use 'assisted' (vkFlushMappedMemoryRanges) to avoid SIGSEGV/mprotect conflicts with Wine SEH under Rosetta 2
    export GFXRECON_MEMORY_TRACKING_MODE=assisted
    export GFXRECON_LOG_LEVEL=info
    if [[ -n "$GFXR_FRAMES" ]]; then
        export GFXRECON_CAPTURE_FRAMES="$GFXR_FRAMES"
    fi
    if [[ -n "$GFXR_TRIGGER" ]]; then
        export GFXRECON_CAPTURE_TRIGGER="$GFXR_TRIGGER"
        export GFXRECON_CAPTURE_TRIGGER_FRAMES=10
    fi
fi

export WINEPREFIX="$WINEPREFIX_DIR"
export WINEESYNC=1
export WINEMSYNC=1
export ROSETTA_ADVERTISE_AVX=1
if [[ "$USE_CROSSOVER" -eq 1 ]]; then
    export CX_ROOT="$CX_SHARED"
    export CX_BOTTLE="$CX_BOTTLE_NAME"
    export WINELOADER="$WINE_BIN"
    export CX_WINELOADER="$WINE_BIN"
    export WINELOADERNOEXEC=1
    export WINESERVER="$CX_SHARED/bin/wineserver"
    export WINEDLLPATH="$CX_SHARED/lib/wine/x86_64-windows:$CX_SHARED/lib/wine/i386-windows:$CX_SHARED/lib/wine/x86_64-unix:$CX_SHARED/lib/wine"
else
    export CX_ROOT="$WRAPPER/Contents/SharedSupport/wine"
    export WINEDLLPATH="$WRAPPER/Contents/SharedSupport/wine/lib/x86_64-windows:$WRAPPER/Contents/SharedSupport/wine/lib/i386-windows:$WRAPPER/Contents/SharedSupport/wine/lib/x86_64-unix"
    export WINEDLLPATH_PREPEND="$WRAPPER/Contents/Frameworks/renderer/d3dmetal/wine"
fi
export MVK_CONFIG_FAST_MATH_ENABLED="${MVK_CONFIG_FAST_MATH_ENABLED:-$OPT_FAST_MATH}"
export MVK_CONFIG_RESUME_LOST_DEVICE="${MVK_CONFIG_RESUME_LOST_DEVICE:-1}"
export MTL_HUD_ENABLED="$HUD"
export SteamAppId=1222140
export SteamGameId=1222140

if [[ "$NO_STEAM_OVERLAY" -eq 1 ]]; then
    export DISABLE_VK_LAYER_VALVE_steam_overlay_1=1
    export DISABLE_VK_LAYER_VALVE_steam_fossilize_1=1
fi

if [[ "$DEBUG_VULKAN" -eq 1 ]]; then
    export WINEDEBUG="err+all,warn+vulkan,fixme+vulkan,trace+vulkan"
    export MVK_CONFIG_LOG_LEVEL="${MVK_CONFIG_LOG_LEVEL:-3}"
elif [[ "$DEBUG_MVK" -eq 1 ]]; then
    export WINEDEBUG="err+all,warn+vulkan,fixme+vulkan"
    export MVK_CONFIG_LOG_LEVEL="${MVK_CONFIG_LOG_LEVEL:-3}"
else
    export WINEDEBUG="${WINEDEBUG:-err+vulkan,fixme+vulkan}"
    export MVK_CONFIG_LOG_LEVEL="${MVK_CONFIG_LOG_LEVEL:-1}"
fi

{
    echo "=== Launch Detroit: Become Human ==="
    echo "Run ID:    $RUN_ID"
    echo "Backend:   $BACKEND"
    echo "Real ICD:  $REAL_ICD"
    echo "Telemetry: $TELEMETRY (dir=${DETROIT_TELEMETRY_DIR:-<off>}, draw_stats=$DRAW_STATS)"
    echo "DYLD_LIBRARY_PATH=${DYLD_LIBRARY_PATH:-<unset>}"
    echo "DYLD_FALLBACK_LIBRARY_PATH=$DYLD_FALLBACK_LIBRARY_PATH"
    echo "VK_DRIVER_FILES=${VK_DRIVER_FILES:-<unset>}"
    echo "VK_INSTANCE_LAYERS=${VK_INSTANCE_LAYERS:-<unset>}"
    echo "MVK_CONFIG_LOG_LEVEL=$MVK_CONFIG_LOG_LEVEL"
    echo "MTL_HUD_ENABLED=$MTL_HUD_ENABLED"
    echo "WINEDEBUG=$WINEDEBUG"
    echo "Timeout:   ${TIMEOUT_SEC}s"
    echo "===================================="
} | tee "$LOG_FILE"

if [[ ! -f "$GAME_EXE" ]]; then
    echo "ERROR: DetroitBecomeHuman.exe not found at: $GAME_EXE" | tee -a "$LOG_FILE" >&2
    exit 1
fi

if [[ "$USE_CROSSOVER" -eq 1 ]]; then
    if ! pgrep -fi 'Steam\\steam\.exe' >/dev/null 2>&1; then
        CX_STEAM_APP="$HOME/Applications/CrossOver/$CX_BOTTLE_NAME/Steam.app"
        if [[ -d "$CX_STEAM_APP" ]]; then
            echo "Starting CrossOver Steam ($CX_STEAM_APP)..." | tee -a "$LOG_FILE"
            open "$CX_STEAM_APP"
            for _ in $(seq 1 25); do
                pgrep -fi 'steamwebhelper' >/dev/null 2>&1 && { sleep 3; break; }
                sleep 1
            done
        fi
    fi
    # Temporarily switch RetinaMode=n for Detroit's startup so MetalFX renders at 1512x982 and
    # upscales to 3024x1964 Retina, then restore RetinaMode=y so Steam & other apps stay 2x Retina.
    if [[ "$OPT_METALFX_RETINA" -eq 1 ]]; then
        WINEDEBUG="-all" DYLD_LIBRARY_PATH="$CX_SHARED/lib/wine/x86_64-unix" \
            "$WINE_BIN" reg add "HKCU\\Software\\Wine\\Mac Driver" /v RetinaMode /t REG_SZ /d n /f >/dev/null 2>&1 || true
        (
            sleep 10
            WINEDEBUG="-all" DYLD_LIBRARY_PATH="$CX_SHARED/lib/wine/x86_64-unix" \
                "$WINE_BIN" reg add "HKCU\\Software\\Wine\\Mac Driver" /v RetinaMode /t REG_SZ /d y /f >/dev/null 2>&1 || true
        ) >/dev/null 2>&1 &
    fi
fi

cd "$GAME_DIR"

# Safely swap per-backend VkPipelineCache.bin so MoltenVK (994MB) and KosmicKrisp never clobber each other
SC_DIR="$GAME_DIR/ShaderCache"
CACHE_GROUP="mvk"
if [[ "$BACKEND" == "kosmickrisp" ]]; then
    CACHE_GROUP="kk"
fi
if [[ -d "$SC_DIR" ]]; then
    CUR_GROUP="mvk"
    if [[ -f "$SC_DIR/.active_cache_group" ]]; then
        CUR_GROUP="$(cat "$SC_DIR/.active_cache_group")"
    fi
    if [[ "$CUR_GROUP" != "$CACHE_GROUP" ]]; then
        if [[ -f "$SC_DIR/VkPipelineCache.bin" ]]; then
            mv "$SC_DIR/VkPipelineCache.bin" "$SC_DIR/VkPipelineCache.${CUR_GROUP}.bin"
        fi
        if [[ -f "$SC_DIR/VkPipelineCache.${CACHE_GROUP}.bin" ]]; then
            mv "$SC_DIR/VkPipelineCache.${CACHE_GROUP}.bin" "$SC_DIR/VkPipelineCache.bin"
        fi
        printf '%s\n' "$CACHE_GROUP" > "$SC_DIR/.active_cache_group"
        echo "Swapped ShaderCache/VkPipelineCache.bin: $CUR_GROUP -> $CACHE_GROUP" | tee -a "$LOG_FILE"
    fi
fi

# Auto-seed 320-byte QDCH header on KosmicKrisp if VkPipelineCache.bin is missing or UUID changed
if [[ "$BACKEND" == "kosmickrisp" && "$AUTO_SEED_KK" -eq 1 && -f "$PROJECT_DIR/scripts/seed_kk_pipeline_cache.py" ]]; then
    rm -f "$SC_DIR/CorruptedCache"
    DETROIT_WRAPPER="$WRAPPER" DETROIT_GAME_DIR="$GAME_DIR" \
        python3 "$PROJECT_DIR/scripts/seed_kk_pipeline_cache.py" --if-needed 2>&1 | tee -a "$LOG_FILE" || true
fi

RUN_CMD=("$WINE_BIN" "$GAME_EXE")
if [[ "$PRINT_LIBS" -eq 1 ]]; then
    RUN_CMD=(env DYLD_PRINT_LIBRARIES=1 "$WINE_BIN" "$GAME_EXE")
fi

if [[ "$TIMEOUT_SEC" -gt 0 ]]; then
    "${RUN_CMD[@]}" >> "$LOG_FILE" 2>&1 &
    GAME_PID=$!
    echo "Started PID=$GAME_PID, monitoring for up to ${TIMEOUT_SEC}s..."
    ELAPSED=0
    GFXR_STABLE=0
    GFXR_LAST_SIZE=0
    while kill -0 "$GAME_PID" 2>/dev/null && [[ "$ELAPSED" -lt "$TIMEOUT_SEC" ]]; do
        sleep 1
        ELAPSED=$((ELAPSED + 1))
        if grep -q "Assertion failed\|_wassert\|terminating due to uncaught exception" "$LOG_FILE" 2>/dev/null; then
            echo "Detected crash/assert at t=${ELAPSED}s; waiting 2s for flush then terminating..."
            sleep 2
            break
        fi
        if [[ -n "${GFXRECON_CAPTURE_FILE:-}" && -f "${GFXRECON_CAPTURE_FILE:-}" ]]; then
            CUR_SIZE="$(stat -f%z "$GFXRECON_CAPTURE_FILE" 2>/dev/null || echo 0)"
            if [[ "$CUR_SIZE" -gt 1048576 && "$CUR_SIZE" -eq "$GFXR_LAST_SIZE" ]]; then
                GFXR_STABLE=$((GFXR_STABLE + 1))
                if [[ "$GFXR_STABLE" -ge 5 ]]; then
                    echo "GFXR capture finished (${CUR_SIZE} bytes) at t=${ELAPSED}s; stopping cleanly..."
                    break
                fi
            else
                GFXR_STABLE=0
                GFXR_LAST_SIZE="$CUR_SIZE"
            fi
        fi
    done
    if kill -0 "$GAME_PID" 2>/dev/null; then
        kill -TERM "$GAME_PID" 2>/dev/null || true
        sleep 2
        kill -KILL "$GAME_PID" 2>/dev/null || true
    fi
    pkill -f "DetroitBecomeHuman.exe" 2>/dev/null || true
    wait "$GAME_PID" 2>/dev/null || true
elif [[ "$EXEC_MODE" -eq 1 ]]; then
    exec "${RUN_CMD[@]}" >> "$LOG_FILE" 2>&1
else
    set +e
    "${RUN_CMD[@]}" 2>&1 | tee -a "$LOG_FILE"
    set -e
fi

echo "Log saved to: $LOG_FILE"
if [[ -f "$RUN_BENCH_DIR/summary.json" ]]; then
    echo "Telemetry saved to: $RUN_BENCH_DIR/summary.json"
fi
