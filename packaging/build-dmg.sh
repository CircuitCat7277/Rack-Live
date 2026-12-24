#!/bin/bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
app="$1"
out="$2"
[[ "$app" == /* && "$(basename "$app")" == "Rack Live.app" ]]
codesign --verify --deep --strict "$app"
version=$(plutil -extract CFBundleShortVersionString raw "$app/Contents/Info.plist")
[[ $(plutil -extract CFBundleIdentifier raw "$app/Contents/Info.plist") == au.racklive.console.host ]]
[[ -z "$(find "$app" \( -iname '*.vst*' -o -iname '*.component' -o -iname '*.driver' -o -iname '*.appex' -o -iname '*.pkg' \) -print)" ]]
mkdir -p "$out"
dmg="$out/Rack-Live-$version-arm64.dmg"
[[ ! -e "$dmg" ]] || { echo 'Choose an empty output folder.' >&2; exit 1; }
loop="${SIGNED_LOOP_PKG:-}"
if [[ -z "$loop" ]]; then
    "$here/../VirtualDriver/build.sh"
    loop="$here/../dist/Rack-Live-Audio-Loop.pkg"
fi
[[ -s "$loop" ]]
dmgbuild -D "loop=$loop" -s "$here/dmg.py" -D "app=$app" -D "art=$here/install.png" "Rack Live $version" "$dmg"
hdiutil verify "$dmg"
