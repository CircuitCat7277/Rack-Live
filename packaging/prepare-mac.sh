#!/bin/bash
# Run against a freshly built arm64 app. No GitHub writes.
set -euo pipefail
umask 077
here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"
mode="${1:?use rehearse or notarize}"
src="${2:?path to built app}"
out="${3:?new absolute output directory}"
[[ "$out" == /* && ! -e "$out" && "$src" == */"Rack Live.app" ]]
case "$mode" in
  rehearse) unset SIGNED_LOOP_PKG; signer=-; stamp=--timestamp=none ;;
  notarize)
    : "${SIGNED_LOOP_PKG:?supply the signed Rack Live Audio Loop package}"
    [[ "$SIGNED_LOOP_PKG" == /* && -f "$SIGNED_LOOP_PKG" ]]
    : "${APPROVED_ORG:?review public organization name}" "${APPROVED_TEAM:?review public team ID}" "${NOTARY_PROFILE:?use Keychain profile}"
    [[ "$APPROVED_TEAM" =~ ^[A-Z0-9]{10}$ ]]
    name="Developer ID Application: $APPROVED_ORG ($APPROVED_TEAM)"
    signer=$(security find-identity -v -p codesigning | awk -F'"' -v n="$name" '$2==n{print $1}' | awk '{print $2}')
    [[ "$signer" =~ ^[A-Fa-f0-9]{40}$ ]] || { echo 'Expected exactly one approved Developer ID Application identity.' >&2; exit 1; }
    [[ -s "$root/LICENSE" && -z "$(git -C "$root" status --porcelain)" && "${REVIEWED_SOURCE_COMMIT:-}" == "$(git -C "$root" rev-parse HEAD)" ]] || { echo 'Licence and clean reviewed source commit required.' >&2; exit 1; }
    pkgutil --check-signature "$SIGNED_LOOP_PKG" | grep -F "Developer ID Installer: $APPROVED_ORG ($APPROVED_TEAM)" >/dev/null
    stamp=--timestamp ;;
  *) exit 2 ;;
esac
mkdir "$out"
app="$out/Rack Live.app"
ditto --noextattr --norsrc "$src" "$app"
[[ "$(lipo -archs "$app/Contents/MacOS/Rack Live")" == arm64 ]]
for f in docs/{THIRD-PARTY-NOTICES.txt,AGPL.txt,JUCE.md,VST3.txt,JUCE.spdx.json} App/{Rail.html,Controls.css}; do
  cmp "$root/$f" "$app/Contents/Resources/${f##*/}"
done
plutil -lint "$here/host.entitlements"
codesign --force --options runtime "$stamp" --sign "$signer" --entitlements "$here/host.entitlements" "$app"
codesign --verify --deep --strict "$app"
if [[ "$mode" == notarize ]]; then
  codesign -d --extract-certificates "$out/cert" "$app" 2>/dev/null
  subject=$(openssl x509 -inform DER -in "$out/cert0" -noout -subject -nameopt sep_multiline)
  grep -Fxq "    O=$APPROVED_ORG" <<<"$subject"
  grep -Fxq "    CN=$name" <<<"$subject"
  grep -Fxq "    OU=$APPROVED_TEAM" <<<"$subject"
  if grep -Ei '@|email|givenName|surname' <<<"$subject" >/dev/null; then exit 1; fi
  codesign -dv --verbose=4 "$app" 2>&1 | grep -q '^Timestamp='
fi
"$app/Contents/MacOS/Rack Live" --check
"$here/build-dmg.sh" "$app" "$out"
dmg=("$out"/*.dmg)
if [[ "$mode" == rehearse ]]; then echo 'Local rehearsal only. Do not distribute.'; exit 0; fi
codesign --sign "$signer" --timestamp --identifier au.racklive.console.host.dmg "$dmg"
codesign --verify --strict "$dmg"
xcrun notarytool submit "$dmg" --keychain-profile "$NOTARY_PROFILE" --wait --output-format json > "$out/notary.json"
[[ "$(plutil -extract status raw "$out/notary.json")" == Accepted ]]
xcrun stapler staple "$dmg"
xcrun stapler validate "$dmg"
spctl -a -t open --context context:primary-signature -v "$dmg"
(cd "$out" && shasum -a 256 ./*.dmg > SHA256SUMS)
echo 'Verify a fresh installation and corresponding source before publishing. Keep this staging directory private.'
