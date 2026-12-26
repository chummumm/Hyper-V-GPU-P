#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# A separate software decode, luma inversion and upload produces the control.
set -euo pipefail
umask 077
[[ $# == 5 ]] || { echo "Usage: $0 video reference width height frames" >&2;exit 2; }
[[ ! -e /dev/dxg && -c /dev/dri/renderD128 && -r ./accelp_drv_video.so ]]
here=$(cd "$(dirname "$0")" && pwd)
scratch=$(mktemp -d "$PWD/cl-encode-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TEMP="$scratch" TMP="$scratch"
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
ff=(timeout -k 3 90 "${FFMPEG:-ffmpeg}" -v error -nostdin -xerror)
w=$3 h=$4 n=$5
timeout -k 3 90 python3 -B "$here/cl-plane.py" "$1" "$2" encode >"$scratch/gpu.264" 2>"$scratch/gpu.log" ||
    { tail -12 "$scratch/gpu.log";exit 1; }
for node in 1 4 5;do grep -q "node=$node " "$scratch/gpu.log";done
grep "completed=$n .*downloads=0$" "$scratch/gpu.log"
grep "CL to VDEnc frames=$n " "$scratch/gpu.log"
grep "VDEnc imports=1 hits=$((n-1)) evictions=0" "$scratch/gpu.log"
"${ff[@]}" -i "$1" -an -frames:v "$n" -pix_fmt nv12 -f rawvideo - |
    python3 -B -c '
import sys
w,h,n=map(int,sys.argv[1:])
flip=bytes(range(255,-1,-1))
for _ in range(n):
    y=sys.stdin.buffer.read(w*h)
    uv=sys.stdin.buffer.read(w*h//2)
    if len(y)!=w*h or len(uv)!=w*h//2: raise SystemExit("short control frame")
    sys.stdout.buffer.write(y.translate(flip))
    sys.stdout.buffer.write(uv)
' "$w" "$h" "$n" |
    python3 -B "$here/encode.py" "$w" "$h" 24 24 "$n" >"$scratch/control.264"
cmp "$scratch/control.264" "$scratch/gpu.264"
"${ff[@]}" -i "$scratch/gpu.264" -pix_fmt nv12 -f framehash -hash sha256 - >"$scratch/decoded"
[[ $(grep -c '^0,' "$scratch/decoded") == "$n" ]]
echo "${w}x$h NV12 OpenCL -> AVC, $n frames, bitstream identical and decoded"
