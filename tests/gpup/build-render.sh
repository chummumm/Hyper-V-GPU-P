#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$1"
"${CC:-cc}" -std=gnu11 -O2 -Wall -Werror -I"$root/native/gpup" \
 "$root/tests/gpup/render.c" -L. -l:gpup_drv_video.so -o render
