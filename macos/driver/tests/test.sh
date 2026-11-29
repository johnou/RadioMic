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
