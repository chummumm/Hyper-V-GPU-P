#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Offline CI. No device, privileges or network required.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
: "${WSL_SRC:?provide the pinned WSL2 source checkout}"
: "${TMPDIR:?provide a private on-disk working directory}"
tmp=$(mktemp -d "$TMPDIR/gpup-ci.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
bash scripts/prepare-gpup.sh "$WSL_SRC" "$tmp/module"
"${CC:-cc}" -O2 -Wall -Werror -Wno-unused-function -Inative/gpup -Ikernel/gpup \
    -isystem "${DRMINC:-/usr/include/libdrm}" -I"$tmp/module/include/uapi/misc" \
    tests/gpup/contract.c -o "$tmp/contract"
"$tmp/contract" --offline
for test in backend xe; do
    "${CC:-cc}" -O2 -Wall -Werror -Wno-unused-function -Inative/gpup -Ikernel/gpup \
        -isystem "${DRMINC:-/usr/include/libdrm}" -I"$tmp/module/include/uapi/misc" \
        tests/gpup/"$test".c -o "$tmp/$test"
    "$tmp/$test"
done
if [[ -n ${GPUP_TEST_LIBDIR:-} ]]; then
    dir=$(realpath -e "$GPUP_TEST_LIBDIR")
    for alias in accelp_drv_video.so accelp_gbm.so libgallium-26.3.2.so; do
        [[ "$dir/accelp.so" -ef "$dir/$alias" ]]
    done
    "${CC:-cc}" -O2 -Wall -Werror -Wno-unused-function -Inative/gpup -Ikernel/gpup \
        -isystem "${DRMINC:-/usr/include/libdrm}" -isystem "${VA:-/usr/include}" \
        -I"$tmp/module/include/uapi/misc" -Wl,--export-dynamic-symbol=ioctl \
        tests/gpup/xe-icd.c -ldl -o "$tmp/xe-icd"
    LD_LIBRARY_PATH="$dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" "$tmp/xe-icd"
fi
if [[ -n ${KERNEL_BUILD:-} ]]; then
    make -C "$KERNEL_BUILD" M="$tmp/module" modules
    version=$(sed -n 's/^PACKAGE_VERSION="\([0-9.]*\)"$/\1/p' "$tmp/module/dkms.conf")
    modinfo -F version "$tmp/module/accelp.ko" | grep -Fx "$version"
fi
if [[ -n ${MESA:-} ]]; then
    test "$(cat "$MESA/VERSION")" = 26.3.2
    for test in vk-msaa check-vulkan12 vk-retire; do
        "${CC:-cc}" -O2 -Werror -Wall -D_GNU_SOURCE -I"$MESA/include" -Ikernel/gpup \
            -isystem "${DRMINC:-/usr/include/libdrm}" -c "tests/gpup/$test.c" -o "$tmp/$test.o"
    done
    cp -a "$MESA" "$tmp/mesa"
    for patch in iris/mesa-26.3.2.patch iris/queues.patch iris/buffer-read.patch iris/core14.patch iris/loader.patch iris/gbm-display.patch iris/image-layout.patch iris/wait-loss.patch rusticl/va-sharing.patch rusticl/gpup-vm.patch; do
        patch -s --batch --fuzz=0 -d "$tmp/mesa" -p1 <"mesa/$patch"
    done
fi
if [[ ${GPUP_TEST_MEDIA:-0} == 1 ]]; then
    export DXG="$tmp/module/include/uapi/misc"
    export GPUP_TEST_ZEBINS="$tmp/compute"
    bash scripts/build-media-objects.sh "$tmp/objects"
    bash tests/gpup/build-packets.sh "$tmp/objects"
    bash tests/gpup/check-jit.sh "$tmp/objects"
    for test in avc-pack av1-pack vp9-pack xe-media xe-vvc vpp-GPUP_Y vpp-GPUP_TILE4; do
        "$tmp/objects/$test"
    done
    "$tmp/objects/xe-compute" "$GPUP_TEST_ZEBINS"
    if [[ -n ${VVC_SAMPLES:-} ]]; then
        bash tests/gpup/replay-vvc.sh "${FFMPEG_SRC:?}" "${FFMPEG_BUILD:?}" \
            "$tmp/objects/xe-vvc" "$VVC_SAMPLES"
    fi
fi
for f in scripts/{*.sh,accelp-run,accelp-video,accelpctl} tests/gpup/*.sh; do bash -n "$f"; done
echo 'gpup offline CI: PASS'
