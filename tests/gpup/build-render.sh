#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$1"
if [[ ! -e accelp_drv_video.so ]]; then
  test -f ../lib/accelp_drv_video.so
  ln -s ../lib/accelp_drv_video.so .
fi
"${CC:-cc}" -std=gnu11 -O2 -Wall -Werror -I"$root/native/gpup" \
 "$root/tests/gpup/render.c" -L. -l:accelp_drv_video.so -o render
