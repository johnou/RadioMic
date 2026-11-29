#!/bin/bash
set -euo pipefail
if [[ $# != 3 ]]; then echo "Usage: $0 app driver package.pkg" >&2; exit 2; fi
app=$1 driver=$2 output=$3
version=$(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$app/Contents/Info.plist")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
scripts=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$tmp/root/Applications" "$tmp/root/Library/Audio/Plug-Ins/HAL" "$tmp/resources" "$(dirname "$output")"
ditto "$app" "$tmp/root/Applications/RadioMic.app"
ditto "$driver" "$tmp/root/Library/Audio/Plug-Ins/HAL/RadioMic.driver"
for bundle in "$tmp/root/Applications/RadioMic.app" "$tmp/root/Library/Audio/Plug-Ins/HAL/RadioMic.driver"; do
    codesign --verify --strict "$bundle"
done
cp "$scripts/after-install.txt" "$tmp/resources/"
pkgbuild --root "$tmp/root" --install-location / --identifier local.radiomic.package --version "$version" \
    --ownership recommended --component-plist "$scripts/components.plist" "$tmp/RadioMic-components.pkg"
arch=$(uname -m)
lipo "$app/Contents/MacOS/RadioMic" -verify_arch "$arch"
driver_exe=$(/usr/libexec/PlistBuddy -c 'Print CFBundleExecutable' "$driver/Contents/Info.plist")
lipo "$driver/Contents/MacOS/$driver_exe" -verify_arch "$arch"
sed "s/@ARCH@/$arch/g" "$scripts/distribution.xml" > "$tmp/Distribution"
set --
if [[ -n "${INSTALLER_IDENTITY:-}" ]]; then set -- --sign "$INSTALLER_IDENTITY" --timestamp; fi
productbuild --distribution "$tmp/Distribution" --resources "$tmp/resources" --package-path "$tmp" \
    "$@" "$tmp/RadioMic.pkg"
mv "$tmp/RadioMic.pkg" "$output"
