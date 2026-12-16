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
"${CC:-cc}" -O2 -Wall -Werror -isystem "$MESA/include" "$root/tests/gpup/vk-copy.c" \
 -l:libvulkan.so.1 -o vk-copy
"${CC:-cc}" -O2 -Wall -Werror "$root/tests/gpup/check-scale.c" -lm -o check-scale
"${CC:-cc}" -O2 -Wall -Werror "$root/tests/gpup/check-pq.c" -lm -o check-pq
