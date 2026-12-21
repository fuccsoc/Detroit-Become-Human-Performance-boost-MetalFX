#!/usr/bin/env bash
set -u

WRAPPER="${DETROIT_WRAPPER:-$HOME/Applications/Sikarugir/Steam.app}"
GAME_DIR="$WRAPPER/Contents/SharedSupport/prefix/drive_c/Program Files (x86)/Steam/steamapps/common/Detroit Become Human"
SAVE_DIR="$WRAPPER/Contents/SharedSupport/prefix/drive_c/users/Sikarugir/Saved Games/Quantic Dream/Detroit Become Human"

echo "=== 1. winemac.so Vulkan/MoltenVK loading strings ==="
WINEMAC="$WRAPPER/Contents/SharedSupport/wine/lib/wine/x86_64-unix/winemac.so"
if [ -f "$WINEMAC" ]; then
    lipo -info "$WINEMAC"
    strings "$WINEMAC" | grep -iE "molten|vulkan|dylib|VK_|MVK_" | head -n 40
fi

echo ""
echo "=== 2. Sikarugir launcher env/MoltenVK references ==="
strings "$WRAPPER/Contents/MacOS/Sikarugir" "$WRAPPER/Contents/Frameworks/SikarugirSdk.framework/SikarugirSdk" 2>/dev/null | grep -iE "MOLTEN|VULKAN|DYLD|MVK_|VK_" | sort -u | head -n 50

echo ""
echo "=== 3. Game config & ShaderCache & Save Dir ==="
cat "$GAME_DIR/WindowInfo.JSON" 2>/dev/null || true
echo ""
cat "$GAME_DIR/runtime.ini" 2>/dev/null || true
echo ""
ls -la "$GAME_DIR/ShaderCache" 2>/dev/null || true
ls -la "$SAVE_DIR" 2>/dev/null || true

echo ""
echo "=== 4. Running Wine / Steam processes ==="
ps aux | grep -iE "wine|steam|detroit|sikarugir" | grep -v grep || true
