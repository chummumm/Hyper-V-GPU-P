#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Reuse the generated pack headers and per-IP objects from the driver build.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "${1:?path to the objects directory}"
# Same VA translation unit, compiled only into this white-box test.
cat >recovery.ninja <<NINJA
include build.ninja
NINJA
checks=(recovery av1-pack avc-pack vp9-pack xe-media xe-vvc)
for test in "${checks[@]}"; do
  echo "build $test.o: cc $root/tests/gpup/$test.c" >>recovery.ninja
  if [[ $test == xe-vvc && -n ${INTEL_MEDIA_SRC:-} ]]; then
    python3 -B "$root/tests/gpup/check-vvcp.py" "$INTEL_MEDIA_SRC" vvcp-masks.h
    echo '  extra = -DGPUP_TEST_VVCP_MASKS' >>recovery.ninja
  fi
done
ninja -f recovery.ninja "${checks[@]/%/.o}" va.o gfx.o
for test in "${checks[@]}"; do
  "${CC:-cc}" -pthread "$test.o" media120.o media200.o media300.o media350.o gfx.o -lm -o "$test"
done
"${CC:-cc}" -O2 -Wall -Wextra -Werror "$root/tests/gpup/xe-compute.c" gfx.o -lm -o xe-compute
for mode in GPUP_Y GPUP_TILE4; do
  "${CC:-cc}" -O2 -Wall -Wextra -Werror -Wno-unknown-pragmas -D"$mode" \
    -isystem "${DRMINC:-/usr/include/libdrm}" "$root/tests/gpup/vpp-reference.c" -lm -o "vpp-$mode"
done
