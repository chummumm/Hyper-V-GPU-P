#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
umask 077
test $# -eq 1 && mkdir -p "$1" && cd "$1" || exit 2
for item in '640x360 12 pq.hevc' '3840x2160 4 pqu.hevc';do
  set -- $item
  "${FFMPEG:-ffmpeg}" -nostdin -v error -xerror -f lavfi -i "testsrc2=size=$1:rate=24,format=yuv420p10le" -frames:v "$2" -pix_fmt yuv420p10le -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc -color_range tv -c:v libx265 -profile:v main10 -preset veryfast -x265-params "log-level=error:keyint=12:scenecut=0:repeat-headers=1:weightp=0:weightb=0:wpp=0:slices=1:ref=1:bframes=0:colorprim=9:transfer=16:colormatrix=9" -f hevc "$3"
done
