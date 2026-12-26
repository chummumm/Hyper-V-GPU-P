#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Pass the 320x192, 12 frame b1.264 produced by samples.sh.
set -euo pipefail
umask 077
[[ $# == 1 ]] || { echo "Usage: $0 b1.264" >&2; exit 2; }
clip=$(realpath -e "$1")
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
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

# Exercise P010 without lossy encoding. Supply already premultiplied BGRA so
# the reference is independent of FFmpeg's 8-bit premultiply rounding.
python3 -B - "$scratch" "${ff[@]}" <<'PY'
from array import array
from pathlib import Path
import subprocess
import sys

scratch = Path(sys.argv[1])
n = 320 * 192
stride = n * 3 // 2
src = array('H', ((64 + i*53 % 877) << 6 for i in range(n)))
src.extend((64 + i*37 % 897) << 6 for i in range(n//2))
colors = [(0,0,0,0), (1,1,1,255), (0,0,0,255), (1,0,0,255),
          (0,1,0,255), (0,0,1,255), (1,1,1,128), (0,0,1,128)]
(scratch/'base').write_bytes(src.tobytes() * len(colors))
with (scratch/'sub').open('wb') as sub:
    # Move and shrink the caption, including non-overlapping rectangles.
    rows = [(0,0), (0,192), (36,110), (144,188), (2,34), (16,64), (0,72), (24,192)]
    for (r,g,b,a), (first,end) in zip(colors, rows):
        pixel = bytes((b*a, g*a, r*a, a))
        sub.write(bytes(1280 * first))
        sub.write((bytes(320) + pixel*160 + bytes(320)) * (end-first))
        sub.write(bytes(1280 * (192-end)))

def pq(x):
    t = (x * .0203)**(2610/16384)
    return ((3424/4096 + 2413/128*t) / (1 + 2392/128*t))**(2523/32)

def reference(r, g, b, trc):
    import math
    def hlg(x):
        return math.sqrt(3*x) if x <= 1/12 else .17883277*math.log(12*x-.28466892)+.55991073
    kr, kb = .2126, .0722
    if trc != 'bt709':
        kr, kb = .2627, .0593
        r, g, b = (.627404*r + .329283*g + .043313*b,
                   .069097*r + .919540*g + .011363*b,
                   .016391*r + .088013*g + .895596*b)
        if trc == 'arib-std-b67':
            y = kr*r + (1-kr-kb)*g + kb*b
            gain = .203 * (.203*y)**(-1/6) if y else 0
            r, g, b = [hlg(x*gain) for x in (r,g,b)]
        else:
            r, g, b = [pq(x) for x in (r,g,b)]
    y = kr*r + (1-kr-kb)*g + kb*b
    return 64+876*y, 512+448*(b-y)/(1-kb), 512+448*(r-y)/(1-kr)

for primaries, trc, matrix in [('bt709','bt709','bt709'), ('bt2020','smpte2084','bt2020nc'), ('bt2020','arib-std-b67','bt2020nc')]:
    cmd = sys.argv[2:] + [
        '-init_hw_device', 'vaapi=va:/dev/dri/renderD128', '-filter_hw_device', 'va',
        '-f', 'rawvideo', '-pix_fmt', 'p010le', '-s', '320x192', '-r', '24',
        '-color_range', 'tv', '-color_primaries', primaries, '-color_trc', trc,
        '-colorspace', matrix, '-i', str(scratch/'base'),
        '-f', 'rawvideo', '-pix_fmt', 'bgra', '-s', '320x192', '-r', '24', '-i', str(scratch/'sub'),
        '-filter_complex', '[0:v]hwupload[v];[1:v]hwupload[s];[v][s]overlay_vaapi,hwdownload,format=p010le',
        '-pix_fmt', 'p010le', '-f', 'rawvideo', 'pipe:1']
    dst = array('H', subprocess.check_output(cmd))
    if len(dst) != stride*len(colors) or any(x & 63 for x in dst):
        sys.exit(f'{trc}: invalid P010 size or padding')
    peak = 0
    for i, (r,g,b,a) in enumerate(colors):
        color = reference(r, g, b, trc)
        for j, base in enumerate(src):
            actual = dst[i*stride+j]
            row = j//320 if j < n else 2*((j-n)//320)
            if not a or not (80 <= j%320 < 240 and rows[i][0] <= row < rows[i][1]):
                if actual != base:
                    sys.exit(f'{trc}: transparent mismatch frame={i} index={j}')
                continue
            value = (base >> 6)*(1-a/255) + color[0 if j<n else 1+j%2]*(a/255)
            peak = max(peak, abs(round(value)-(actual >> 6)))
    if peak > 1:
        sys.exit(f'{trc}: peak={peak}')
    print(f'P010 {trc} frames={len(colors)} transparent=exact peak={peak}')
PY

# With multiple packet buffers the next VPP frame can run while VDEnc
# reads the preceding frame. The bitstream and the final packet must agree.
for depth in 1 2 4; do
  "${ff[@]}" -init_hw_device vaapi=va:/dev/dri/renderD128 -filter_hw_device va \
    -f rawvideo -pix_fmt p010le -s 320x192 -r 24 -color_range tv \
    -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc -i "$scratch/base" \
    -f rawvideo -pix_fmt bgra -s 320x192 -r 24 -i "$scratch/sub" \
    -filter_complex '[0:v]hwupload[v];[1:v]hwupload[s];[v][s]overlay_vaapi' \
    -an -c:v hevc_vaapi -profile:v main10 -low_power 1 -rc_mode CQP -qp 24 \
    -g 4 -bf 0 -async_depth "$depth" -f hevc "$scratch/out-$depth.hevc" 2>"$scratch/enc.log" ||
    { tail -10 "$scratch/enc.log"; exit 1; }
  grep -q 'native-VA HEVC encoded=8 IDR=2 GPB=6$' "$scratch/enc.log"
  cmp "$scratch/out-1.hevc" "$scratch/out-$depth.hevc"
done
"${ff[@]}" -i "$scratch/out-1.hevc" -pix_fmt yuv420p10le -f rawvideo "$scratch/decoded"
[[ $(stat -c %s "$scratch/decoded") == $((320*192*3*8)) ]]
echo 'HEVC Main10 async_depth=1,2,4 bitstreams=identical frames=8'
