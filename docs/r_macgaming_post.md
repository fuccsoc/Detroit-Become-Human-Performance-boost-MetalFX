# Running Detroit: Become Human on Apple Silicon via Native Metal 4 (Universal KosmicKrisp + Custom C++ Vulkan Optimization Layer)

I spent the weekend debugging, profiling, and optimizing the Windows Steam version of **Detroit: Become Human** on my **Apple M3 (16 GB, macOS 27.3)** inside **Sikarugir (x86_64 Wine / Rosetta 2)** — and ended up building both a **C++ Vulkan Optimization Layer** and a **patched Universal (`x86_64 + arm64`) Mesa KosmicKrisp (Vulkan 1.4 / Metal 4)** driver with **4 upstreamable Mesa fixes**.

### Why it crashes out of the box in Sikarugir
Sikarugir's `Info.plist` sets `MOLTENVKCX=1`, which loads an old `MoltenVK 1.2.10` without Metal Argument Buffers → instant `vkAllocateDescriptorSets` assertion crash in `winevulkan`. Stock MoltenVK 1.4.2 fixes that, but fails on unbound vertex attributes (`in_vfMsBindPosePosition`) and crashes on memory-free/resize races.

### What we built
1. **Universal (`x86_64 + arm64`) C++ Vulkan Optimization Layer (`detroit_vk_proxy.cpp`):**
   - Safe deferred `vkQueueSubmit` coalescing (**-57% to -72% real driver submits**, zero deadlocks).
   - `4×` `VkDescriptorPool` pre-scaling (**-62% to -78% pool churn**).
   - Cached `vkGetPipelineCacheData(..., pData=NULL)` polls (**99.6%+ hit rate**).
   - `VK_KHR_portability_enumeration` injection so Wine can route through the Khronos Vulkan Loader (`libvulkan.1.dylib`) to **KosmicKrisp** (and Vulkan layers like GFXReconstruct).
   - HDR10 surface-format sanitizer fixing Detroit's `B8G8R8A8_SRGB + HDR10_ST2084` double-gamma lighting bug.
   - **Apple MetalFX Spatial Scaler (`MTLFXSpatialScaler` via `VK_EXT_metal_objects`):** Intercepts swapchain creation to render into offscreen `VkImage` slots, runs hardware `MTLFXSpatialScaler` (`Perceptual` mode) directly on MoltenVK's `MTLCommandQueue` into a Private Retina texture (`1.5×` `2268×1474` default for M3, `2.0×` `3024×1964` optional via `DETROIT_METALFX_OUT_SCALE=2.0`), and presents via MoltenVK's real Retina `VkSwapchainKHR` with tight 2-frame low-latency pacing (zero input lag; lowering in-game Resolution Scale to `0.75–0.85` in Borderless mode gives sharper Retina output than native 1× while keeping smooth FPS).
   - **Reversible Cutscene DoF Blur Fix (`scripts/patch_detroit_dof.py`):** One-command `--apply` / `--revert` script with automatic backups for the known MoltenVK cutscene/dialogue Depth-of-Field blur artifact.
   - **Reboot-proof `.metallib` cache sync (`scripts/sync_mvk_cache_registry_id.py`):** `MoltenVK-Detroit v0.03` embeds `MTLDevice.registryID` into every `.metallib` filename — which changes on every macOS reboot and otherwise invalidates all 28,580+ cached shaders into a 20-minute recompile. Our launcher automatically renames them to the current `registryID` in `<0.5s`.
2. **Universal (`x86_64 + arm64`) Mesa KosmicKrisp (Metal 4) with ZERO Homebrew/LLVM runtime dependencies:**
   - The Vulkan SDK only ships `arm64` KosmicKrisp, which can't load inside `x86_64` Wine under Rosetta 2. A two-stage Meson cross-compile (`arm64` host tools → `x86_64` driver with `-Dllvm=disabled`) produces a self-contained Universal binary linked only against Apple system frameworks.
   - **4 Mesa fixes we discovered while profiling Detroit:**
     1. **Missing `disk_cache_create()`** in `kk_physical_device.c` (KosmicKrisp frees `pdev->vk.disk_cache` but never creates it!) → **99.7% hit rate**, **832× faster `NIR → MSL`** (`58,110 ms → 22.7 ms`).
     2. **Bounded LRU `MTLLibrary` cache + `pthread_rwlock_t`-protected Metal 4 `MTL4Archive` (`MTL4PipelineDataSetSerializer`)** → warm loads hit **>1,300 pipelines/sec (`1.47 ms/pso`)**; Chapter 1 load dropped **4m 25s → 32s (8.3× faster)**. (Found and fixed a macOS Metal 4 concurrency crash where flushing `MTL4PipelineDataSetSerializer` concurrently with `MTL4Compiler` segfaults inside `_MTLBinaryArchive newArchiverIdWithBinaryKey:`!)
     3. **`MTLDevice.shouldMaximizeConcurrentCompilation = YES`** (missing in upstream KosmicKrisp) → **4.63× faster** cold heavy PBR shader compilation (`52.9 pipes/sec`).
     4. **Metal WSI HDR10/EDR bug** (`wsi_common_metal.c` + `wsi_common_metal_layer.m`): Mesa advertised `(B8G8R8A8_SRGB, HDR10_ST2084)` first and gated `wantsExtendedDynamicRangeContent` on `vk_format_is_float(format)`, causing double-gamma + broken lighting when HDR was enabled.
3. **320-byte `QDCH` Pipeline Cache Seeder:** skips the 1-hour 99,453-pipeline cold startup precompile wall on KosmicKrisp and compiles only the shaders used in each chapter on demand.
4. **Native macOS Game Mode `.app` launcher** (`Detroit-Metal4.app`) with `GCSupportsGameMode=true`.

---

### Real Benchmarks — Apple M3 (16 GB), macOS 27.3

**Live Chapter 1 ("The Hostage") — Heavy 3D (`draws ≥ 2000`, uncapped):**

| Backend | Res | Heavy 3D Raw | Heavy 3D Steady (`<150ms`) | Median (`p50`) | `p95` | `p99` (`1% Low`) | Ultra 3D (`≥3000` draws) | Warnings |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| MoltenVK-Detroit v0.03 Baseline | 1280×800 | `20.90 FPS` | `43.13 FPS` | `50.27` (`19.9 ms`) | `45.5 ms` | `489.5 ms` (`2.04`) | `11.52 FPS` | `2,625+` |
| MoltenVK-Detroit + Track A | 1280×800 | **`36.18 FPS`** (+73%) | `43.91 FPS` | `45.88` (`21.8 ms`) | `32.4 ms` | **`37.9 ms`** (`26.40`) | `28.90 FPS` | `2,625+` |
| **KosmicKrisp Metal 4 + Track A** | 1280×800 | `4.19`* | **`44.27 FPS`** | **`46.37`** (`21.6 ms`) | **`30.9 ms`** | `41.2 ms` (`24.27`) | `39.54` med | **`0`** |
| **KosmicKrisp Metal 4 + Track A + HDR fix** | 1920×1200 | `25.96 FPS` | `36.31 FPS` | `38.08` (`26.3 ms`) | `37.7 ms` | `56.3 ms` (`17.75`) | **`30.77 FPS`** | **`0`** |

*\*1st cold load includes the one-time 4m 25s Chapter 1 shader compile; 99.6% of heavy 3D frames ran hitch-free at `44.27 FPS` steady. Metal HUD on Metal 4 showed `GPU: 21.34 ms` vs `Frame Interval: 21.86 ms` — **97.6% GPU-bound, only 0.52 ms CPU overhead** across Rosetta 2 + Wine + KosmicKrisp + our Vulkan layer!*

**Controlled Native `arm64` `.gfxr` Replay (200 loops, 1512×982):**
- Stock MoltenVK 1.4.2: **Failed**
- MoltenVK-Detroit v0.03: **`32.90 FPS`** (`30.40 ms`)
- **KosmicKrisp (Metal 4):** **`35.70 FPS`** (`28.01 ms`, **+8.5% faster**, pixel-identical)

All source code, Meson cross-build scripts, upstream Mesa patches, MetalFX proxy, reversible DoF/cache utilities, and reproducible benchmark harnesses are open-source on GitHub:

**https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX**

*(Verified across a continuous 1-hour / 91,362-frame MetalFX 1.5× Retina + DoF-fix playthrough on Apple M3 16 GB with 0 crashes, 0 deadlocks, and 6.49 GB peak Unified Memory.)*
