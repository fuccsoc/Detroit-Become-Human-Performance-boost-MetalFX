#!/usr/bin/env bash
set -u

WRAPPER="${DETROIT_WRAPPER:-$HOME/Applications/Sikarugir/Steam.app}"

echo "=== 1. System & GPU ==="
sw_vers
sysctl -n machdep.cpu.brand_string

echo ""
echo "=== 2. Wrapper Structure ==="
ls -la "$WRAPPER/Contents"
ls -la "$WRAPPER/Contents/SharedSupport" 2>/dev/null || true
ls -la "$WRAPPER/Contents/Frameworks" 2>/dev/null || true
ls -la "$WRAPPER/Contents/MacOS" 2>/dev/null || true

echo ""
echo "=== 3. Wrapper Info.plist (relevant keys) ==="
plutil -p "$WRAPPER/Contents/Info.plist" | head -n 120

echo ""
echo "=== 4. Wine Binaries & Architectures ==="
WINE_ROOT="$WRAPPER/Contents/SharedSupport/wine"
if [ -d "$WINE_ROOT" ]; then
    ls -la "$WINE_ROOT/bin" 2>/dev/null || true
    for bin in "$WINE_ROOT/bin/wine" "$WINE_ROOT/bin/wine64" "$WINE_ROOT/bin/wineserver"; do
        if [ -f "$bin" ]; then
            echo "--- $bin ---"
            file "$bin"
            lipo -info "$bin" 2>&1 || true
        fi
    done
    "$WINE_ROOT/bin/wine" --version 2>&1 || "$WINE_ROOT/bin/wine64" --version 2>&1 || true
else
    echo "No SharedSupport/wine directory; searching SharedSupport..."
    find "$WRAPPER/Contents/SharedSupport" -maxdepth 3
fi

echo ""
echo "=== 5. Vulkan / MoltenVK Libraries Inside Wrapper ==="
find "$WRAPPER/Contents" \( -iname "*molten*" -o -iname "*vulkan*" -o -iname "*kosmic*" \) -maxdepth 7 2>/dev/null | while read -r f; do
    echo "FOUND: $f"
    if [ -f "$f" ] && [[ "$f" == *.dylib || "$f" == *.so ]]; then
        lipo -info "$f" 2>&1 || true
        otool -L "$f" 2>&1 | head -n 15
    fi
done

echo ""
echo "=== 6. Wrapper Logs ==="
ls -la "$WRAPPER/Contents/Logs" 2>/dev/null || true
for log in "$WRAPPER/Contents/Logs"/*; do
    if [ -f "$log" ]; then
        echo "--- Tail of $log ---"
        tail -n 60 "$log"
    fi
done

echo ""
echo "=== 7. Detroit: Become Human Installation ==="
find "$WRAPPER/Contents/drive_c" -iname "DetroitBecomeHuman.exe" 2>/dev/null | while read -r exe; do
    echo "EXE: $exe"
    GAME_DIR="$(dirname "$exe")"
    ls -la "$GAME_DIR" | head -n 40
done

echo ""
echo "=== 8. System Vulkan ICDs via vulkaninfo ==="
echo "--- MoltenVK ---"
VK_DRIVER_FILES=/usr/local/share/vulkan/icd.d/MoltenVK_icd.json /usr/local/bin/vulkaninfo --summary 2>&1 | head -n 60
echo "--- KosmicKrisp ---"
VK_DRIVER_FILES=/usr/local/share/vulkan/icd.d/libkosmickrisp_icd.json /usr/local/bin/vulkaninfo --summary 2>&1 | head -n 60
