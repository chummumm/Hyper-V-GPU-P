#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Use a private, disk-backed working directory. INPUT should have 24 or more
# 1280x720 H.264 frames. REF must include software decoders and pixfmt conversion.
set -euo pipefail
ff=${FFMPEG:-ffmpeg}
ref=${REF:-ffmpeg}
node=${NODE:-/dev/dri/renderD128}
input=${1:?Pass a 720p AVC input file}
[[ -c "$node" && -r "$input" && -f "$input" ]]
d=$(mktemp -d "$PWD/roundtrip.XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
for codec in h264 hevc av1 vp9; do
  for pix in nv12 p010le; do
    if [[ $pix == p010le && $codec != hevc && $codec != av1 ]]; then continue; fi
    flags=(-qp 24)
    if [[ $codec == av1 || $codec == vp9 ]]; then flags=(-global_quality 95); fi
    file=$d/$codec-$pix.mkv
    "$ff" -v error -nostdin -xerror -init_hw_device "vaapi=g:$node" -filter_hw_device g \
      -i "$input" -map 0:v:0 -an -frames:v 24 -vf "format=$pix,hwupload" \
      -c:v "${codec}_vaapi" -low_power 1 "${flags[@]}" -bf 0 -g 12 -async_depth 1 "$file"
    "$ff" -v error -nostdin -xerror -hwaccel vaapi -hwaccel_device "$node" \
      -hwaccel_output_format vaapi -i "$file" -map 0:v:0 -an \
      -vf "hwdownload,format=$pix" -pix_fmt "$pix" -f rawvideo "$d/device"
    "$ref" -v error -nostdin -xerror -hwaccel none -i "$file" -map 0:v:0 -an \
      -pix_fmt "$pix" -f rawvideo "$d/reference"
    bytes=$((24 * 1280 * 720 * 3 / 2))
    if [[ $pix == p010le ]]; then bytes=$((2*bytes)); fi
    [[ $(stat -c %s "$d/device") == "$bytes" ]]
    cmp "$d/device" "$d/reference"
    rm -- "$d/device" "$d/reference"
    echo "$codec $pix verified"
  done
done
