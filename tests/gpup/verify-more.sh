#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 VP9-AV1-directory" >&2;exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
samples=$(realpath -e "$1")
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
export PYTHONDONTWRITEBYTECODE=1
for codec in vpx-vp9 aom-av1; do
  opts=()
  [[ $codec != aom-av1 ]] || opts=(-c:v av1)
  for suffix in '' 10; do
    fmt=nv12
    [[ -z $suffix ]] || fmt=p010le
    for res in 640x360 1280x720 1920x1080 3840x2160; do
      n="$samples/$res-$codec$suffix"
      timeout -k 2 120 "${FFMPEG:-ffmpeg}" -nostdin -xerror -v error \
        -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
        "${opts[@]}" -i "$n.mkv" -vf "hwdownload,format=$fmt" -pix_fmt "$fmt" \
        -c:v rawvideo -hash sha256 -f framehash - | python3 "$here/check-hashes.py" "$n.hash"
      timeout -k 2 120 python3 "$here/persistent.py" "$n.mkv" "$n.hash"
    done
  done
done
