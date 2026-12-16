#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 NEW-directory" >&2; exit 2; }
mkdir -- "$1"
cd "$1"
generate() {
  local name=$1 size=$2 count=$3 extra=$4
  ffmpeg -nostdin -v error -f lavfi -i "testsrc2=size=$size:rate=24" \
    -frames:v "$count" -pix_fmt yuv420p10le -c:v libx265 -profile:v main10 -preset veryfast \
    -x265-params "log-level=error:keyint=24:scenecut=0:repeat-headers=1:weightp=0:weightb=0:wpp=0:slices=1:ref=1:bframes=0:$extra" \
    -f hevc "$name.hevc"
  ffmpeg -nostdin -v error -i "$name.hevc" -pix_fmt p010le -f framehash -hash sha256 "$name.ref"
}
generate i10 128x128 1 'temporal-mvp=0'
generate p10 320x192 12 'temporal-mvp=0'
generate b10 640x360 24 'bframes=2:b-pyramid=0:ref=2'
generate hd10 1280x720 36 'bframes=3:ref=3'
generate f10 1920x1080 12 'bframes=2:ref=2'
generate u10 3840x2160 4 'bframes=2:ref=2'
