#!/bin/bash
set -euo pipefail

source_dir="$(cd "$(dirname "$0")" && pwd)"
bundle="${1:-dist/RadioMic.driver}"
read -r -a architectures <<< "${RADIOMIC_DRIVER_ARCHS:-$(uname -m)}"
arch_flags=()
for architecture in "${architectures[@]}"; do
    arch_flags+=("-arch" "$architecture")
done
compile_flags=(-mmacosx-version-min=14.0 -std=c11 -O2 -Wall -Wextra -Werror)
if [[ -n "${RADIOMIC_DRIVER_SANITIZER:-}" ]]; then
    compile_flags+=("-fsanitize=$RADIOMIC_DRIVER_SANITIZER")
fi

mkdir -p "$bundle/Contents/MacOS"
cp "$source_dir/Info.plist" "$bundle/Contents/Info.plist"
xcrun --sdk macosx clang "${arch_flags[@]}" "${compile_flags[@]}" \
    -fvisibility=hidden -bundle -framework CoreFoundation \
    "$source_dir/RadioMicDriver.c" "$source_dir/Transport.c" \
    -o "$bundle/Contents/MacOS/RadioMic"
codesign --force --sign - "$bundle"
