#!/bin/bash
# Builds "build/ASCII Video Studio.app": a self-contained macOS application.
#
#   ASCII Video Studio.app/Contents/
#     Info.plist              app name, version, icon, camera permission text
#     MacOS/ascii-video-studio  the program
#     Resources/AppIcon.icns  icon
#     Resources/assets/       fonts (+ licenses)
#     Frameworks/*.dylib      FFmpeg and everything it depends on
#
# Homebrew libraries refer to each other by absolute paths (/opt/homebrew/...),
# which do not exist on other Macs. Each one is copied into Frameworks/ and its
# references are rewritten to @rpath/<name>, where @rpath = Contents/Frameworks.
set -euo pipefail

APP_NAME="ASCII Video Studio"
EXE="ascii-video-studio"
VERSION="1.0.0"
BUNDLE_ID="local.ascii-video-studio"
BUILD="build"
APP="$BUILD/$APP_NAME.app"
CONTENTS="$APP/Contents"
FW="$CONTENTS/Frameworks"

[ -x "$BUILD/$EXE" ] || { echo "Run 'make' first."; exit 1; }

echo "==> Creating bundle"
if [ -d "$APP" ]; then rm -rf "$APP"; fi
mkdir -p "$CONTENTS/MacOS" "$CONTENTS/Resources" "$FW"
cp "$BUILD/$EXE" "$CONTENTS/MacOS/$EXE"
mkdir -p "$CONTENTS/Resources/assets"
cp -R assets/fonts "$CONTENTS/Resources/assets/fonts"

echo "==> Icon"
# Generated in a temporary folder that is removed afterwards.
ICON_TMP=$(mktemp -d)
"$BUILD/make_icon" "$ICON_TMP/icon_1024.png" assets/fonts/JetBrainsMono-Regular.ttf >/dev/null
ICONSET="$ICON_TMP/AppIcon.iconset"
mkdir -p "$ICONSET"
for s in 16 32 128 256 512; do
    sips -z $s $s "$ICON_TMP/icon_1024.png" --out "$ICONSET/icon_${s}x${s}.png" >/dev/null
    d=$((s * 2))
    sips -z $d $d "$ICON_TMP/icon_1024.png" --out "$ICONSET/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$ICONSET" -o "$CONTENTS/Resources/AppIcon.icns"
rm -rf "$ICON_TMP"

echo "==> Info.plist"
MIN_OS=$(otool -l "$BUILD/$EXE" | awk '/minos/ {print $2; exit}')
cat > "$CONTENTS/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>                 <string>$APP_NAME</string>
    <key>CFBundleDisplayName</key>          <string>$APP_NAME</string>
    <key>CFBundleExecutable</key>           <string>$EXE</string>
    <key>CFBundleIdentifier</key>           <string>$BUNDLE_ID</string>
    <key>CFBundleIconFile</key>             <string>AppIcon</string>
    <key>CFBundlePackageType</key>          <string>APPL</string>
    <key>CFBundleShortVersionString</key>   <string>$VERSION</string>
    <key>CFBundleVersion</key>              <string>1</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>LSMinimumSystemVersion</key>       <string>${MIN_OS:-13.0}</string>
    <key>LSApplicationCategoryType</key>    <string>public.app-category.video</string>
    <key>NSHighResolutionCapable</key>      <true/>
    <key>NSSupportsAutomaticGraphicsSwitching</key><true/>
    <key>NSCameraUsageDescription</key>
    <string>ASCII Video Studio uses the camera to turn live video into ASCII art. Nothing is recorded or sent anywhere.</string>
    <key>NSPrincipalClass</key>             <string>NSApplication</string>
    <key>CFBundleDocumentTypes</key>
    <array>
        <dict>
            <key>CFBundleTypeName</key>     <string>Video or Image</string>
            <key>CFBundleTypeRole</key>     <string>Viewer</string>
            <key>LSHandlerRank</key>        <string>Alternate</string>
            <key>LSItemContentTypes</key>
            <array>
                <string>public.movie</string>
                <string>public.image</string>
            </array>
        </dict>
    </array>
</dict>
</plist>
PLIST

echo "==> Bundling libraries"
DONE_LIST="$BUILD/.bundled_libs"
: > "$DONE_LIST"

# Finds the real file behind a dependency path written inside a library.
resolve() {
    local dep="$1" origin_dir="$2"
    case "$dep" in
        @loader_path/*|@executable_path/*)
            local p="$origin_dir/${dep#*/}"
            [ -f "$p" ] && { echo "$p"; return; } ;;
        @rpath/*)
            local name="${dep#@rpath/}"
            for dir in "$origin_dir" /opt/homebrew/lib /usr/local/lib; do
                [ -f "$dir/$name" ] && { echo "$dir/$name"; return; }
            done ;;
        *)
            [ -f "$dep" ] && { echo "$dep"; return; } ;;
    esac
    # Last resort: same file name in Homebrew's lib folder.
    local base
    base=$(basename "$dep")
    [ -f "/opt/homebrew/lib/$base" ] && echo "/opt/homebrew/lib/$base"
}

# Copies every non-system dependency of $1 (whose original location is $2)
# into Frameworks/ and rewrites its references.
bundle_deps() {
    local target="$1" origin="$2"
    local origin_dir
    origin_dir=$(dirname "$origin")
    otool -L "$target" | tail -n +2 | awk '{print $1}' | while read -r dep; do
        case "$dep" in
            /usr/lib/*|/System/*) continue ;;          # part of macOS
        esac
        local base
        base=$(basename "$dep")
        [ "$base" = "$(basename "$target")" ] && continue   # the library's own id
        local real
        real=$(resolve "$dep" "$origin_dir")
        if [ -z "$real" ]; then
            echo "    WARNING: cannot find $dep (needed by $(basename "$target"))"
            continue
        fi
        install_name_tool -change "$dep" "@rpath/$base" "$target" 2>/dev/null
        if ! grep -qx "$base" "$DONE_LIST"; then
            echo "$base" >> "$DONE_LIST"
            cp -L "$real" "$FW/$base"
            chmod u+w "$FW/$base"
            install_name_tool -id "@rpath/$base" "$FW/$base" 2>/dev/null
            bundle_deps "$FW/$base" "$(realpath "$real")"
        fi
    done
}

bundle_deps "$CONTENTS/MacOS/$EXE" "$(realpath "$BUILD/$EXE")"
install_name_tool -add_rpath "@executable_path/../Frameworks" "$CONTENTS/MacOS/$EXE"
# Libraries find each other through their own folder too.
for lib in "$FW"/*.dylib; do
    install_name_tool -add_rpath "@loader_path" "$lib" 2>/dev/null || true
done
echo "    $(wc -l < "$DONE_LIST" | tr -d ' ') libraries, $(du -sh "$FW" | cut -f1)"
rm -f "$DONE_LIST"

echo "==> Checking for leftover Homebrew paths"
LEFT=0
for f in "$CONTENTS/MacOS/$EXE" "$FW"/*.dylib; do
    if otool -L "$f" | tail -n +2 | grep -qE "/opt/homebrew|/usr/local"; then
        echo "    still refers to Homebrew: $f"
        LEFT=1
    fi
done
[ $LEFT -eq 0 ] && echo "    none"

echo "==> Signing (ad-hoc)"
# install_name_tool invalidates signatures; Apple Silicon refuses to run
# unsigned code, so every library and then the app are signed again.
for lib in "$FW"/*.dylib; do
    codesign --force --sign - --timestamp=none "$lib" 2>/dev/null
done
codesign --force --sign - --timestamp=none "$APP"
codesign --verify --strict "$APP" && echo "    signature OK"

echo "==> Done: $APP ($(du -sh "$APP" | cut -f1))"
