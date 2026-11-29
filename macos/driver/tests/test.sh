#!/bin/bash
set -euo pipefail

test_dir="$(cd "$(dirname "$0")" && pwd)"
temp_dir="$(mktemp -d)"
trap 'rm -rf "$temp_dir"' EXIT
bundle="${1:-$temp_dir/RadioMic.driver}"
flags=(-std=c11 -O2 -Wall -Wextra -Werror)
if [[ -n "${RADIOMIC_DRIVER_SANITIZER:-}" ]]; then
    flags+=("-fsanitize=$RADIOMIC_DRIVER_SANITIZER")
fi
if [[ $# -eq 0 ]]; then
    "$test_dir/../build.sh" "$bundle"
fi
xcrun --sdk macosx clang "${flags[@]}" \
    "$test_dir/DriverTest.c" -framework CoreFoundation -o "$temp_dir/driver-test"
"$temp_dir/driver-test" "$bundle"

repo_dir="$(cd "$test_dir/../../.." && pwd)"
xcrun --sdk macosx clang "${flags[@]}" -Wno-unused-parameter \
    -I"$repo_dir/Sources/RadioIO/include" -I"$repo_dir/Sources/RadioDSP/include" \
    "$test_dir/HandoffTest.c" "$repo_dir/Sources/RadioIO/RadioIO.c" "$repo_dir/Sources/RadioDSP/RadioDSP.c" \
    -framework CoreFoundation -o "$temp_dir/handoff-test"
"$temp_dir/handoff-test" "$bundle" "$repo_dir/Tests/PortableDSP/1.0.2.pcm"
