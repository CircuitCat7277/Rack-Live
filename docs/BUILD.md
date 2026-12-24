# Build from source

Use Xcode with the macOS SDK, Git and CMake 3.22 or newer. The first configuration downloads a pinned JUCE checkout and applies the included Core Audio tap patch to the build copy.

```sh
cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build --target RackLive --parallel 4
app="build/RackLive_artefacts/Release/Rack Live.app"
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"
"$app/Contents/MacOS/Rack Live" --check
```

Run the check in a logged-in Mac desktop session. It opens a test console and checks routing and bank controls without scanning installed plug-ins. Test actual devices, capture permissions and external plug-ins separately before a show.

## Project status

Rack Live is free to download and use. The publisher uses JUCE 9 under its Starter terms. A separate licence for the original Rack Live source is still under review. The [AGPL text](AGPL.txt) accompanies the JUCE documentation and does not declare an AGPL licence for Rack Live. Builders must check their own JUCE licensing. See the [JUCE terms](JUCE.md), [dependency inventory](JUCE.spdx.json), [third-party notices](THIRD-PARTY-NOTICES.txt) and [VST3 SDK notice](VST3.txt).

The beta is ad-hoc signed with hardened runtime, audio input access and a library validation exception for independently signed plug-ins. To build the combined test DMG after the Release build, activate dmgbuild 2.0.0 and run `packaging/prepare-mac.sh rehearse "$PWD/$app" "$PWD/dist/beta"` with a new destination. The script’s rehearsal mode creates a local test image and does not submit anything to Apple.

## Packaging and updates

For a local DMG, activate a Python virtual environment with dmgbuild 2.0.0 and run the following from the repository root after building. The artwork is included. Regenerate it with Pillow and packaging/art.py only if the design changes.

```sh
packaging/build-dmg.sh "$PWD/build/RackLive_artefacts/Release/Rack Live.app" "$PWD/dist"
```

For each upgrade, raise the CMake project version and keep the bundle identifier `au.racklive.console.host`, settings path, WebKit storage and signing identity stable. Give the DMG its own versioned filename. Keep the previous release available. Test replacement on a second Mac with a saved mix, exclusions, snapshots and external plug-in state. Check app capture permissions and live monitoring again.

Before a stable release, confirm the licence and corresponding source, sign the app with Developer ID before packaging, sign and notarize the DMG, staple the ticket and verify a fresh download. Publish the matching source and checksums with the release.

The optional Rack Live Audio Loop HAL driver has its own source and [licence](../VirtualDriver/LICENSE.txt). Build `dist/Rack-Live-Audio-Loop.pkg` separately with `./VirtualDriver/build.sh`. The HAL bundle path and Core Audio UID stay unchanged for upgrades. The DMG build runs this step automatically and places **Rack Live Audio Loop.pkg** beside the app. Copying the app does not install the driver. The build checks the expanded bundle against the staging files, verifies the ad-hoc signature and checks HAL root permissions.

For notarization, export `SIGNED_LOOP_PKG` with the absolute path to the reviewed package signed with Developer ID Installer. The bundled driver also needs Developer ID Application signing before packaging for that workflow. A local rehearsal builds an unsigned package and never installs it. Verify live routing and upgrades on a test Mac before relying on it.
