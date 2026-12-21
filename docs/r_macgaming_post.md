# Title
I built an open-source optimization layer + Apple MetalFX + Metal 4 (KosmicKrisp) toolkit for Detroit: Become Human on Apple Silicon — +73% FPS, 13x better 1% lows, no cutscene blur, 25s boot

---

# Body

If you've ever tried running the Windows Steam version of **Detroit: Become Human** on Apple Silicon (via Sikarugir / CrossOver / Wine), you probably hit at least one of these walls:
- Instant crash on launch (`vkAllocateDescriptorSets`)
- **20+ minute shader compilation** — and it restarts from scratch every time you reboot your Mac
- Brutal stutters (`2 FPS` 1% lows) and **broken blurry/cutout Depth of Field** in cutscenes & dialogues
- Soft 1× stretched resolution under Wine on Retina displays

I spent the past couple of days profiling and fixing all of these on my **base Apple M3 (16 GB RAM, macOS 27.3, Sikarugir / Wine 10)** and released the whole toolkit open-source on GitHub so anyone can play it smoothly on their Mac:

**GitHub:** https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX

---

### Before vs. After (Base Apple M3, 16 GB RAM)

| What changed | Before | After our toolkit | Gain |
|---|---|---|---|
| **Startup in Sikarugir** | Instant crash (`vkAllocateDescriptorSets`) | Boots cleanly in **~25 sec** | Actually playable |
| **Heavy 3D gameplay (Ch. 1, 1280×800)** | `20.9 FPS` avg | **`36.2 FPS`** (MoltenVK + Layer) / **`44.3 FPS`** steady (Metal 4) | **+73% to +112%** |
| **Heaviest 3D shots (`≥3,000` draws)** | `11.5 FPS` | **`28.9 FPS`** | **+151% (2.5×)** |
| **Stutters — 1% Low (`p99`)** | `2.0 FPS` (`489 ms` freezes!) | **`26.4 FPS`** (`37.9 ms`) | **13× smoother** |
| **MetalFX + 0.75–0.85 In-Game Scale** | `46.4 FPS` median (soft 1× `1512×982`) | **`53.5 FPS` median** (crisp Retina MetalFX) | **+15% FPS, 8× fewer hitches, much sharper** |
| **Pure GPU Speed (controlled replay)** | `32.9 FPS` (MoltenVK-Detroit) | **`35.7 FPS`** (Metal 4 KosmicKrisp) | **+8.5% faster** |
| **Boot after macOS Reboot** | **~20 min** (broken `.metallib` cache!) | **`25 sec`** | **~48× faster** |
| **Metal 4 Chapter 1 Load** | `4m 25s` | **`32 sec`** | **8.3× faster** |
| **Cutscene / Dialogue Blur Glitch** | Broken blurry cutout over faces | **Fixed** (1-command reversible script) | Clean cutscenes |

*(Stability check: verified over a continuous **1-hour / 91,362-frame** MetalFX playthrough on a 16 GB M3 — **0 crashes, 0 deadlocks, 6.49 GB peak RAM**, and only `0.52 ms` CPU overhead on Metal 4.)*

---

### What's inside the toolkit (non-destructive — never breaks your Steam wrapper)

1. **Custom Universal (`x86_64 + arm64`) C++ Vulkan Optimization Layer**
   - Batches redundant Vulkan queue submits (**-57% to -72%** fewer driver submits) and pre-scales descriptor pools (**-62% to -78%** less churn) — this is what wipes out the `2 FPS` stutter spikes.
   - Fixes the **broken HDR10 lighting / double-gamma** bug so colors and shadows look right.
2. **Apple MetalFX Spatial Upscaling (`MTLFXSpatialScaler`)**
   - Wine normally outputs a soft 1× logical buffer (`1512×982`) that macOS stretches with basic bilinear filtering.
   - Our proxy runs Apple's hardware **MetalFX Spatial Scaler** straight on MoltenVK's Metal queue to reconstruct crisp Retina output (`1.5×` `2268×1474` default for base M1/M2/M3, or `2×` `3024×1964` for Pro/Max) with tight 2-frame low-latency pacing (zero input lag).
   - **Pro tip:** Keep the game in **Borderless** mode and lower the in-game **Resolution Scale** slider to **`0.75–0.85`** — you'll get **higher FPS than native AND a noticeably sharper picture**.
3. **Reboot-proof `.metallib` Cache Sync (`sync_mvk_cache_registry_id.py`)**
   - Discovered a sneaky bug in `MoltenVK-Detroit v0.03`: it puts `MTLDevice.registryID` into every cached `.metallib` filename. macOS assigns a new `registryID` on **every reboot**, which silently invalidates all 28,000+ precompiled shaders and forces a 20-minute recompile!
   - Our launcher auto-renames the cache to your current GPU `registryID` in `<0.5s` before starting the game.
4. **One-command Cutscene Blur Fix (`patch_detroit_dof.py`)**
   - Safely patches the mandatory Depth-of-Field bug that causes blurry cutouts in dialogues/cutscenes under MoltenVK, automatically creates backups, and supports `--revert` anytime.
5. **Universal Mesa KosmicKrisp (Native Metal 4) + 4 Upstreamable Mesa Patches**
   - Stock Vulkan SDK ships KosmicKrisp as `arm64`-only (can't load in `x86_64` Wine/Rosetta 2). Included a cross-build script that produces a self-contained Universal binary with **zero Homebrew/LLVM runtime dependencies**, plus **4 Mesa fixes** (missing `disk_cache`, LRU `MTLLibrary` cache + thread-safe Metal 4 `MTL4Archive`, concurrent shader compilation, and Metal WSI HDR10 fix).
   - Also includes a tiny 320-byte `QDCH` cache seeder so KosmicKrisp skips the 1-hour cold precompile wall and compiles shaders per-chapter on demand.
6. **Double-clickable macOS `.app` launchers** (`Detroit-MoltenVK-MetalFX.app`, `Detroit-MoltenVK-Opt.app`, `Detroit-Metal4.app`, plus `-HUD` variants).

---

### Quick Setup (1-Minute Prebuilt Release — No Xcode / Mesa Build Needed!)
You don't have to compile anything yourself — grab the prebuilt Universal (`x86_64 + arm64`) binaries (`detroit-macos-universal-v1.0.0.tar.gz`, ~7 MB, zero Homebrew/LLVM runtime deps) straight from **GitHub Releases**:
- **Repository & Guide:** https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX
- **Prebuilt Universal Binaries (`v1.0.0`):** https://github.com/RisenSamurai/Detroit-Become-Human-Performance-boost-MetalFX/releases/tag/v1.0.0

Happy to answer any questions or help if you test it on M1/M2/M4 or Pro/Max chips — curious to see what FPS you get with `DETROIT_METALFX_OUT_SCALE=2.0` on a Max GPU!
