#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
xcrun swiftc -module-cache-path "$tmp/modules" Sources/RadioMic/HALProperties.swift Sources/RadioMic/HALRoute.swift \
    macos/tests/route.swift -o "$tmp/route"
"$tmp/route"
