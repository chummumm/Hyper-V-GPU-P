#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run on a private disk with a driver directory containing accelp_drv_video.so.
set -euo pipefail
umask 077
lib=$(realpath -e "${1:-/opt/accelp/lib}")
[[ -f "$lib/accelp_drv_video.so" && -c /dev/dri/renderD128 ]]
d=$(mktemp -d "$PWD/pipeline-XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
export TMPDIR="$d" TMP="$d" TEMP="$d"
export LIBVA_DRIVERS_PATH="$lib" LIBVA_DRIVER_NAME=accelp GPUP_TRACE_PIPELINE=1
export LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
unset GPUP_SERIAL_VIDEO GPUP_DECODE_DEPTH GPUP_ENCODE_DEPTH GPUP_SEPARATE_DEVICES
unset GPUP_CPU_WAIT GPUP_VPP_DEPTH
ff=(timeout -k 4 90 "${FFMPEG:-ffmpeg}" -v error -xerror -nostdin -hide_banner -nostats)
"${ff[@]}" -f lavfi -i testsrc2=size=1280x720:rate=24 -frames:v 72 -pix_fmt yuv420p -c:v libx264 \
  -preset veryfast -x264-params 'keyint=24:min-keyint=24:weightp=0:ref=2:bframes=2:scenecut=0' "$d/in.mkv"
for codec in h264 hevc av1 vp9; do
  for mode in cqp cbr; do
    opt=(-qp 24)
    if [[ $codec == vp9 ]]; then opt=(-global_quality 95); fi
    if [[ $mode == cbr ]]; then opt=(-b:v 4M -maxrate 4M -bufsize 8M -rc_mode CBR); fi
    for depth in 1 2 4; do
      if [[ $depth == 1 ]]; then
        export GPUP_SERIAL_VIDEO=1 GPUP_SEPARATE_DEVICES=1
      else
        unset GPUP_SERIAL_VIDEO GPUP_SEPARATE_DEVICES
      fi
      p="$d/$codec-$mode-$depth"
      "${ff[@]}" -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
        -i "$d/in.mkv" -vf scale_vaapi=w=960:h=544:format=nv12 -an -c:v "${codec}_vaapi" \
        -low_power 1 "${opt[@]}" -g 24 -bf 0 -async_depth "$depth" -fps_mode passthrough "$p.mkv" \
        2>"$p.log" || { tail -10 "$p.log"; exit 1; }
      grep -q 'native-video completed=72 .* downloads=0$' "$p.log"
      grep -q 'native-VA .* encoded=72 ' "$p.log"
      grep -q 'native-VA fences .* rejected=0 ' "$p.log"
      if [[ $depth == 1 ]]; then
        grep -q 'pipeline decode=0 vpp=0 encode=0 ' "$p.log"
      else
        grep -q 'pipeline decode=72 vpp=72 encode=72 ' "$p.log"
        grep -q 'native-VA scale frames=72 imports=0 ' "$p.log"
        # FFmpeg can close VPP before draining its last output surfaces.
        # Those PRIME buffers live on, but their old bindings do not.
        awk -F '[ =]' '
          /^VDEnc imports=/ { ok=($9>0 && $7==0 && $3+$5+$9==72) }
          END { exit !ok }' "$p.log"
        grep -Eq 'native-VA decode depth=[2-4] ' "$p.log"
        if [[ $mode == cbr || $codec == av1 || $codec == vp9 ]]; then
          grep -q 'native-VA encode depth=1 ' "$p.log"
        elif [[ $depth == 4 ]]; then
          grep -q 'native-VA encode depth=2 ' "$p.log"
        fi
      fi
      "${ff[@]}" -i "$p.mkv" -map 0:v:0 -c copy -f hash -hash sha256 "$p.sha"
      if [[ $depth != 1 ]]; then cmp "$d/$codec-$mode-1.sha" "$p.sha"; fi
      "${ff[@]}" -i "$p.mkv" -an -fps_mode passthrough -f framehash "$p.frames"
      test "$(grep -c '^0,' "$p.frames")" -eq 72
      echo "$codec $mode depth=$depth $(grep 'native-VA pipeline' "$p.log") $(grep 'native-VA fences' "$p.log")"
    done
  done
done
