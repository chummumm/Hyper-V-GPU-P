#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# One driver for Iris, ANV, VA-API, GBM and the optional media ICD.
set -euo pipefail
(( $# >= 1 )) || { echo "Usage: $0 NEW_OUTPUT [meson setup options...]" >&2; exit 2; }
scripts=$(cd "$(dirname "$0")" && pwd)
out=$(realpath -m "$1")
shift
[[ $(cat "${MESA:?set MESA to Mesa 26.3.2}/VERSION") == 26.3.2 ]] || {
  echo 'This driver requires Mesa 26.3.2' >&2
  exit 2
}
case "$out/" in "$(realpath "$MESA")/"*) echo 'Choose an output outside Mesa' >&2; exit 2;; esac
mkdir "$out"
mkdir "$out/bin"
"${CC:-cc}" -std=gnu11 -O2 -Wall -Werror -Wno-unused-function \
   -I"$scripts/../kernel/gpup" -I"${DXG:?D3DKMT headers}" -isystem "${DRMINC:-/usr/include/libdrm}" \
   "$scripts/../native/gpup/probe.c" -o "$out/bin/gpup-probe"
bash "$scripts/build-media-objects.sh" "$out/objects"
bash "$scripts/build-gpup-iris.sh" "$out/objects" "$out/mesa" "$@"
ln -s mesa/lib "$out/lib"
