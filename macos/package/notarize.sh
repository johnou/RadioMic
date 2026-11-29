#!/bin/bash
set -euo pipefail
pkg=$1
profile=${NOTARY_PROFILE:?Set NOTARY_PROFILE to a notarytool keychain profile}
response=$(mktemp)
trap 'rm -f "$response"' EXIT
xcrun notarytool submit "$pkg" --keychain-profile "$profile" --wait --output-format plist > "$response"
status=$(/usr/libexec/PlistBuddy -c 'Print status' "$response")
if [[ "$status" != Accepted ]]; then cat "$response" >&2; exit 1; fi
xcrun stapler staple "$pkg"
xcrun stapler validate "$pkg"
spctl --assess --type install --verbose=2 "$pkg"
