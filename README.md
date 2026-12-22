# Detroit: Become Human on Apple Silicon — Vulkan Optimization Layer, MetalFX & Universal KosmicKrisp (Metal 4)

> **CrossOver / CrossOver Preview + Apple M5 Pro (macOS 26.7.4) support:**  
> Also supports **CrossOver / CrossOver Preview** out of the box (zero modifications to `CrossOver.app`), **swapchain submit-batch flush safety**, **`--opt-noop-pcache-save`** (eliminates multi-GB KosmicKrisp `vkGetPipelineCacheData` save stalls), experimental **KosmicKrisp MetalFX Spatial** (`VK_EXT_external_memory_metal` + direct async `CAMetalLayer` presentation), a **live precompile dashboard** (`scripts/watch_precompile.py`), and **Apple M5 Pro benchmarks & configuration notes**.  
> **Full CrossOver + M5 Pro guide & results:** see **[`docs/CROSSOVER_M5_PRO_NOTES.md`](docs/CROSSOVER_M5_PRO_NOTES.md)**.

A non-destructive, open-source optimization toolkit, C++ Vulkan optimization/telemetry layer with **Apple MetalFX Spatial** upscaling, cutscene DoF blur & reboot-cache fixes, and a patched **Universal (`x86_64 + arm64`) Mesa KosmicKrisp (Vulkan 1.4 / Metal 4)** build pipeline for running the Windows (Steam) version of **Detroit: Become Human** on macOS Apple Silicon (via Sikarugir / CrossOver / Wine under Rosetta 2).

> **Repository:** https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX  
> Tested on **Apple M3 (16 GB Unified Memory), macOS 27.3, Vulkan SDK 1.4.370, Sikarugir (`wine-10.0` x86_64)** — verified stable across a continuous **1-hour / 91,362-frame** MetalFX playthrough (`0` crashes, `0` deadlocks, `6.49 GB` peak Unified Memory).

---

## Highlights

- **Fixes the out-of-the-box `vkAllocateDescriptorSets` crash** in Sikarugir without modifying `Steam.app` (`Info.plist` sets `MOLTENVKCX=1`, loading MoltenVK 1.2.10 without Metal Argument Buffers).
- **Track A — Universal C++ Vulkan Optimization Layer (`src/vk_proxy/detroit_vk_proxy.cpp`):**
  - Safe deferred `vkQueueSubmit` coalescing (**-57% to -72% real driver submits**, zero deadlocks).
  - Automatic `VkDescriptorPool` pre-scaling (`4×`) — cuts pool churn by **-62% to -78%**.
  - Cached `vkGetPipelineCacheData(..., pData=NULL)` size queries (**99.6%+ hit rate**).
  - Integer-attachment blend sanitization (`VK_FORMAT_R32_UINT`).
  - Swapchain HDR10 surface-format sanitizer (`DETROIT_OPT_FIX_HDR_FORMATS=1`) — fixes Detroit's `B8G8R8A8_SRGB + HDR10_ST2084` double-gamma lighting bug on KosmicKrisp and ensures perceptual sRGB for MetalFX.
  - **Apple MetalFX Spatial Scaler (`src/vk_proxy/detroit_metalfx.mm`, `--metalfx 1.0 --metalfx-retina`):** Uses `VK_EXT_metal_objects` to run hardware `MTLFXSpatialScaler` (`Perceptual` mode) directly on MoltenVK's `MTLCommandQueue` from offscreen `VkImage` slots into a Private upscaled `VkImage`, then presents through MoltenVK's real Retina `VkSwapchainKHR` with tight 2-frame low-latency pacing (`1.5×` Retina `2268×1474` default on Apple M3, `DETROIT_METALFX_OUT_SCALE=2.0` for `3024×1964` on M3 Pro/Max; pair with `0.75–0.85` in-game Resolution Scale in Borderless mode for both higher FPS and sharper Retina output).
  - Built-in low-overhead frame-time, draw-call, pipeline, and Apple Silicon `task_vm_info.phys_footprint` telemetry (`summary.json`, `frametimes.csv`, `memory.csv`).
- **Track B1 — Universal (`x86_64 + arm64`) Mesa KosmicKrisp (Metal 4) with zero non-system runtime dependencies** (`scripts/build_kosmickrisp_universal.sh`):
  - Stock Vulkan SDK ships `libvulkan_kosmickrisp.dylib` as `arm64`-only, making it unusable under `x86_64` Wine/Rosetta 2. Our two-stage cross-compile produces a Universal (`x86_64 + arm64`) dylib linked **only** against Apple system frameworks (`Metal`, `Foundation`, `QuartzCore`, `CoreFoundation`, `libz`, `libc++`).
  - Includes **4 surgical, upstreamable Mesa patches** (`patches/`):
    1. **Enable Mesa `disk_cache_create()`** in `kk_physical_device.c` (upstream forgot to create `pdev->vk.disk_cache` despite freeing it!) → **99.7% hit rate**, **832× faster `NIR → MSL`** on warm loads.
    2. **Bounded LRU `MTLLibrary` deduplication cache + `pthread_rwlock_t`-protected Metal 4 `MTL4Archive` (`MTL4PipelineDataSetSerializer`)** in `mtl_compiler.m` → **>1,300 pipelines/sec** on warm loads (`1.47 ms/pso`), Chapter 1 load reduced from **4m 25s → 32s (8.3× faster)**.
    3. **Enable `MTLDevice.shouldMaximizeConcurrentCompilation = YES`** in `mtl_compiler.m` → **4.63× faster** cold heavy PBR shader compilation (`52.9 pipes/sec`, matching MoltenVK-Detroit).
    4. **Fix Metal WSI HDR10 / EDR handling** (`wsi_common_metal.c` + `wsi_common_metal_layer.m`) — stops pairing 8-bit sRGB formats with `HDR10_ST2084`/`HDR10_HLG` and enables `wantsExtendedDynamicRangeContent` for 10-bit PQ/HLG formats.
- **Reboot-proof `.metallib` cache sync (`scripts/sync_mvk_cache_registry_id.py`):** `MoltenVK-Detroit v0.03` embeds `MTLDevice.registryID` into `.metallib` cache filenames, which changes on every macOS reboot and otherwise invalidates all 28,580+ cached shaders (triggering a 20-minute recompile). `launch_detroit.sh` automatically renames cached `.metallib` files to the current `registryID` in <0.5s before launch.
- **320-byte `QDCH` Pipeline Cache Seeder (`scripts/seed_kk_pipeline_cache.py`):** skips Detroit's 1-hour 99,453-pipeline cold startup precompilation wall on KosmicKrisp and compiles only the shaders needed per chapter on demand (cached persistently across all 3 cache layers).
- **Native macOS Game Mode `.app` launchers (`scripts/create_gamemode_app.sh`):** generates double-clickable `Detroit-Metal4.app` and `Detroit-MoltenVK-Opt.app` bundles with `LSApplicationCategoryType=public.app-category.games` and `GCSupportsGameMode=true` so macOS activates **Game Mode: On**.

---

## Architecture

```text
DetroitBecomeHuman.exe (x86_64 Wine / Rosetta 2)
  │  dlopen("libMoltenVK.dylib") via DYLD_FALLBACK_LIBRARY_PATH
  ▼
build/proxy/libMoltenVK.dylib  (Universal x86_64+arm64 C++ Layer — Track A)
  │  • Deferred submit coalescing (-57%..-72% submits)
  │  • 4x DescriptorPool pre-scaling & blend sanitization
  │  • vkGetPipelineCacheData size-poll cache & HDR10 surface-format fix
  │  • VK_KHR_portability_enumeration injection (DETROIT_INJECT_PORTABILITY_ENUM=1)
  │  • Per-frame telemetry + phys_footprint sampler
  ▼
  ├─► [detroit-mvk]  MoltenVK-Detroit v0.03 (Metal 3 + .metallib disk cache)
  └─► [kosmickrisp]  /usr/local/lib/libvulkan.1.dylib (Khronos Loader)
                        └─► backends/kosmickrisp-universal/libvulkan_kosmickrisp.dylib
                              (Universal x86_64+arm64 Mesa 27 / Vulkan 1.4 / Metal 4)
                              • Mesa disk_cache (NIR->MSL)
                              • Bounded LRU MTLLibrary cache
                              • Multi-shard Metal 4 MTL4Archive (rwlock-safe)
                              • shouldMaximizeConcurrentCompilation=YES
```

---

## Benchmarks (Apple M3, 16 GB, macOS 27.3)

### 1. Live Chapter 1 ("The Hostage") Gameplay — Heavy 3D Frames (`draws ≥ 2000`, uncapped)

| Configuration | Res | Heavy 3D Raw Avg | Heavy 3D Steady (`<150ms`) | Median (`p50`) | `p95` | `p99` (`1% Low`) | Ultra 3D (`≥3000` draws) | Real Submits Saved | Desc Pools | Warnings |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **MoltenVK-Detroit v0.03 Baseline** | 1280×800 | `20.90 FPS` | `43.13 FPS` | `50.27` (`19.9 ms`) | `45.5 ms` | `489.5 ms` (`2.04`) | `11.52 FPS` | `0%` (`283k`) | `65` | `2,625+` |
| **MoltenVK-Detroit + Track A** | 1280×800 | **`36.18 FPS`** (+73.1%) | `43.91 FPS` | `45.88` (`21.8 ms`) | `32.4 ms` | **`37.9 ms`** (`26.40`) | `28.90 FPS` | **-68.9%** (`101k`) | `25` | `2,625+` |
| **KosmicKrisp Metal 4 + Track A (cold 1st load)** | 1280×800 | `4.19`* | **`44.27 FPS`** | **`46.37`** (`21.6 ms`) | **`30.9 ms`** | `41.2 ms` (`24.27`) | `39.54` med | **-56.7%** (`95k`) | **`14`** | **`0`** |
| **KosmicKrisp Metal 4 + Track A (warm)** | 1920×1200 | `24.88 FPS` | `39.46 FPS` | `42.33` (`23.6 ms`) | `35.7 ms` | `46.6 ms` (`21.48`) | `29.57 FPS` | **-72.2%** (`148k`) | **`15`** | **`0`** |
| **KosmicKrisp Metal 4 + Track A + HDR fix** | 1920×1200 | `25.96 FPS` | `36.31 FPS` | `38.08` (`26.3 ms`) | `37.7 ms` | `56.3 ms` (`17.75`) | **`30.77 FPS`** | **-64.2%** (`58k`) | **`14`** | **`0`** |

*\*Cold 1st load includes the one-time 4m 25s Chapter 1 shader compile frame; 99.6% (1,314 / 1,319) of heavy 3D frames ran hitch-free at `44.27 FPS` steady. Metal HUD on Metal 4 measured `GPU: 21.34 ms` vs `Frame Interval: 21.86 ms` (**97.6% GPU-bound, only 0.52 ms CPU overhead**).*

### 2. Controlled Native `arm64` `.gfxr` Replay (200-loop, 1512×982, 2,132 Gfx + 41 Compute Pipelines)

| Driver | Status | 200-Loop Time | Frame Time | FPS | Delta |
|---|---|---:|---:|---:|---:|
| Stock MoltenVK 1.4.2 | Failed (`in_vfMsBindPosePosition(12)` missing) | — | — | — | — |
| MoltenVK-Detroit v0.03 | Pass | `6.140 s` | `30.40 ms` | `32.90 FPS` | Baseline |
| **KosmicKrisp 1.4.370 (Metal 4)** | **Pass (pixel-identical)** | **`5.658 s`** | **`28.01 ms`** | **`35.70 FPS`** | **+8.5%** |

### 3. KosmicKrisp Shader Compilation Optimization Progression (60s Live Wine Window)

| Build Iteration | Gfx Pipelines (60s) | Compute Pipelines CPU | Key Change |
|---|---:|---:|---|
| Stock Universal KosmicKrisp | `494` (`9.35 /s`) | `3,271.0 ms` | Unpatched Mesa 27 |
| v1: `+MTLLibrary LRU` | `980` (`18.35 /s`) | `119.5 ms` (**27×**) | Bounded 128-bit hashed MSL LRU |
| v2: `+Mesa disk_cache + MTL4Archive` (warm) | `1,069` | **`25.5 ms`** (**128×**) | `NIR→MSL`: **187×–832× faster** (`99.7%` hit); `MTL4 PSO`: **12× faster** |
| v4: `+pthread_rwlock_t` | `1,467` | `131.8 ms` | Fixed concurrent `MTL4PipelineDataSetSerializer` SIGSEGV in `_MTLBinaryArchive` |
| **v5: `+shouldMaximizeConcurrentCompilation`** | **`1,813`** (**3.67×**) | `127.8 ms` | Heavy PBR cold compile **4.63× faster** (`52.9 pipes/sec`) |

**Chapter 1 Warm Load Progression (4,500+ pipelines):**
- Cold 1st load: **4m 25s** → Warm #1: **68s** → Warm #2: **32s** (**8.3× faster**; first 2,500 cached Metal 4 PSOs load in **1.89s**, >1,300 pipes/sec; `VkPipelineCache.bin` 745 MB loads in **398 ms** vs **22,205 ms** on MoltenVK).

---

## Quick Start

### Prerequisites
- Apple Silicon Mac with **macOS 26+ / 27+** (for Metal 4 KosmicKrisp; MoltenVK-Detroit works on older macOS too).
- **Xcode** (with Command Line Tools) and **Vulkan SDK 1.4.x** installed in `/usr/local`.
- **Sikarugir** wrapper (`~/Applications/Sikarugir/Steam.app`) with *Detroit: Become Human* installed via Steam (or override via `DETROIT_WRAPPER=/path/to/Steam.app`).

### Option 0 — 1-Minute Prebuilt Setup (Recommended — No Xcode / LLVM / Mesa Build Required!)
Download `detroit-macos-universal-v1.0.0.tar.gz` from **[GitHub Releases](https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX/releases/tag/v1.0.0)**, extract it into this repository root, and clear macOS Gatekeeper quarantine on the prebuilt Universal (`x86_64 + arm64`) `.dylib` files:
```bash
git clone https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX.git
cd Detroit-Become-Human-Performance-boost-MetalFX
tar -xzf ~/Downloads/detroit-macos-universal-v1.0.0.tar.gz
xattr -dr com.apple.quarantine build/proxy/libMoltenVK.dylib backends/kosmickrisp-universal/libvulkan_kosmickrisp.dylib
```
- This gives you **both** the Universal C++ Vulkan Optimization Layer + Apple MetalFX proxy (`build/proxy/libMoltenVK.dylib`) and the patched Universal **Mesa KosmicKrisp (Metal 4)** driver (`backends/kosmickrisp-universal/libvulkan_kosmickrisp.dylib`, zero Homebrew/LLVM runtime deps).
- To use the **MoltenVK-Detroit + MetalFX** path, also download `Detroit-MoltenVK-unofficial-0.03.zip` from [DiAvisoo/MoltenVK-Detroit Releases](https://github.com/DiAvisoo/MoltenVK-Detroit/releases/tag/Release003) and extract it into `backends/moltenvk-detroit/`.
- Then jump straight to **Step 3** (DoF blur fix) and **Step 4** (Launch)!

---

### Building from Source (Optional)

### 1. Build the Universal C++ Vulkan Optimization Layer (Track A)
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
lipo -info build/proxy/libMoltenVK.dylib  # x86_64 arm64
```

### 2. Build Universal (`x86_64 + arm64`) Patched KosmicKrisp (Metal 4)
Install build-only host tools (`llvm`, `libclc`, `spirv-llvm-translator`, `bison`) via Homebrew (none are needed at runtime), set up a Python ≥ 3.10 venv with `meson`, `mako`, `pyyaml`, `packaging`, clone Mesa, apply our patches, and build:
```bash
brew install llvm libclc spirv-llvm-translator bison
python3.12 -m venv .venv_mesa
.venv_mesa/bin/pip install meson ninja mako pyyaml packaging

git clone --depth 1 https://gitlab.freedesktop.org/mesa/mesa.git backends/mesa
bash scripts/build_kosmickrisp_universal.sh --apply-patches
```
This outputs a self-contained Universal binary at `backends/kosmickrisp-universal/libvulkan_kosmickrisp.dylib` with zero Homebrew/LLVM runtime dependencies.

### 3. Fix Cutscene Depth-of-Field Blur Artifact (Recommended for MoltenVK)
Detroit's mandatory Depth-of-Field shader causes a known cutscene/dialogue blur shape artifact under MoltenVK (`DEPTH_OF_FIELD: 0` in settings only lowers it to "Low"). Run our reversible patcher (automatically creates `.backup-before-blur-patch` backups):
```bash
python3 scripts/patch_detroit_dof.py --check
python3 scripts/patch_detroit_dof.py --apply   # 1-byte DoF bypass + DEPTH_OF_FIELD=0
python3 scripts/patch_detroit_dof.py --revert  # restore original executable & config anytime
```

### 4. Launch (CLI or macOS `.app` launchers)

**Option A — Double-clickable macOS `.app` launchers (recommended):**
```bash
bash scripts/create_gamemode_app.sh
open dist/Detroit-MoltenVK-MetalFX.app     # MoltenVK-Detroit + Track A + MetalFX Spatial 1.5x Retina (2268x1474)
open dist/Detroit-MoltenVK-MetalFX-HUD.app # Same, with Apple Metal Performance HUD
open dist/Detroit-MoltenVK-Opt.app         # MoltenVK-Detroit + Track A (fast boot, zero shader stutter)
open dist/Detroit-Metal4.app               # Universal KosmicKrisp Metal 4 + Track A
```

**Option B — CLI launcher (supports A/B benchmarking):**
```bash
# MoltenVK-Detroit v0.03 + Track A + Apple MetalFX Spatial 1.5x Retina (1512x982 -> 2268x1474)
bash scripts/launch_detroit.sh --backend detroit-mvk --opt-all --metalfx 1.0 --metalfx-retina --timeout 0

# Optional 2x full Retina on M3 Pro/Max (1512x982 -> 3024x1964)
DETROIT_METALFX_OUT_SCALE=2.0 bash scripts/launch_detroit.sh --backend detroit-mvk --opt-all --metalfx 1.0 --metalfx-retina --timeout 0

# Universal KosmicKrisp (Metal 4) + Track A + auto 320B QDCH seed + HDR lighting fix
bash scripts/launch_detroit.sh --backend kosmickrisp --opt-all --timeout 0

# MoltenVK-Detroit v0.03 + Track A (native)
bash scripts/launch_detroit.sh --backend detroit-mvk --opt-all --timeout 0
```
`launch_detroit.sh` automatically swaps `ShaderCache/VkPipelineCache.bin` per backend (`mvk ↔ kk`) so MoltenVK and KosmicKrisp caches never overwrite each other.

---

## Included Patches (`patches/`)

| Patch | Target | Summary |
|---|---|---|
| `01_kosmickrisp_mtl4_archive_diskcache_lru.patch` | `src/kosmickrisp/` | Wires up `disk_cache_create()`, adds bounded LRU `MTLLibrary` deduplication, adds `pthread_rwlock_t`-protected multi-shard Metal 4 `MTL4Archive` (`MTL4PipelineDataSetSerializer`), and enables `shouldMaximizeConcurrentCompilation = YES`. |
| `02_wsi_metal_hdr10_edr_fix.patch` | `src/vulkan/wsi/` | Prevents advertising `HDR10_ST2084`/`HDR10_HLG`/EDR colorspaces on 8-bit SDR formats (`B8G8R8A8_SRGB`/`UNORM`), and enables `wantsExtendedDynamicRangeContent` on 10-bit PQ/HLG formats (`A2B10G10R10_UNORM`, `A2R10G10B10_UNORM`). |
| `kosmickrisp_detroit_all.patch` | Combined | Both patches combined for one-command application (`--apply-patches`). |

---

## Known Quirks & Troubleshooting

- **Returning to Main Menu from a Chapter at mismatched resolution:** If `GraphicOptions.JSON` fullscreen resolution exceeds the macOS logical display resolution (e.g., `1920×1200` on a `1512×982` Retina screen), returning from gameplay to the Main Menu can show a black rectangle over the right side of the menu. Gameplay itself is unaffected; matching in-game resolution to your logical display (`1512×982` or `1280×800`) avoids this.
- **First load of each new chapter on KosmicKrisp:** With the 320-byte `QDCH` seed, the 1-hour startup wall is skipped, and each chapter compiles its own shaders once on first entry (~2–4 min for Chapter 1). Subsequent loads of that chapter use all 3 cache layers (`VkPipelineCache.bin` + Mesa `disk_cache` + `MTL4Archive`) and drop to ~30 seconds.
- **Keep `ShaderCache/` backups safe:** `launch_detroit.sh` never deletes your MoltenVK cache (`VkPipelineCache.mvk.bin`).

---

## Credits

- **Mesa / KosmicKrisp** (LunarG & Google) — Vulkan 1.4 Metal 4 driver.
- **MoltenVK** (The Brenwill Workshop / Khronos Group) and **DiAvisoo/MoltenVK-Detroit** — Detroit-specific MoltenVK patches & `.metallib` disk cache inspiration.
- **Sikarugir (`gcenx`)** & **Wine** — macOS Wine wrapper infrastructure.

## ☕ Support the Project

I build software primarily to solve my own problems and share it freely with anyone who might find it useful.

If this project saved you time, money, or simply made your day a little better, consider contributing towards my AI subscriptions and development expenses:

- **USDC (Polygon / PoL):** `0xb83C3fd5Bd1EFA26BD55918A62061056A6311dB9`
- **USDT (Tron / TRC-20):** `THfd1RnKDYW5p35uhXDui7SSqKpxjtbZVL`
- **ZEC (Zcash):** `t1XHYbfc2QX2XkRnFxPk6pedkPDdh6hTn6N`
- **BCH (Bitcoin Cash):** `qpa8cg3elkv6gaugw72xe7mncsup3fkr9q78jqvatw`

Donations are entirely optional. No features are locked behind a paywall, and no donation is required to use the software.

Contributions, bug reports, feedback, and GitHub stars are equally appreciated.

Enjoy the software. Make it your own. Share it with others.

## License

MIT License — see [LICENSE](LICENSE).
