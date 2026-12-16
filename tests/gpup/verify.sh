#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run from the native build output on a disposable, already prepared VM.
set -euo pipefail
[[ $# == 1 ]] || { echo 'Usage: verify.sh SAMPLES-directory' >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
samples=$(realpath -e "$1")
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
[[ -x ./render && -r ./decode.so && -r ./gpup_drv_video.so ]]
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=gpup
export PYTHONDONTWRITEBYTECODE=1
timeout -k 2 12 python3 "$here/lifetime.py"
for mode in queue rect tri;do
  timeout -k 2 12 ./render /dev/dri/renderD128 "$mode"
done
for clip in t0 b1 m1 s1 b2 h1 u1 long;do
  timeout -k 2 120 python3 "$here/share.py" "$samples/$clip.264" "$samples/$clip.ref"
done
for clip in t0 m1 h1 u1;do
  timeout -k 2 20 python3 "$here/exit.py" "$samples/$clip.264" "$samples/$clip.ref"
done
timeout -k 2 60 python3 "$here/p010.py"
