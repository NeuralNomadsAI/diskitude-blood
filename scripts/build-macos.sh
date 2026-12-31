#!/usr/bin/env bash
# Builds dist/diskitude-blood-macos-arm64 (what the updater downloads) and the app around it, zipped.
# Needs `blood` and Xcode's command line tools, on Apple Silicon.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p dist
out=dist/diskitude-blood-macos-arm64
export MACOSX_DEPLOYMENT_TARGET=15.0
blood --no-color build diskitude.main -o "$out"
strip -x "$out"
codesign --force --sign - "$out"

version=$(sed -n 's/.*version: "\(.*\)".*/\1/p' src/package.blood | head -1)
app=dist/diskitude-blood.app
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
cp "$out" "$app/Contents/MacOS/diskitude-blood"
cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>ai.neuralnomads.diskitude-blood</string>
  <key>CFBundleName</key><string>diskitude-blood</string>
  <key>CFBundleExecutable</key><string>diskitude-blood</string>
  <key>CFBundleIconFile</key><string>AppIcon</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$version</string>
  <key>CFBundleVersion</key><string>$version</string>
  <key>LSMinimumSystemVersion</key><string>15.0</string>
  <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST

set=$(mktemp -d)/AppIcon.iconset
mkdir -p "$set"
for s in 16 32 128 256 512; do
  sips -s format png -z $s $s src/icon.ico --out "$set/icon_${s}x${s}.png" >/dev/null
  sips -s format png -z $((s * 2)) $((s * 2)) src/icon.ico --out "$set/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$set" -o "$app/Contents/Resources/AppIcon.icns"
codesign --force --sign - "$app"
(cd dist && ditto -c -k --keepParent diskitude-blood.app diskitude-blood-macos-arm64.app.zip)
