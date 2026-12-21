#!/usr/bin/env bash
set -u

WRAPPER="${DETROIT_WRAPPER:-$HOME/Applications/Sikarugir/Steam.app}"

echo "=== 1. Logs in SharedSupport/Logs ==="
ls -la "$WRAPPER/Contents/SharedSupport/Logs"
for f in "$WRAPPER/Contents/SharedSupport/Logs"/*; do
    if [ -f "$f" ]; then
        echo "--- $f ---"
        tail -n 80 "$f"
    fi
done

echo ""
echo "=== 2. Steam libraryfolders.vdf & DetroitBecomeHuman.exe ==="
find "$WRAPPER/Contents/SharedSupport/prefix/drive_c" -iname "libraryfolders.vdf" -o -iname "DetroitBecomeHuman.exe" 2>/dev/null | while read -r f; do
    echo "FOUND: $f"
    if [[ "$f" == *libraryfolders.vdf ]]; then
        cat "$f"
    else
        ls -la "$(dirname "$f")"
    fi
done

echo ""
echo "=== 3. MoltenVK versions inside Wrapper vs System ==="
for lib in \
    "$WRAPPER/Contents/Frameworks/moltenvkcx/libMoltenVK.dylib" \
    "$WRAPPER/Contents/Frameworks/libMoltenVK.dylib" \
    "/usr/local/lib/libMoltenVK.dylib"; do
    echo "--- $lib ---"
    ls -lh "$lib"
    strings "$lib" | grep -E "MoltenVK version [0-9]|MoltenVK [0-9]\.[0-9]" | head -n 5
done

echo ""
echo "=== 4. winevulkan.so dlopen targets & symbols ==="
WINEVULKAN="$WRAPPER/Contents/SharedSupport/wine/lib/wine/x86_64-unix/winevulkan.so"
strings "$WINEVULKAN" | grep -iE "molten|vulkan|dylib|vkAllocateDescriptorSets" | head -n 40

echo ""
echo "=== 5. Check Steam user data / Detroit save/cache dirs ==="
find "$WRAPPER/Contents/SharedSupport/prefix/drive_c/users" -maxdepth 5 -iname "*Detroit*" -o -iname "*Quantic*" 2>/dev/null
