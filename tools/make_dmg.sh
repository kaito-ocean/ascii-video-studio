#!/bin/bash
# Packs the app into a disk image with an Applications shortcut, the usual
# way Mac apps are handed out: open the .dmg, drag the app onto Applications.
set -euo pipefail

APP_NAME="ASCII Video Studio"
BUILD="build"
STAGE="$BUILD/dmg-stage"
DMG="$BUILD/ASCII-Video-Studio.dmg"

[ -d "$BUILD/$APP_NAME.app" ] || { echo "Run 'make app' first."; exit 1; }

if [ -d "$STAGE" ]; then rm -rf "$STAGE"; fi
mkdir -p "$STAGE"
cp -R "$BUILD/$APP_NAME.app" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
rm -f "$DMG"
hdiutil create -volname "$APP_NAME" -srcfolder "$STAGE" -ov -format UDZO "$DMG" >/dev/null
rm -rf "$STAGE"
echo "==> Done: $DMG ($(du -sh "$DMG" | cut -f1))"
