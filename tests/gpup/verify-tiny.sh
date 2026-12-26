#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run from the build output with samples.sh and hevc-samples.sh inputs.
set -euo pipefail
umask 077
[[ $# == 2 ]] || { echo "Usage: $0 H264-dir HEVC-dir" >&2; exit 2; }
avc=$(realpath -e "$1")
hevc=$(realpath -e "$2")
[[ ! -e /dev/dxg && -c /dev/dri/renderD128 ]]
[[ $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
export LIBVA_DRIVER_NAME=accelp LIBVA_DRIVERS_PATH="$PWD"
ff=(timeout -k 3 120 "${FFMPEG:-ffmpeg}" -v error -nostdin -hide_banner -y -xerror)
hw=(-hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi)
scratch=$(mktemp -d "$PWD/tiny-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TMP="$scratch" TEMP="$scratch"
cd "$scratch"
test_size() {
  local dims=$1 clip=$2 frames=$3 gop=$4
  local profile=main pix=nv12 fmt=nv12
  if [[ $clip == *.hevc ]]; then profile=main10; pix=p010le; fmt=p010; fi
  local vf="scale_vaapi=w=${dims%x*}:h=${dims#*x}:format=$fmt"
  "${ff[@]}" "${hw[@]}" -i "$clip" -vf "$vf" -an -c:v hevc_vaapi -profile:v "$profile" \
     -low_power 1 -rc_mode CQP -qp 24 -bf 0 -g "$gop" -async_depth 1 output.mp4 2>encode.log ||
     { tail -10 encode.log; return 1; }
  local keys=$(((frames+gop-1)/gop))
  grep -q "encoded=$frames IDR=$keys GPB=$((frames-keys))$" encode.log
  grep -q "completed=$frames .*downloads=0$" encode.log
  "${ff[@]}" -v info -i output.mp4 -c copy -f null - 2>meta
  grep -Eq "Video: hevc .* $dims([ ,]|$)" meta
  "${ff[@]}" "${hw[@]}" -i "$clip" -vf "$vf,hwdownload,format=$pix" -pix_fmt "$pix" -f rawvideo ref 2>ref.log
  "${ff[@]}" -f rawvideo -s "$dims" -pix_fmt "$pix" -r 24 -i ref -r 24 -i output.mp4 \
      -filter_complex '[0:v][1:v]psnr=stats_file=stats:shortest=1' -f null -
  "${ff[@]}" -i output.mp4 -pix_fmt "$pix" -f rawvideo sw
  "${ff[@]}" "${hw[@]}" -i output.mp4 -vf "hwdownload,format=$pix" -pix_fmt "$pix" -f rawvideo hw 2>hw.log
  grep -q "completed=$frames .*downloads=$frames$" hw.log
  cmp sw hw
  echo -n "$dims $profile "
  awk -F'psnr_avg:' -v frames="$frames" '{v=$2+0; if(NR==1||v<m)m=v}
    END{print "matched",NR,"min-PSNR",m; if(NR!=frames || m<35)exit 1}' stats
}
test_size 128x64 "$avc/long.264" 240 24
test_size 320x64 "$avc/long.264" 240 24
test_size 130x64 "$avc/b1.264" 12 6
test_size 128x64 "$hevc/p10.hevc" 12 6
test_size 854x64 "$hevc/p10.hevc" 12 6
test_size 128x66 "$avc/b1.264" 12 6
