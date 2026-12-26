#!/bin/bash
# Turns the app that BuildMac.sh leaves behind into Onslicer.app.
#
#     onslicer/package-macos.sh build/arm64/BambuStudio/BambuStudio.app <out dir>
#
# The build output keeps upstream's file names, because upstream's scripts and CMake files name it in many
# places. Bundle id and display name are already right in it (onslicer/shell/identity.cmake). This script
# renames the executable, lays the fork's colors and icons over the resources and signs ad hoc. It leaves only
# Onslicer.app in <out dir>, and exits non-zero on any failure.
set -euo pipefail

if [ $# -ne 2 ]; then
    echo "usage: $0 <built .app> <out dir>" >&2
    exit 2
fi
here="$(cd "$(dirname "$0")" && pwd)"
source_app="${1%/}"
out="$2"
app="$out/Onslicer.app"
plist="$app/Contents/Info.plist"
bundle_id="dev.maxhogan.onslicer"

built_id="$(/usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" "$source_app/Contents/Info.plist")"
if [ "$built_id" != "$bundle_id" ]; then
    echo "error: $source_app has the bundle id $built_id, expected $bundle_id" >&2
    exit 1
fi
if [ -L "$source_app/Contents/Resources" ]; then
    echo "error: Resources is a link into the source tree; run BuildMac.sh -s first" >&2
    exit 1
fi

mkdir -p "$out"
rm -rf "$app"
# -c clones on APFS and falls back to a copy elsewhere.
cp -cpR "$source_app" "$app" 2>/dev/null || { rm -rf "$app"; cp -pR "$source_app" "$app"; }

old_name="$(/usr/libexec/PlistBuddy -c "Print :CFBundleExecutable" "$plist")"
mv "$app/Contents/MacOS/$old_name" "$app/Contents/MacOS/Onslicer"
/usr/libexec/PlistBuddy -c "Set :CFBundleExecutable Onslicer" "$plist"
# The pictures and web pages in the fork's color, which onslicer/theme/theme.cmake puts there.
cp -R "$app/Contents/onslicer-theme/" "$app/Contents/Resources/"
rm -rf "$app/Contents/onslicer-theme"
cp -R "$here/shell/branding/" "$app/Contents/Resources/"

# The last change before signing. The updater only updates an app that names its own files.
"$app/Contents/MacOS/onslicer-updater" --write-file-list "$app"

# Other programs in Contents/MacOS are signed along with the bundle.
find "$app/Contents/MacOS" -type f -perm +111 ! -name Onslicer -exec codesign --force -s - {} \;
codesign --force -s - "$app"
codesign --verify --deep --strict "$app"
echo "$app"
