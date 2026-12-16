#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 NEW-directory" >&2;exit 2; }
mkdir -- "$1"
cd "$1"
for codec in vpx-vp9 aom-av1; do
  for suffix in '' 10; do
    fmt=yuv420p
    ref=nv12
    [[ -z $suffix ]] || { fmt=yuv420p10le;ref=p010le; }
    for res in 640x360 1280x720 1920x1080 3840x2160; do
      label="$res-$codec$suffix"
      args=(-deadline realtime -cpu-used 7)
      [[ $codec != aom-av1 ]] || args=(-cpu-used 8 -tiles 1x1)
      count=12
      case $res in
        640x360) count=48;;
        1280x720) count=24;;
        3840x2160) count=4;;
      esac
      ffmpeg -nostdin -v error -f lavfi -i "testsrc2=size=$res:rate=24,format=$fmt" \
        -frames:v "$count" -c:v "lib$codec" "${args[@]}" -g 9 -pix_fmt "$fmt" "$label.mkv"
      ffmpeg -nostdin -v error -i "$label.mkv" -pix_fmt "$ref" -f framehash -hash sha256 "$label.hash"
      echo "$label done"
    done
  done
done
