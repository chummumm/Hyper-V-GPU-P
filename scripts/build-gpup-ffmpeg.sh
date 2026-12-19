#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run in a new build directory. Install libva-dev and pkg-config first.
set -euo pipefail
src=$(realpath "${1:?Path to the extracted FFmpeg source (7.1.6 or 9.1)}")
[[ "$src" != "$PWD" && -x "$src/configure" && ! -e config.h ]]
# H.266 requires a VA-aware parser in FFmpeg as well as a VVCP device.
# Keep the original codec set when the client predates vaapi_vvc.c.
options=()
if [[ -f $src/libavcodec/vaapi_vvc.c ]]; then
    options+=(--enable-decoder=vvc --enable-parser=vvc --enable-demuxer=vvc
              --enable-hwaccel=vvc_vaapi --enable-bsf=vvc_mp4toannexb)
fi
if [[ -d $src/libpostproc ]]; then options+=(--disable-postproc); fi
unset M V VPATH
"$src/configure" --cc="${CC:-gcc-14}" \
    --disable-everything \
    --disable-autodetect \
    --disable-doc \
    --disable-ffprobe \
    --disable-ffplay \
    --disable-network \
    --disable-debug \
    --disable-x86asm \
    --disable-avdevice \
    --disable-xlib \
    --enable-vaapi \
    --enable-ffmpeg \
    --enable-protocol=file,pipe \
    --enable-demuxer=ivf,matroska,h264,hevc,rawvideo,mov,obu \
    --enable-muxer=ivf,rawvideo,null,framehash,h264,hevc,mp4,obu,matroska,webm \
    --enable-decoder=h264,hevc,av1,vp9,rawvideo \
    --enable-parser=h264,hevc,av1,vp9 \
    --enable-encoder=rawvideo,wrapped_avframe,h264_vaapi,hevc_vaapi,av1_vaapi,vp9_vaapi \
    --enable-hwaccel=h264_vaapi,hevc_vaapi,av1_vaapi,vp9_vaapi \
    --enable-filter=hwupload,hwdownload,format,scale,scale_vaapi,null,psnr,split \
    --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,extract_extradata,av1_frame_merge \
    "${options[@]}" --optflags=-O1
if [[ -f $src/libavcodec/vaapi_vvc.c ]]; then
    grep -qx '#define CONFIG_VVC_VAAPI_HWACCEL 1' config_components.h || {
        echo 'VVC VA-API unavailable. Check libva development headers and config.log.' >&2
        exit 1
    }
fi
make ffmpeg
encoders=$(./ffmpeg -hide_banner -encoders)
for codec in h264 hevc av1 vp9; do
    grep -q " ${codec}_vaapi " <<<"$encoders"
done
sha256sum ffmpeg
