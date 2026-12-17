#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run in a new build directory. Install libva-dev and pkg-config first.
set -euo pipefail
src=$(realpath "${1:?Path to the extracted FFmpeg 7.1.6 source required}")
[[ "$src" != "$PWD" && -x "$src/configure" && ! -e config.h ]]
"$src/configure" --cc=gcc-14 \
    --disable-everything \
    --disable-autodetect \
    --disable-doc \
    --disable-ffprobe \
    --disable-ffplay \
    --disable-network \
    --disable-debug \
    --disable-x86asm \
    --disable-avdevice \
    --disable-postproc \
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
    --optflags=-O1
make ffmpeg
encoders=$(./ffmpeg -hide_banner -encoders)
for codec in h264 hevc av1 vp9; do
    grep -q " ${codec}_vaapi " <<<"$encoders"
done
sha256sum ffmpeg
