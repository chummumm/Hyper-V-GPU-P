#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run from the native build directory with the AVC or Main 10 streams from samples.sh or hevc-samples.sh.
set -euo pipefail
umask 077
[[ $# == 3 ]] || { echo "Usage: $0 clip.264|clip.hevc frames gop" >&2; exit 2; }
clip=$(realpath -e "$1")
n=$2 gop=$3
case "$clip" in
  *.264) profile=main fmt=nv12 ;;
  *.hevc) profile=main10 fmt=p010le ;;
  *) exit 2 ;;
esac
[[ $n =~ ^[1-9][0-9]*$ && $gop =~ ^[1-9][0-9]*$ ]]
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
scratch=$(mktemp -d "$PWD/hevc-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TMP="$scratch" TEMP="$scratch"
ff=(timeout -k 3 120 "${FFMPEG:-ffmpeg}" -nostdin -hide_banner -v error -xerror)
hw=(-hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi)
echo "frames=$n gop=$gop"
"${ff[@]}" "${hw[@]}" -i "$clip" -fps_mode passthrough -an -c:v hevc_vaapi \
  -profile:v "$profile" -low_power 1 -rc_mode CQP -qp 24 -bf 0 -g "$gop" -async_depth 1 \
  "$scratch/out.hevc" 2>"$scratch/log" || { tail -20 "$scratch/log"; exit 1; }
keys=$(((n+gop-1)/gop))
grep "native-VA HEVC encoded=$n IDR=$keys GPB=$((n-keys))$" "$scratch/log"
grep "native-video completed=$n .* downloads=0$" "$scratch/log"
# Two independent decoders. Hash the same linear output bytes for every frame.
for pass in sw hw; do
  opts=() filters=()
  if [[ $pass == hw ]]; then
    opts=("${hw[@]}")
    filters=(-vf hwdownload,format="$fmt")
  fi
  "${ff[@]}" "${opts[@]}" -i "$scratch/out.hevc" "${filters[@]}" -fps_mode passthrough \
    -pix_fmt "$fmt" -f framehash -hash sha256 "$scratch/$pass.txt" 2>"$scratch/$pass.log" ||
    { tail -20 "$scratch/$pass.log"; exit 1; }
  awk -F, '!/^#/ {print $5,$6}' "$scratch/$pass.txt" >"$scratch/$pass.hash"
done
grep "native-video completed=$n .* downloads=$n$" "$scratch/hw.log"
[[ $(wc -l <"$scratch/sw.hash") == "$n" ]]
cmp "$scratch/sw.hash" "$scratch/hw.hash"
# The VA encoder is lossy. Compare its output against decoded source pixels.
"${ff[@]}" -r 24 -i "$clip" -r 24 -i "$scratch/out.hevc" \
  -filter_complex "[0:v][1:v]psnr=stats_file=$scratch/psnr:shortest=1" -f null -
python3 -B - "$scratch/psnr" "$n" <<'PY'
import sys
psnr = [float(line.split('psnr_avg:')[1].split()[0]) for line in open(sys.argv[1])]
if len(psnr) != int(sys.argv[2]) or not all(v >= 35 for v in psnr):
    sys.exit(f'frames={len(psnr)} worst={min(psnr, default=0)}')
print(f'pixels=matched frames={len(psnr)} min-PSNR={min(psnr):.2f}')
PY
