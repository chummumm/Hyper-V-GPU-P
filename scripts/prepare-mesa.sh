#!/usr/bin/env bash
set -euo pipefail
if (( $# < 1 || $# > 2 )); then
    echo "Usage: $0 MESA_SOURCE [unified|graphics|video]" >&2
    exit 2
fi
# Older callers supplied their target here. Both builds now use one tree.
case "${2:-unified}" in
    unified|graphics|video) ;;
    *) echo "Unknown variant: $2" >&2; exit 2 ;;
esac
patch_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../mesa" && pwd)
cd -- "$1"
test -f meson.build && test -d src/microsoft/vulkan

applied=()
for patch in 10-intel-gpup 20-intel-video 30-unified 40-late-load 50-planar-uploads; do
    file=$patch_dir/$patch.patch
    if ! git apply --whitespace=nowarn "$file"; then
        for ((i=${#applied[@]}-1; i>=0; --i)); do
            git apply --reverse --whitespace=nowarn "${applied[i]}"
        done
        exit 1
    fi
    applied+=("$file")
done
