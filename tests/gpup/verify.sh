#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run from the native build output on a disposable, already prepared VM.
set -euo pipefail
[[ $# == 1 || $# == 3 ]] || { echo 'Usage: verify.sh H264-dir [HEVC-dir HEVC-extra-dir]' >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
samples=$(realpath -e "$1")
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
[[ -x ./render && -r ./decode.so && -r ./accelp_drv_video.so ]]
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
export PYTHONDONTWRITEBYTECODE=1
verify_clip() {
  local clip=$1 format=$2 ref=${1%.*}.ref
  timeout -k 2 120 "${FFMPEG:-ffmpeg}" -nostdin -v error -xerror \
    -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
    -i "$clip" -vf "hwdownload,format=$format" -pix_fmt "$format" \
    -c:v rawvideo -hash sha256 -f framehash - | python3 "$here/check-hashes.py" "$ref"
  timeout -k 2 120 python3 "$here/persistent.py" "$clip" "$ref"
}
timeout -k 2 12 python3 "$here/lifetime.py"
for mode in queue rect tri;do
  timeout -k 2 12 ./render /dev/dri/renderD128 "$mode"
done
for clip in t0 b1 m1 s1 b2 h1 u1 long;do
  verify_clip "$samples/$clip.264" nv12
  timeout -k 2 120 python3 "$here/share.py" "$samples/$clip.264" "$samples/$clip.ref"
done
for clip in t0 m1 h1 u1;do
  timeout -k 2 20 python3 "$here/exit.py" "$samples/$clip.264" "$samples/$clip.ref"
done
timeout -k 2 60 python3 "$here/p010.py"
timeout -k 2 30 python3 "$here/evict.py"
if [[ $# == 3 ]]; then
  for clip in i10 p10 b10 hd10 f10 u10; do
    verify_clip "$2/$clip.hevc" p010le
  done
  for clip in wp wpp mix main4k slices; do
    verify_clip "$3/$clip.hevc" p010le
  done
fi
