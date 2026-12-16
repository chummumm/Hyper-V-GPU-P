#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Submit independent clients to the same GPU-P adapter. Check results, not
# merely successful queue creation. This is not a hardware occupancy trace.
set -euo pipefail
umask 077
[[ $# == 1 && -f "$1" ]] || { echo "Usage: $0 path/to/long.264" >&2; exit 2; }
[[ ! -e /dev/dxg && $(basename "$(readlink -f /sys/class/drm/renderD128/device/driver/module)") == gpup ]]
here=$(cd "$(dirname "$0")" && pwd)
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=gpup
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
scratch=$(mktemp -d "$PWD/parallel-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TMP="$scratch" TEMP="$scratch"
ff=(timeout -k 3 40 "${FFMPEG:-ffmpeg}" -nostdin -v error -xerror -hwaccel vaapi
    -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi -i "$1" -an)
transcode() {
  "${ff[@]}" -vf scale_vaapi=w=854:h=480:format=nv12 -c:v hevc_vaapi -profile:v main \
    -low_power 1 -rc_mode CQP -qp 24 -bf 0 -g 24 -async_depth 1 -f hevc - \
    2>"$scratch/$1.log" | sha256sum >"$scratch/$1.sha"
  for node in 0 1 4; do grep -q "node=$node " "$scratch/$1.log"; done
  grep -q 'HEVC encoded=240 IDR=10 GPB=230$' "$scratch/$1.log"
  grep -q 'scale frames=240 ' "$scratch/$1.log"
  grep -q 'completed=240 .*downloads=0$' "$scratch/$1.log"
}
transcode single
transcode first & first=$!
transcode second & second=$!
( "${ff[@]}" -vf hwdownload,format=nv12 -pix_fmt nv12 -c:v rawvideo -hash sha256 -f framehash - \
     2>"$scratch/download" | python3 -B "$here/check-hashes.py" "${1%.264}.ref"
  grep -q 'VEBOX frames=240 ' "$scratch/download" ) & download=$!
bash "$here/vk-copy.sh" >"$scratch/vk" 2>&1 & copy=$!
python3 -B "$here/compute.py" >"$scratch/compute" 2>&1 & compute=$!
rc=0
for p in "$first" "$second" "$download" "$copy" "$compute"; do
  wait "$p" || rc=1
done
if ((rc)); then
  tail -n 8 "$scratch/"{first.log,second.log,download,vk,compute}
  exit 1
fi
grep 'copy node=2' "$scratch/vk"
grep 'node=5 FP32' "$scratch/compute"
cmp "$scratch/single.sha" "$scratch/first.sha"
cmp "$scratch/single.sha" "$scratch/second.sha"
echo "nodes 0..5 concurrent clients passed, reference and both HEVC outputs identical"
cat "$scratch/single.sha"
