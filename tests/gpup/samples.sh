#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
[[ $# == 1 ]] || { echo 'Usage: samples.sh NEW-directory' >&2; exit 2; }
mkdir "$1"
cd "$1"
ffmpeg -nostdin -loglevel error -f lavfi -i testsrc2=size=128x64:rate=24 -frames:v 1 \
 -pix_fmt yuv420p -c:v libx264 -profile:v baseline -preset ultrafast -qp 24 \
 -x264-params 'keyint=1:scenecut=0:slices=1:repeat-headers=1' -f h264 t0.264
ffmpeg -nostdin -loglevel error -i t0.264 -pix_fmt nv12 -f framehash -hash sha256 t0.ref
gen() {
 local name=$1 size=$2 profile=$3 n=$4 extra=$5
 ffmpeg -nostdin -loglevel error -f lavfi -i "testsrc2=size=$size:rate=24" -frames:v "$n" -pix_fmt yuv420p -c:v libx264 -profile:v "$profile" -preset veryfast -qp 24 -x264-params "keyint=24:min-keyint=24:scenecut=0:slices=1:repeat-headers=1:weightp=0:ref=1:bframes=0:$extra" -y -f h264 "$name.264"
 ffmpeg -nostdin -loglevel error -i "$name.264" -pix_fmt nv12 -f framehash -hash sha256 -y "$name.ref"
 ffprobe -loglevel error -show_entries frame=pict_type -of csv=p=0 "$name.264" | grep -oE '[IPB]' |sort|uniq -c
}
gen b1 320x192 baseline 12 'cabac=0'
gen b2 1280x720 baseline 48 'cabac=0'
gen m1 640x360 main 24 'cabac=1'
gen h1 1920x1080 high 24 'cabac=1:8x8dct=1:bframes=2:b-pyramid=none:ref=2'
gen s1 960x540 high 36 'slices=4:cabac=1:8x8dct=1:bframes=3:ref=3:weightp=2'
gen u1 3840x2160 high 12 'cabac=1:8x8dct=1:bframes=2:b-pyramid=none:ref=2'
gen long 1280x720 high 240 'cabac=1:8x8dct=1:weightp=2:ref=3:bframes=3:slices=4'
ffmpeg -nostdin -loglevel error -f lavfi -i testsrc2=size=960x544:rate=24 -frames:v 1 -pix_fmt yuv420p -c:v libx264 -profile:v high -preset veryfast -qp 24 -x264-params 'slices=17:repeat-headers=1' -y -f h264 reject.264
python3 - <<'PY'
from pathlib import Path
import re
s=re.split(rb'\x00\x00\x00?\x01',Path('reject.264').read_bytes())
assert sum(1 for x in s if x and (x[0]&31)==5)==17
PY
