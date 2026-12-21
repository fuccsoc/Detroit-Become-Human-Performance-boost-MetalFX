#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
MESA_DIR="$PROJECT_DIR/backends/mesa"
VENV_BIN="$PROJECT_DIR/.venv_mesa/bin"
STAGE1_PREFIX="$PROJECT_DIR/backends/kosmickrisp-stage1"
OUT_DIR="$PROJECT_DIR/backends/kosmickrisp-universal"
NCPU="$(sysctl -n hw.ncpu 2>/dev/null || echo 8)"

if [[ "${1:-}" == "--apply-patches" ]]; then
    echo "=== Applying KosmicKrisp Detroit patches ==="
    git -C "$MESA_DIR" apply --check "$PROJECT_DIR/patches/kosmickrisp_detroit_all.patch" && \
        git -C "$MESA_DIR" apply "$PROJECT_DIR/patches/kosmickrisp_detroit_all.patch"
fi

export PATH="/opt/homebrew/opt/bison/bin:$VENV_BIN:/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/opt/llvm/bin"
export CC="/usr/bin/clang"
export CXX="/usr/bin/clang++"
export OBJC="/usr/bin/clang"
export OBJCXX="/usr/bin/clang++"

echo "=== Stage 1: Build native arm64 host tools (mesa_clc, vtn_bindgen2, kk_clc) + arm64 KosmicKrisp ==="
export PKG_CONFIG_PATH="/opt/homebrew/opt/libclc/share/pkgconfig:/opt/homebrew/opt/spirv-llvm-translator/lib/pkgconfig:/usr/local/lib/pkgconfig:/opt/homebrew/lib/pkgconfig"
export CMAKE_PREFIX_PATH="/opt/homebrew/opt/llvm:/opt/homebrew/opt/spirv-llvm-translator:/usr/local"

if [[ ! -d "$MESA_DIR/build-arm64" ]]; then
    meson setup "$MESA_DIR/build-arm64" "$MESA_DIR" \
        --prefix="$STAGE1_PREFIX" \
        --buildtype=release \
        -Dplatforms=macos \
        -Dvulkan-drivers=kosmickrisp \
        -Dgallium-drivers= \
        -Dopengl=false \
        -Dglx=disabled \
        -Degl=disabled \
        -Dzstd=disabled \
        -Dinstall-mesa-clc=true \
        -Dinstall-precomp-compiler=true \
        --prefer-static
fi

ninja -C "$MESA_DIR/build-arm64" -j "$NCPU"
ninja -C "$MESA_DIR/build-arm64" install

ls -la "$STAGE1_PREFIX/bin" "$STAGE1_PREFIX/lib"

echo ""
echo "=== Stage 2: Cross-compile x86_64 KosmicKrisp (zero LLVM runtime deps!) ==="
export PATH="/opt/homebrew/opt/bison/bin:$STAGE1_PREFIX/bin:$VENV_BIN:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
unset PKG_CONFIG_PATH CMAKE_PREFIX_PATH

if [[ ! -d "$MESA_DIR/build-x86_64" ]]; then
    meson setup "$MESA_DIR/build-x86_64" "$MESA_DIR" \
        --cross-file="$PROJECT_DIR/scripts/cross-macos-x86_64.ini" \
        --buildtype=release \
        -Dplatforms=macos \
        -Dvulkan-drivers=kosmickrisp \
        -Dgallium-drivers= \
        -Dopengl=false \
        -Dglx=disabled \
        -Degl=disabled \
        -Dzstd=disabled \
        -Dllvm=disabled \
        -Dmesa-clc=system \
        -Dprecomp-compiler=system \
        --prefer-static
fi

ninja -C "$MESA_DIR/build-x86_64" -j "$NCPU" src/kosmickrisp/vulkan/libvulkan_kosmickrisp.dylib

echo ""
echo "=== Stage 3: Package Universal (x86_64 + arm64) libvulkan_kosmickrisp.dylib ==="
mkdir -p "$OUT_DIR"
ARM64_DYLIB="$MESA_DIR/build-arm64/src/kosmickrisp/vulkan/libvulkan_kosmickrisp.dylib"
X86_DYLIB="$MESA_DIR/build-x86_64/src/kosmickrisp/vulkan/libvulkan_kosmickrisp.dylib"
UNI_DYLIB="$OUT_DIR/libvulkan_kosmickrisp.dylib"

lipo -create "$ARM64_DYLIB" "$X86_DYLIB" -output "$UNI_DYLIB"
install_name_tool -id "@rpath/libvulkan_kosmickrisp.dylib" "$UNI_DYLIB"
codesign --force --sign - "$UNI_DYLIB"

cat > "$OUT_DIR/kosmickrisp_universal_icd.json" <<EOF
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "$UNI_DYLIB",
        "api_version": "1.4.0"
    }
}
EOF

echo "=== Verification ==="
lipo -info "$UNI_DYLIB"
otool -L "$UNI_DYLIB"
echo "DONE: $UNI_DYLIB"
