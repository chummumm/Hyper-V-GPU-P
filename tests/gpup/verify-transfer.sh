#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Compare linear -> Tile4 -> linear with software decoding, including padding.
set -euo pipefail
umask 077
[[ $# == 2 && ! -e /dev/dxg && -c /dev/dri/renderD128 && -r ./accelp_drv_video.so ]]
scratch=$(mktemp -d "$PWD/transfer-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TMP="$scratch" TEMP="$scratch"
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
ff=(timeout -k 3 120 "${FFMPEG:-ffmpeg}" -v error -nostdin -xerror -y)
for clip in "$1"/{b1,long,h1,u1}.264 "$2"/{p10,hd10,f10,u10}.hevc;do
  fmt=nv12
  if [[ $clip == *.hevc ]];then fmt=p010le;fi
  out=(-an -frames:v 12 -pix_fmt "$fmt" -f framehash -hash sha256)
  "${ff[@]}" -i "$clip" "${out[@]}" "$scratch/sw"
  "${ff[@]}" -init_hw_device vaapi=va:/dev/dri/renderD128 -filter_hw_device va -i "$clip" \
     -vf "format=$fmt,hwupload,hwdownload,format=$fmt" "${out[@]}" "$scratch/hw" 2>"$scratch/report" || { tail -12 "$scratch/report";exit 1; }
  cmp "$scratch/sw" "$scratch/hw"
  frames=$(grep -c '^0,' "$scratch/hw")
  ((frames>0))
  echo "${clip##*/} $fmt frames=$frames $(grep 'native-VA uploads' "$scratch/report")"
  grep -q "uploads=$frames " "$scratch/report"
done
