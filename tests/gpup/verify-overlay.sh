#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pass the 320x192, 12 frame b1.264 produced by samples.sh.
set -euo pipefail
umask 077
[[ $# == 1 ]] || { echo "Usage: $0 b1.264" >&2; exit 2; }
clip=$(realpath -e "$1")
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=gpup
scratch=$(mktemp -d "$PWD/overlay-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TMP="$scratch" TEMP="$scratch"
ff=(timeout -k 3 120 "${FFMPEG:-ffmpeg}" -nostdin -hide_banner -v error -xerror)
python3 -B - "$scratch/src.bgra" <<'PY'
import sys
with open(sys.argv[1], 'wb') as out:
    for color in [(0,0,0,0),(0,0,255,255),(255,0,0,128),(0,255,0,255)]*3:
        out.write((bytes(4)*80 + bytes(color)*160 + bytes(4)*80)*192)
PY
"${ff[@]}" -i "$clip" -pix_fmt nv12 -f rawvideo "$scratch/ref"
"${ff[@]}" -init_hw_device vaapi=va:/dev/dri/renderD128 -filter_hw_device va \
  -hwaccel vaapi -hwaccel_device va -hwaccel_output_format vaapi -i "$clip" \
  -f rawvideo -pix_fmt bgra -s 320x192 -r 24 -i "$scratch/src.bgra" \
  -filter_complex '[1:v]format=gbrap,premultiply=inplace=1,format=bgra,hwupload[sub];[0:v][sub]overlay_vaapi,hwdownload,format=nv12' \
  -pix_fmt nv12 -f rawvideo "$scratch/dst" 2>"$scratch/log" ||
  { tail -10 "$scratch/log"; exit 1; }
grep 'native-VA overlay frames=12$' "$scratch/log"
python3 -B - "$scratch/ref" "$scratch/dst" <<'PY'
from pathlib import Path
import sys
src, dst = (Path(p).read_bytes() for p in sys.argv[1:])
y = 320*192
n = y*3//2
if len(src) != len(dst) or len(src) != n*12:
    sys.exit('invalid frame size or count')
peak = 0
for i, (r,g,b,a) in enumerate([(0,0,0,0),(1,0,0,255),(0,0,1,128),(0,1,0,255)]*3):
    base = i*n
    luma = .2126*r + .7152*g + .0722*b
    color = (16 + 219*luma, 128 + 112*(b-luma)/.9278, 128 + 112*(r-luma)/.7874)
    for j in range(n):
        value = src[base+j]
        if a and 80 <= j%320 < 240:
            value += (color[0 if j<y else 1+j%2] - value) * a/255
        elif value != dst[base+j]:
            sys.exit(f'transparent mismatch frame={i} index={j}')
        peak = max(peak, abs(round(value)-dst[base+j]))
if peak > 1:
    sys.exit(f'peak={peak}')
print(f'frames=12 transparent=exact peak={peak}')
PY
