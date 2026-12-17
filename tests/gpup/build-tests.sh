#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
"$root/tests/gpup/build-render.sh" "$1"
cd "$1"
# Only the Python test harness uses this shim to get an AVFrame surface ID.
# The tested FFmpeg 7 libraries are loaded by share.py.
"${CC:-cc}" -O2 -Wall -Werror -shared -fPIC -I"${AVINC:-/usr/include}" \
 -I"${VA:-/usr/include}" "$root/tests/gpup/decode.c" -o decode.so
"${CC:-cc}" -O2 -Wall -Werror -I"${VA:-/usr/include}" "$root/tests/gpup/vp9-encode.c" \
 -l:libva.so.2 -l:libva-drm.so.2 -o vp9-encode
# External, client-allocated frame pool for the GBM -> VA tests.
"${CC:-cc}" -O2 -Wall -Werror -shared -fPIC -isystem "$MESA/src" \
 -isystem "${AVINC:-/usr/include}" -isystem "${VA:-/usr/include}" -isystem "${DRMINC:-/usr/include/libdrm}" \
 "$root/tests/gpup/prime-pool.c" -l:libgbm.so.1 -l:libva.so.2 -o prime-pool.so
"${CC:-cc}" -O2 -Wall -Werror "$root/tests/gpup/check-scale.c" -lm -o check-scale
"${CC:-cc}" -O2 -Wall -Werror "$root/tests/gpup/check-pq.c" -lm -o check-pq
"${CC:-cc}" -O2 -Wall -Werror -I"${VA:-/usr/include}" "$root/tests/gpup/check-vpp.c" \
 -l:libva.so.2 -l:libva-drm.so.2 -lm -o check-vpp
"${CC:-cc}" -O2 -Wall -Werror -I"$MESA/include" "$root/tests/gpup/check-vulkan12.c" \
 -l:libvulkan.so.1 -o check-vulkan12
for test in backend nodes engines state fences identity contract; do
  "${CC:-cc}" -O2 -Wall -Werror -Wno-unused-function -I"$root/native/gpup" \
    -I"$root/kernel/gpup" -isystem "${DRMINC:-/usr/include/libdrm}" -I"$DXG" \
    "$root/tests/gpup/$test.c" -o "$test"
done
# Same VA translation unit, compiled only into this white-box test.
cat >recovery.ninja <<NINJA
include build.ninja
build recovery.o: cc $root/tests/gpup/recovery.c
build av1-pack.o: cc $root/tests/gpup/av1-pack.c
build avc-pack.o: cc $root/tests/gpup/avc-pack.c
build vp9-pack.o: cc $root/tests/gpup/vp9-pack.c
NINJA
ninja -f recovery.ninja recovery.o av1-pack.o avc-pack.o vp9-pack.o
"${CC:-cc}" -pthread recovery.o gfx.o -lm -o recovery
"${CC:-cc}" -pthread av1-pack.o gfx.o -lm -o av1-pack
"${CC:-cc}" -pthread avc-pack.o gfx.o -lm -o avc-pack
"${CC:-cc}" -pthread vp9-pack.o gfx.o -lm -o vp9-pack
