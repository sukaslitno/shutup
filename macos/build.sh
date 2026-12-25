#!/usr/bin/env bash
set -euo pipefail

MACOS_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$MACOS_DIR/.." && pwd)"
BUILD_DIR="$MACOS_DIR/build"
APP_BUNDLE="$BUILD_DIR/Shutup.app"
CONTENTS_DIR="$APP_BUNDLE/Contents"
BIN_DIR="$CONTENTS_DIR/MacOS"
RES_DIR="$CONTENTS_DIR/Resources"
ICONSET_DIR="$BUILD_DIR/AppIcon.iconset"
DMG_STAGE="$BUILD_DIR/dmg-stage"
DMG_PATH="$BUILD_DIR/Shutup-macOS-universal.dmg"
ZIP_PATH="$BUILD_DIR/Shutup-macOS-universal.zip"

rm -rf "$APP_BUNDLE" "$ICONSET_DIR" "$DMG_STAGE" "$DMG_PATH" "$ZIP_PATH"
mkdir -p "$BIN_DIR" "$RES_DIR"

SOURCES=(
    "$MACOS_DIR/Sources/main.swift"
    "$MACOS_DIR/Sources/AppDelegate.swift"
    "$MACOS_DIR/Sources/AudioMuteController.swift"
    "$MACOS_DIR/Sources/HotKeyManager.swift"
    "$MACOS_DIR/Sources/LoginItemManager.swift"
    "$MACOS_DIR/Sources/StatusBarController.swift"
)

COMMON_FLAGS=(
    -swift-version 6
    -Osize
    -whole-module-optimization
    -framework AppKit
    -framework CoreAudio
    -framework Carbon
    -framework ServiceManagement
)

echo "Compiling Shutup (arm64)..."
swiftc "${COMMON_FLAGS[@]}" -target arm64-apple-macosx13.0 -o "$BUILD_DIR/Shutup-arm64" "${SOURCES[@]}"

echo "Compiling Shutup (x86_64)..."
swiftc "${COMMON_FLAGS[@]}" -target x86_64-apple-macosx13.0 -o "$BUILD_DIR/Shutup-x86_64" "${SOURCES[@]}"

echo "Creating universal binary..."
lipo -create "$BUILD_DIR/Shutup-arm64" "$BUILD_DIR/Shutup-x86_64" -output "$BIN_DIR/Shutup"
rm -f "$BUILD_DIR/Shutup-arm64" "$BUILD_DIR/Shutup-x86_64"
strip -x "$BIN_DIR/Shutup"

echo "Generating AppIcon.icns..."
LOGO_PNG="$REPO_ROOT/assets/logo.png"
if [[ -f "$LOGO_PNG" ]]; then
    swift "$MACOS_DIR/Scripts/make_icon.swift" "$ICONSET_DIR" "$LOGO_PNG"
else
    swift "$MACOS_DIR/Scripts/make_icon.swift" "$ICONSET_DIR"
fi
iconutil -c icns "$ICONSET_DIR" -o "$RES_DIR/AppIcon.icns"
rm -rf "$ICONSET_DIR"

cp "$MACOS_DIR/Resources/Info.plist" "$CONTENTS_DIR/Info.plist"
cp -R "$MACOS_DIR/Resources/en.lproj" "$RES_DIR/en.lproj"
cp -R "$MACOS_DIR/Resources/ru.lproj" "$RES_DIR/ru.lproj"
printf 'APPL????' > "$CONTENTS_DIR/PkgInfo"

echo "Ad-hoc signing Shutup.app..."
codesign --force --deep --sign - "$APP_BUNDLE"
codesign --verify --deep --strict "$APP_BUNDLE"

echo "Packaging ZIP and DMG..."
ditto -c -k --sequesterRsrc --keepParent "$APP_BUNDLE" "$ZIP_PATH"

mkdir -p "$DMG_STAGE"
ditto "$APP_BUNDLE" "$DMG_STAGE/Shutup.app"
ln -s /Applications "$DMG_STAGE/Applications"
hdiutil create -volname "Shutup" -srcfolder "$DMG_STAGE" -ov -format UDZO "$DMG_PATH" >/dev/null
rm -rf "$DMG_STAGE"

echo "Built macOS artifacts:"
du -sh "$APP_BUNDLE" "$BIN_DIR/Shutup" "$ZIP_PATH" "$DMG_PATH"
lipo -info "$BIN_DIR/Shutup"
