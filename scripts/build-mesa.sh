#!/usr/bin/env bash
set -euo pipefail
if (( $# < 4 )); then
    echo "Usage: $0 MESA_SOURCE BUILD_DIR PREFIX unified|video [MESON_OPTIONS...]" >&2
    exit 2
fi
mesa_source=$1
build_dir=$2
prefix=$3
variant=$4
shift 4

common=(
    "--prefix=$prefix" --libdir=lib
    -Dgallium-d3d12-video=enabled -Dgallium-va=enabled
    -Dgallium-d3d12-graphics=enabled -Dvideo-codecs=all
    -Dllvm=disabled -Dlibunwind=disabled
    -Dgles1=disabled -Dgles2=enabled
)
drivers=()
case "$variant" in
    unified|graphics)
        drivers=(-Dplatforms=x11 -Dglx=dri -Dglvnd=enabled -Degl=enabled
                 -Dgbm=enabled '-Dgallium-drivers=d3d12,softpipe'
                 -Dvulkan-drivers=microsoft-experimental)
        ;;
    video)
        drivers=(-Dplatforms= -Dglx=disabled -Dglvnd=disabled -Degl=disabled
                 -Dgbm=disabled -Dopengl=false -Dgallium-drivers=d3d12
                 -Dvulkan-drivers= -Dzstd=disabled)
        ;;
    *) echo "Unknown variant: $variant" >&2; exit 2 ;;
esac
meson setup "$build_dir" "$mesa_source" "${common[@]}" "${drivers[@]}" "$@"
meson compile -C "$build_dir"
