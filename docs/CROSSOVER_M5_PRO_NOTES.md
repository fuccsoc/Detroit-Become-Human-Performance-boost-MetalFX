# CrossOver Preview + Apple M5 Pro (Metal 4 / KosmicKrisp) Patches & Benchmarks

> **Credit:** Built on top of **[RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX](https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX)** (and its MoltenVK integration with [DiAvisoo/MoltenVK-Detroit](https://github.com/DiAvisoo/MoltenVK-Detroit)). All core Track A Vulkan proxy optimizations, Mesa KosmicKrisp Metal 4 patches, and the prebuilt Universal binaries come from the original toolkit.

This document summarizes **CrossOver / CrossOver Preview** compatibility patches, **KosmicKrisp MetalFX Spatial** extensions, swapchain stability fixes, real-world **Apple M5 Pro** benchmarks, and critical troubleshooting discoveries gathered during extended playthroughs on **macOS 26.7.4**.

---

## Test Machine & Environment

| Component | Spec |
|---|---|
| **SoC** | Apple **M5 Pro** (15-core CPU: 5 Super + 10 Performance; 16-core GPU with native **Metal 4**) |
| **Memory** | 24 GB Unified Memory |
| **Display** | 14" Built-in Liquid Retina XDR (`3024 × 1964`, 120 Hz ProMotion) |
| **OS** | macOS `26.7.4` |
| **Wine / Wrapper** | **CrossOver Preview** (`20261015`, Bottle `Steam`, `WINEMSYNC=1`, `RetinaMode="y"`) |
| **Vulkan Loader** | Self-contained Universal (`x86_64 + arm64`) Khronos Loader `1.4.370.0` in `backends/vulkan-loader/` |
| **Driver** | Universal Patched Mesa 27 **KosmicKrisp** (Metal 4, `v1.0.0` release) |

---

## What This Fork Adds / Changes

### 1. First-Class CrossOver / CrossOver Preview Support (`scripts/launch_detroit.sh`, `seed_kk_pipeline_cache.py`, `patch_detroit_dof.py`)
Stock CrossOver differs from Sikarugir in several ways that broke `DYLD_FALLBACK_LIBRARY_PATH` injection out of the box:
- **Auto-detection:** Automatically detects `/Applications/CrossOver Preview.app` or `/Applications/CrossOver.app` and the `Steam` bottle (`DETROIT_CX_BOTTLE`, `DETROIT_CROSSOVER_APP`) when Sikarugir is not installed, without modifying CrossOver's `.app` bundle.
- **Hardened Runtime `DYLD_*` workaround (`bin/wine`):** CrossOver's signed `x86_64-unix/wine` binary strips `DYLD_LIBRARY_PATH` / `DYLD_FALLBACK_LIBRARY_PATH`. `launch_detroit.sh` copies the 33 KB `wine` stub into `bin/wine`, ad-hoc signs it with `com.apple.security.cs.allow-dyld-environment-variables`, and exports `WINELOADERNOEXEC=1` so `ntdll.so` does not re-exec the signed CrossOver binary.
- **`DYLD_LIBRARY_PATH` + anti-recursion ICD symlink:** CrossOver's `winemac.so` / `win32u.so` hardcodes `LC_RPATH` to CrossOver's bundled `libMoltenVK.dylib` (1.2.10), ignoring `DYLD_FALLBACK_LIBRARY_PATH`. We intercept via `DYLD_LIBRARY_PATH` and symlink real `libMoltenVK.dylib` ICDs under `bin/libMoltenVK_real_icd.dylib` so the proxy's `dlopen` never recurses into itself.
- **Self-contained local Vulkan Loader:** `launch_detroit.sh` and `seed_kk_pipeline_cache.py` automatically prefer `backends/vulkan-loader/{libvulkan.1.dylib,vulkaninfo}` when present, avoiding any `/usr/local` pollution.
- **KosmicKrisp ICD fix:** Sets `"is_portability_driver": false` in `kosmickrisp_universal_icd.json` so `vulkaninfo` and the Khronos Loader enumerate KosmicKrisp cleanly.
- **Cache hygiene:** Auto-cleans `ShaderCache/CorruptedCache` before seeding and prunes stale empty (`<1 MB`) `.mtlarc` shards so startup archive lookup stays fast.
- **Steam relaunch prevention:** Place `steam_appid.txt` containing `1222140` in the game directory so `SteamAPI_RestartAppIfNecessary` does not bounce the launch back into stock CrossOver Wine.

### 2. Swapchain Submit-Batch Flush Fix (`src/vk_proxy/detroit_vk_proxy.cpp`)
- Added `flush_pending_submits(VK_NULL_HANDLE)` before native `vkCreateSwapchainKHR` and `vkDestroySwapchainKHR` calls so coalesced fence-less command buffers can never race with swapchain teardown/recreation.

### 3. Experimental KosmicKrisp MetalFX Spatial Support (`src/vk_proxy/detroit_metalfx.{h,mm}`, `detroit_vk_proxy.cpp`)
- Extended the MetalFX Spatial proxy beyond MoltenVK (`VK_EXT_metal_objects`) to also work on **KosmicKrisp** via **`VK_EXT_external_memory_metal`** (`MTLHeap` → zero-copy `MTLTexture`) + direct asynchronous `CAMetalLayer` presentation (`detroit_metalfx_create_direct_scaler`, `detroit_metalfx_present_direct_async`).
- Fixed a Retina swapchain scaling blowup (`12096 × 7856`) when `--metalfx-retina` ran under CrossOver `RetinaMode="y"` by deriving the Retina target size from `CAMetalLayer.bounds.size`.
- *Note:* On M5 Pro, **native `3024 × 1964` Metal 4 + in-game Resolution Scale (`0.70–0.85`) + FidelityFX CAS** proved simpler, crisper, and equally fast (heavy crowd plazas are Rosetta 2 CPU-bound regardless of render resolution), so native Metal 4 is our recommended daily driver on Pro/Max chips.

### 4. Live Precompilation Dashboard (`scripts/watch_precompile.py`)
- Added a terminal dashboard that parses live `[kk-shader-stats]` and `[kk-mtl4-stats]` logs to show real-time pipeline count (`X / 99,453`), rolling compilation speed (`pipelines/sec`), ETA, `MTL4Archive` flushes, and Unified Memory usage.

---

## Real Benchmarks & Telemetry (Apple M5 Pro, 24 GB, macOS 26.7.4)

### 1. Full 99,453-Pipeline Upfront Precompilation (KosmicKrisp Metal 4)
- **Total time:** **23 min 30 sec** (`~70.5 pipelines/sec` sustained across 14 concurrent Metal 4 compilation threads).
- **Persistent caches produced:**
  - `cache/mesa-kosmickrisp-cache/` (`Mesa disk_cache`): **2.1 GB**
  - `cache/kosmickrisp-mtl4-archives/`: **4 `MTL4Archive` shards (`66M`, `112M`, `68M`, `65M`) + 2 `.metallib` (`27M`, `38M`)**
  - Apple Metal system cache (`com.apple.metal`): **2.2 GB** (`libraries.data` + `functions.data`)
- **Thermal / power behavior:** Zero thermal throttling warnings (`pmset -g therm`), macOS desktop/apps remained completely responsive during compilation.

### 2. Live Gameplay Telemetry (`3024 × 1964` Native Retina, Metal 4 + Track A)

| Session | Config | Duration | Frames Presented | Median FPS (`p50`) | `p95` Frame Time | `p99` Frame Time | Driver Submits Coalesced | Peak Unified Memory (`phys_footprint`) |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| Native 3K (`scale 0.85`) | `pool_scale=12`, `BLOOM=1`, `SSR=1` | 15.3 min | 39,413 | **`52.9 FPS`** (`18.9 ms`) | `28.6 ms` | `44.1 ms` | **-65.9%** (`1.43M → 489k`) | `12.76 GB` |
| Native 3K (`scale 0.70`) | `pool_scale=16`, `--no-steam-overlay`, `BLOOM=1`, `SSR=1` | 32.9 min | 77,823 | **`58.3 FPS`** (`17.1 ms`) | **`20.9 ms`** | **`27.0 ms`** | **-71.2%** (`2.49M → 717k`) | `13.63 GB` |
| Native 3K (`scale 0.70`) | `pool_scale=16`, `--no-steam-overlay`, `BLOOM=0`, `SSR=0` | 19.5 min | 51,484 | **`58.5 FPS`** (`17.1 ms`) | `24.6 ms` | `30.7 ms` | **-67.4%** (`1.95M → 636k`) | `12.50 GB` |

*Notes:*
- Steady gameplay runs locked at **`58–60 FPS` (`16.5–17.2 ms`)** with VSync on the 120 Hz ProMotion display.
- `p99.9` spikes correspond to one-time chapter transitions (loading ~1,500–2,500 chapter PSOs into Metal 4) and `Cmd+Tab` window switches.

---

## Recommended Configuration & Practical Stability Tips

### 1. Recommended Launcher & `GraphicOptions.JSON` for M5 Pro / Pro / Max (3K Retina)

**Launcher command (`.app` bundle):**
```bash
export WINEDEBUG="-all"
export MESA_SHADER_CACHE_MAX_SIZE="8G"
export MESA_KK_MTL4_FLUSH_EVERY=2500
export MESA_KK_LIB_CACHE_MAX=16384
exec bash /path/to/Detroit-MetalFX/scripts/launch_detroit.sh \
    --backend "kosmickrisp" \
    --opt-all \
    --opt-pool-scale 16 \
    --no-steam-overlay \
    --timeout 0 \
    --exec \
    --label "metal4_native_3k"
```

**Recommended `GraphicOptions.JSON` (60 FPS locked at crisp 3K Retina):**
```json
{
    "GRAPHIC_OPTIONS": {
        "VIDEO_OPTIONS": {
            "FULLSCREEN_RESOLUTION_WIDTH": 3024,
            "FULLSCREEN_RESOLUTION_HEIGHT": 1964,
            "RESOLUTION_SCALING": 0.7,
            "FRAME_RATE_LIMIT": 1,
            "VSYNC": true,
            "HDR": false,
            "CASSHARPEN": true
        },
        "ADVANCED_OPTIONS": {
            "TEXTURE_QUALITY": 3,
            "TEXTURE_FILTERING": 3,
            "SHADOW_QUALITY": 1,
            "MODEL_QUALITY": 1,
            "MOTION_BLUR": 0,
            "VOLUMETRIC_LIGHTING": 0,
            "SCREEN_SPACE_REFLECTION": 1,
            "SUB_SURFACE_SCATTERING": 1,
            "DEPTH_OF_FIELD": 0,
            "AMBIENT_OCCLUSION": 1,
            "BLOOM": 1
        }
    }
}
```

### 2. Other Practical Stability Tips
- **Do not change Resolution / Resolution Scaling mid-chapter** — live render-target + swapchain teardown under Wine + KosmicKrisp frequently triggers a native SEH crash. Edit `GraphicOptions.JSON` or change video settings from the Main Menu only.
- **Always pass `--no-steam-overlay`** (`DISABLE_VK_LAYER_VALVE_steam_overlay_1=1`, `DISABLE_VK_LAYER_VALVE_steam_fossilize_1=1`) — eliminates a major source of Vulkan crashes and stalls.
- **Watch out for stale per-app `RetinaMode="n"` keys** in `user.reg` (`HKCU\Software\Wine\AppDefaults\DetroitBecomeHuman.exe\Mac Driver`) if you switch between MetalFX and native Retina mode.
- **Set `MESA_KK_MTL4_FLUSH_EVERY=2500`** (not `50000`) so newly played chapters actually flush their compiled Metal 4 PSOs into `.mtlarc` archives on disk.
