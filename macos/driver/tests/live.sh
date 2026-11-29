#!/bin/bash
set -euo pipefail

test_dir="$(cd "$(dirname "$0")" && pwd)"
if [[ $# -eq 2 && "$1" == '--build' ]]; then
    binary="$2"
else
    temp_dir="$(mktemp -d)"
    trap 'rm -rf "$temp_dir"' EXIT
    binary="$temp_dir/live-probe"
fi
xcrun --sdk macosx clang -std=c11 -O2 -Wall -Wextra -Werror \
    "$test_dir/LiveProbe.c" -framework CoreAudio -framework CoreFoundation -o "$binary"
if [[ -n "${temp_dir:-}" ]]; then
    "$binary" "$@"
fi
