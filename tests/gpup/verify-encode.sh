#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run in the private native build directory. Source pixels stay on the GPU
# in the PRIME pass. The separate CPU control generates reference pixels.
set -euo pipefail
umask 077
[[ $# == 5 || $# == 6 ]] || { echo "Usage: $0 video width height frames gop [software.nv12]" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
clip=$(realpath -e "$1")
w=$2 h=$3 n=$4 gop=$5
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
export PYTHONDONTWRITEBYTECODE=1
scratch=$(mktemp -d "$PWD/encode-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TMP="$scratch" TEMP="$scratch"
ff=${FFMPEG:-ffmpeg}
encode=(timeout -k 3 120 python3 "$here/encode.py" "$w" "$h" 24 "$gop" "$n")
echo "input=${clip##*/} ${w}x$h frames=$n gop=$gop"
"${encode[@]}" "$clip" >"$scratch/prime.264" 2>"$scratch/prime.log" || { tail -15 "$scratch/prime.log"; exit 1; }
grep -E 'native-video completed=.* downloads=0$' "$scratch/prime.log"
grep 'VDEnc imports=' "$scratch/prime.log"
if [[ $# == 6 ]]; then
  ref=$(realpath -e "$6")
else
  ref="$scratch/ref.raw"
  "$ff" -nostdin -v error -xerror -i "$clip" -frames:v "$n" -pix_fmt nv12 -f rawvideo "$ref"
fi
[[ $(stat -c %s "$ref") == $((w*h*3*n/2)) ]]
"${encode[@]}" <"$ref" >"$scratch/upload.264"
if cmp -s "$scratch/prime.264" "$scratch/upload.264"; then
  echo 'bitstream=identical'
else
  echo 'bitstream=different' >&2
  exit 1
fi
opts=()
[[ $clip != *av1* ]] || opts=(-c:v av1)
timeout -k 3 120 "$ff" -nostdin -v error -xerror -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 \
  -hwaccel_output_format vaapi "${opts[@]}" -i "$clip" -frames:v "$n" -an \
  -c:v h264_vaapi -profile:v high -low_power 1 -rc_mode CQP -qp 24 -bf 0 -g "$gop" -async_depth 1 \
  "$scratch/va.264" 2>"$scratch/va.log" || { tail -16 "$scratch/va.log";exit 1; }
grep 'native-video completed=.* downloads=0$' "$scratch/va.log"
grep 'VDEnc imports=' "$scratch/va.log"
grep "native-VA AVC encoded=$n IDR=$(((n+gop-1)/gop)) P=$((n-(n+gop-1)/gop))$" "$scratch/va.log"
if cmp -s "$scratch/prime.264" "$scratch/va.264"; then
  echo 'VA-vs-PRIME=identical'
else
  # The VA application can supply its own SPS/PPS, level, VUI and SEI.
  # Keep byte identity mandatory above for two runs of the same API.
  # Compare all reconstructed pictures across different header producers.
  for mode in prime va; do
    "$ff" -nostdin -v error -xerror -i "$scratch/$mode.264" -an -fps_mode passthrough \
      -pix_fmt nv12 -f framehash -hash sha256 "$scratch/$mode.hash"
    awk -F, '!/^#/ {print $5, $6}' "$scratch/$mode.hash" >"$scratch/$mode.pixels"
    [[ $(wc -l <"$scratch/$mode.pixels") == "$n" ]]
  done
  cmp "$scratch/prime.pixels" "$scratch/va.pixels"
  echo 'VA-vs-PRIME=different bitstreams, identical reconstructed pictures'
fi
for mode in prime upload va; do
  "$ff" -nostdin -v error -xerror -i "$scratch/$mode.264" -f null -
  "$ff" -nostdin -v error -xerror -f rawvideo -pix_fmt nv12 -s "${w}x$h" -r 24 -i "$ref" \
    -r 24 -i "$scratch/$mode.264" -filter_complex "[0:v][1:v]psnr=stats_file=$scratch/psnr.txt:shortest=1" \
    -f null -
  python3 - "$scratch/psnr.txt" "$mode" "$n" <<'PY'
import sys
values = [float(line.split('psnr_avg:')[1].split()[0]) for line in open(sys.argv[1])]
if len(values) != int(sys.argv[3]) or not all(v >= 35 for v in values):
    sys.exit(f'{sys.argv[2]} frames={len(values)} worst={min(values, default=0)}')
print(f'{sys.argv[2]} frames={len(values)} min-PSNR={min(values):.2f}')
PY
done
