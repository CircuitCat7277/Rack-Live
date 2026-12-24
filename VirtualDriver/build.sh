#!/bin/zsh
set -euo pipefail
umask 022
cd "${0:A:h}"
out="$PWD/../build/virtual"
mkdir -p "$out" ../dist
private=$(mktemp -d "/private/tmp/racklive-stage.XXXXXXXX")
# Keep the private temp folder out of the payload. HAL must remain traversable.
stage="$private/HAL"
mkdir -m 755 "$stage"
# Retain the HAL bundle path so upgrades replace the original driver.
driver="$stage/Rack Live Audio.driver"
mkdir -p "$driver/Contents/"{MacOS,Resources}
id=au.racklive.audio
sed -e "s/@BUNDLE_ID@/$id/g" -e 's/@DEVICE_NAME@/Rack Live Audio Loop/g' \
    -e 's/@FACTORY_ID@/0948C497-10FF-4A0E-A73F-79088389348A/g' Info.plist.in > "$driver/Contents/Info.plist"
cp LICENSE.txt "$driver/Contents/Resources/"
xcrun clang -O2 LoopbackTests.c -o "$out/LoopbackTests"
"$out/LoopbackTests"
xcrun clang++ -std=c++17 -O2 DeviceProbe.cpp -framework CoreAudio -framework CoreFoundation -o "$out/DeviceProbe"
xcrun clang -bundle -fblocks -O2 -mmacosx-version-min=14.0 -arch arm64 -arch x86_64 \
    '-DRACKLIVE_BUNDLE_ID="au.racklive.audio"' '-DRACKLIVE_DEVICE_NAME="Rack Live Audio Loop"' \
    AppleAudioDriver.c -framework CoreAudio -framework CoreFoundation -o "$driver/Contents/MacOS/RackLiveAudio"
codesign --force --sign - "$driver"
codesign --verify --strict "$driver"
pkgbuild --root "$stage" --identifier "$id" --version 0.1.1 \
    --install-location /Library/Audio/Plug-Ins/HAL ../dist/Rack-Live-Audio-Loop.pkg

pkgutil --expand-full ../dist/Rack-Live-Audio-Loop.pkg "$private/expanded"
diff -qr "$stage" "$private/expanded/Payload"
codesign --verify --strict "$private/expanded/Payload/Rack Live Audio.driver"
lsbom "$private/expanded/Bom" | awk '$1 == "." && $2 == "40755" && $3 == "0/0" {ok=1} END {exit !ok}'
echo "Verified driver payload, bundle signature and HAL directory permissions."
