#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 NEW-directory" >&2; exit 2; }
mkdir -- "$1"
cd "$1"
generate() {
  local name=$1 size=$2 count=$3 params=$4 filter=$5
  ffmpeg -nostdin -v error -f lavfi -i "testsrc2=size=$size:rate=24" -vf "$filter" \
    -frames:v "$count" -pix_fmt yuv420p10le -c:v libx265 -profile:v main10 -preset veryfast \
    -x265-params "log-level=error:keyint=24:repeat-headers=1:$params" -f hevc "$name.hevc"
  ffmpeg -nostdin -v error -i "$name.hevc" -pix_fmt p010le -f framehash -hash sha256 "$name.ref"
}
generate wp 640x368 36 'wpp=0:weightp=1:weightb=1' 'fade=in:0:28'
generate wpp 1280x720 48 'wpp=1:weightp=0:weightb=0' null
generate mix 1920x1080 36 'wpp=1:weightp=1:weightb=1' 'fade=out:4:28'
generate main4k 3840x2160 8 'wpp=1' null
generate slices 1920x1080 24 'wpp=1:slices=8:scaling-list=default:weightp=1:weightb=1' null
