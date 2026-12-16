#!/usr/bin/env bash
set -euo pipefail
if (( $# != 2 )); then
    echo "Usage: $0 MESA_SOURCE graphics|video" >&2
    exit 2
fi

patch_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../mesa" && pwd)
variant=$2
cd -- "$1"

test -f meson.build && test -d src/microsoft/vulkan
git apply --check --whitespace=nowarn "$patch_dir/10-intel-gpup.patch"
git apply --whitespace=nowarn "$patch_dir/10-intel-gpup.patch"
case "$variant" in
    graphics) ;;
    video)
        # The video-only build uses Mesa's original disk cache policy.
        if git apply --reverse --check --whitespace=nowarn "$patch_dir/15-readonly-cache.patch"; then
            git apply --reverse --whitespace=nowarn "$patch_dir/15-readonly-cache.patch"
        else
            git apply --reverse --whitespace=nowarn "$patch_dir/10-intel-gpup.patch"
            exit 1
        fi
        if git apply --check --whitespace=nowarn "$patch_dir/20-intel-video.patch"; then
            git apply --whitespace=nowarn "$patch_dir/20-intel-video.patch"
        else
            git apply --whitespace=nowarn "$patch_dir/15-readonly-cache.patch"
            git apply --reverse --whitespace=nowarn "$patch_dir/10-intel-gpup.patch"
            exit 1
        fi
        ;;
    *) git apply --reverse --whitespace=nowarn "$patch_dir/10-intel-gpup.patch"
       echo "Unknown variant: $variant" >&2
       exit 2 ;;
esac
