#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run inside the private build output. GPU transcode and pixel readback
# are separate invocations so the validation download is never counted as VPP.
set -euo pipefail
umask 077
[[ $# == 2 || $# == 3 ]] || { echo "Usage: $0 h264-dir hevc-dir [pq-dir]" >&2;exit 2; }
[[ ! -e /dev/dxg && ! -e /sys/class/misc/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
d=$(mktemp -d "$PWD/scale-XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
export TMPDIR="$d" TMP="$d" TEMP="$d"
ff=(timeout -k 3 120 "${FFMPEG:-ffmpeg}" -nostdin -xerror -v error -y)
hw=("${ff[@]}" -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi)
test_scale() {
  local clip=$1 sw=$2 sh=$3 dw=$4 dh=$5 frames=$6 mode=$7 fmt=$8
  local input=nv12 ib=1 ob=1 filter=default
  local -a metadata=()
  [[ $clip != *.hevc ]] || { input=p010le; ib=2; }
  [[ $fmt == nv12 ]] || ob=2
  [[ $mode != nearest ]] || filter=fast
  local vf="scale_vaapi=w=$dw:h=$dh:mode=$filter:format=$fmt"
  if [[ $mode == pq709 || $mode == hlg709 ]]; then
    # Raw NV12 has no color tags. Match the coded stream so swscale cannot
    # insert an implicit color conversion into the PSNR comparison.
    metadata=(-colorspace bt709 -color_range tv -color_primaries bt709 -color_trc bt709)
    vf="scale_vaapi=w=$dw:h=$dh:format=nv12:out_color_matrix=bt709:out_color_transfer=bt709:out_color_primaries=bt709:out_range=limited"
  fi
  echo "${clip##*/} ${sw}x$sh -> ${dw}x$dh $mode $fmt"
  "${ff[@]}" -i "$clip" -pix_fmt "$input" -f rawvideo "$d/src"
  "${hw[@]}" -v info -i "$clip" -vf "$vf,hwdownload,format=$fmt" -pix_fmt "$fmt" -f rawvideo "$d/dst" \
    2>"$d/scale.log" || { tail -12 "$d/scale.log"; return 1; }
  grep -q "native-VA scale frames=$frames .*mode=$mode" "$d/scale.log"
  if [[ $clip == */pq.hevc && $fmt == p010le ]]; then
    grep -q "Video: rawvideo.*p010le(tv, bt2020nc/bt2020/smpte2084" "$d/scale.log"
    echo "P010 output retains BT.2020 PQ"
  fi
  if [[ $mode == pq709 || $mode == hlg709 ]]; then
    local -a curve=()
    if [[ $mode == hlg709 ]]; then curve=(hlg); fi
    ./check-pq "$sw" "$sh" "$dw" "$dh" "$frames" "$d/src" "$d/dst" "${curve[@]}"
  else
    ./check-scale "$sw" "$sh" "$dw" "$dh" "$ib" "$ob" "$mode" "$d/src" "$d/dst"
  fi
  if [[ $fmt == nv12 ]]; then
    "${hw[@]}" -i "$clip" -vf "$vf" -an -c:v h264_vaapi -profile:v high -low_power 1 \
      -rc_mode CQP -qp 24 -bf 0 -g 6 -async_depth 1 "$d/transcode.264" 2>"$d/va.log" ||
      { tail -14 "$d/va.log";return 1; }
    grep -q "native-VA scale frames=$frames .*mode=$mode" "$d/va.log"
    grep -q "native-VA AVC encoded=$frames " "$d/va.log"
    grep -q 'native-video completed=.* downloads=0$' "$d/va.log"
    if [[ $mode == pq709 || $mode == hlg709 ]]; then
      "${ff[@]}" -v info -i "$d/transcode.264" -frames:v 1 -f null - 2>"$d/meta"
      grep -q 'yuv420p(tv, bt709' "$d/meta" || { grep 'Stream #' "$d/meta";return 1; }
      echo 'SPS limited BT.709'
    fi
    "${ff[@]}" -f rawvideo -pix_fmt nv12 -s "${dw}x$dh" -r 24 "${metadata[@]}" -i "$d/dst" \
      -r 24 -i "$d/transcode.264" -filter_complex "[0:v][1:v]psnr=stats_file=$d/psnr:shortest=1" -f null -
    python3 -B - "$d/psnr" "$frames" <<'PY'
import sys
v = [float(x.split("psnr_avg:")[1].split()[0]) for x in open(sys.argv[1])]
print(f"transcoded={len(v)} downloads=0 min_psnr={min(v):.2f}")
if len(v) != int(sys.argv[2]) or not all(n >= 35 for n in v):
    sys.exit(1)
PY
  fi
}
test_scale "$1/b1.264" 320 192 160 96 12 linear nv12
test_scale "$1/b1.264" 320 192 320 192 12 linear p010le
test_scale "$1/b1.264" 320 192 400 240 12 linear p010le
for dir in clock cclock clock_flip cclock_flip; do
  "${hw[@]}" -i "$1/b1.264" -vf "transpose_vaapi=dir=$dir,hwdownload,format=nv12" -f rawvideo "$d/dst"
  "${ff[@]}" -i "$1/b1.264" -vf "transpose=dir=$dir,format=nv12" -f rawvideo "$d/ref"
  cmp "$d/dst" "$d/ref"
  echo "transpose $dir exact"
done
test_scale "$1/m1.264" 640 360 448 252 24 nearest nv12
test_scale "$2/p10.hevc" 320 192 512 288 12 linear nv12
test_scale "$2/b10.hevc" 640 360 432 244 24 nearest p010le
test_scale "$2/b10.hevc" 640 360 432 244 24 linear p010le
test_scale "$2/hd10.hevc" 1280 720 854 480 36 linear nv12
test_scale "$2/f10.hevc" 1920 1080 1366 768 12 linear nv12
test_scale "$2/f10.hevc" 1920 1080 1280 720 12 linear nv12
test_scale "$2/u10.hevc" 3840 2160 1920 1080 4 linear nv12

if [[ $# == 3 ]]; then
  test_scale "$3/pq.hevc" 640 360 320 180 12 pq709 nv12
  test_scale "$3/pq.hevc" 640 360 640 360 12 pq709 nv12
  test_scale "$3/pqu.hevc" 3840 2160 1920 1080 4 pq709 nv12
  test_scale "$3/pq.hevc" 640 360 448 252 12 nearest p010le
  test_scale "$3/hlg.hevc" 640 360 320 180 12 hlg709 nv12
  test_scale "$3/hlg.hevc" 640 360 640 360 12 hlg709 nv12
  test_scale "$3/hlgu.hevc" 3840 2160 1920 1080 4 hlg709 nv12
  # Unchanged PQ metadata does not request SDR. Never discard the PQ tag
  # and merely truncate Main 10 into an 8-bit SDR-looking surface.
  if "${hw[@]}" -i "$3/pq.hevc" -vf 'scale_vaapi=format=nv12' -f null - 2>"$d/invalid"; then
    exit 1
  fi
  grep -q 'native-VA scale frames=0 ' "$d/invalid"
  echo 'unconverted PQ -> NV12 rejected'
fi
