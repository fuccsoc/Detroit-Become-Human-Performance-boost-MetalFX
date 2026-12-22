#!/usr/bin/env bash
# Generates native macOS .app launcher bundles in dist/ with Game Mode metadata
# (LSApplicationCategoryType=public.app-category.games + GCSupportsGameMode=true).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
DIST_DIR="$PROJECT_DIR/dist"
mkdir -p "$DIST_DIR"

make_app() {
    local APP_NAME="$1"
    local BUNDLE_ID="$2"
    local BACKEND="$3"
    local EXTRA_FLAGS="$4"

    local APP_DIR="$DIST_DIR/${APP_NAME}.app"
    local MACOS_DIR="$APP_DIR/Contents/MacOS"
    local RES_DIR="$APP_DIR/Contents/Resources"

    rm -rf "$APP_DIR"
    mkdir -p "$MACOS_DIR" "$RES_DIR"

    cat > "$APP_DIR/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleExecutable</key>
    <string>${APP_NAME}</string>
    <key>CFBundleIdentifier</key>
    <string>${BUNDLE_ID}</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>${APP_NAME}</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.games</string>
    <key>GCSupportsGameMode</key>
    <true/>
    <key>LSSupportsGameMode</key>
    <true/>
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
EOF

    cat > "$MACOS_DIR/${APP_NAME}" <<EOF
#!/usr/bin/env bash
set -euo pipefail
export PATH="/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
${EXTRA_ENV:-}
exec bash "${PROJECT_DIR}/scripts/launch_detroit.sh" \\
    --backend "${BACKEND}" \\
    --opt-all \\
    --timeout 0 \\
    --exec \\
    ${EXTRA_FLAGS} \\
    --label "gamemode_${BACKEND}"
EOF
    chmod +x "$MACOS_DIR/${APP_NAME}"
    codesign --force --deep --sign - "$APP_DIR" >/dev/null 2>&1 || true
    echo "Created launcher: $APP_DIR"
}

EXTRA_ENV="" make_app "Detroit-Metal4" "com.detroitmac.launcher.metal4" "kosmickrisp" "--no-hud"
EXTRA_ENV="" make_app "Detroit-Metal4-HUD" "com.detroitmac.launcher.metal4hud" "kosmickrisp" ""
EXTRA_ENV="" make_app "Detroit-MoltenVK-Opt" "com.detroitmac.launcher.moltenvk" "detroit-mvk" "--no-hud"
# CrossOver runs with RetinaMode=y (native 3024x1964 layer), so omit --metalfx-retina to avoid double-scaling.
# Setting in-game resolution below native Retina (e.g. 1920x1200 or 1512x982) triggers MetalFX Spatial -> 3024x1964.
EXTRA_ENV="" make_app "Detroit-MoltenVK-MetalFX" "com.detroitmac.launcher.moltenvk.metalfx" "detroit-mvk" "--metalfx 1.0 --no-hud"
EXTRA_ENV="" make_app "Detroit-MoltenVK-MetalFX-HUD" "com.detroitmac.launcher.moltenvk.metalfxhud" "detroit-mvk" "--metalfx 1.0"

echo ""
echo "Double-click any app in $DIST_DIR to launch Detroit: Become Human!"
