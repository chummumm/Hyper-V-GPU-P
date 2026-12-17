#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
umask 077
test $# -eq 1 && mkdir -p "$1" && cd "$1" || exit 2
for item in '640x360 12 pq.hevc' '3840x2160 4 pqu.hevc';do
  set -- $item
  for trc in smpte2084 arib-std-b67; do
    file=$3 transfer=16
    if [[ $trc == arib-std-b67 ]]; then file=${3/pq/hlg}; transfer=18; fi
    "${FFMPEG:-ffmpeg}" -nostdin -v error -xerror -f lavfi -i "testsrc2=size=$1:rate=24,format=yuv420p10le" -frames:v "$2" -pix_fmt yuv420p10le -color_primaries bt2020 -color_trc "$trc" -colorspace bt2020nc -color_range tv -c:v libx265 -profile:v main10 -preset veryfast -x265-params "log-level=error:keyint=12:scenecut=0:repeat-headers=1:weightp=0:weightb=0:wpp=0:slices=1:ref=1:bframes=0:colorprim=9:transfer=$transfer:colormatrix=9" -f hevc "$file"
  done
done
