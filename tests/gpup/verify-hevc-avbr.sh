#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The two sample directories are produced by samples.sh and hevc-samples.sh.
set -euo pipefail
umask 077
[[ $# == 2 && ! -e /dev/dxg && -c /dev/dri/renderD128 && -r ./accelp_drv_video.so ]]
scratch=$(mktemp -d "$PWD/avbr-hevc-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TEMP="$scratch" TMP="$scratch"
export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
ff=(timeout -k 3 150 "${FFMPEG:-ffmpeg}" -v error -nostdin -xerror -y)
hw=(-hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi)
check_rate() {
    local clip=$1 copies=$2 rate=$3 profile=main fmt=nv12
    if [[ $clip == *.hevc ]];then profile=main10; fmt=p010le;fi
    for ((i=0; i<copies; i++));do cat "$clip";done >"$scratch/in.${clip##*.}"
    local n=240
    if [[ $clip == */hd10.hevc ]];then n=216;fi
    local input="$scratch/in.${clip##*.}"
    "${ff[@]}" "${hw[@]}" -i "$input" -fps_mode passthrough -frames:v "$n" -an -c:v hevc_vaapi \
        -profile:v "$profile" -low_power 1 -rc_mode AVBR -b:v "$rate" -bf 0 -g 24 -async_depth 1 \
        "$scratch/out.hevc" 2>"$scratch/log" || { tail -12 "$scratch/log";exit 1; }
    grep -q "AVBR target=$rate fps=24/1 " "$scratch/log"
    grep -q "HEVC encoded=$n IDR=$((n/24)) GPB=$((n-n/24))$" "$scratch/log"
    grep -q "completed=$n .*downloads=0$" "$scratch/log"
    for pass in sw hw;do
        opts=()
        filters=()
        if [[ $pass == hw ]];then opts=("${hw[@]}");filters=(-vf hwdownload,format="$fmt");fi
        "${ff[@]}" "${opts[@]}" -i "$scratch/out.hevc" "${filters[@]}" -fps_mode passthrough -pix_fmt "$fmt" \
            -f framehash -hash sha256 "$scratch/$pass.txt" 2>"$scratch/$pass.log" ||
            { tail -15 "$scratch/$pass.log";exit 1; }
        grep -qx '#tb 0: 1/24' "$scratch/$pass.txt"
        grep '^0,' "$scratch/$pass.txt" >"$scratch/$pass.hash"
    done
    cmp "$scratch/sw.hash" "$scratch/hw.hash"
    grep -q "completed=$n .*downloads=$n$" "$scratch/hw.log"
    "${ff[@]}" -i "$input" -i "$scratch/out.hevc" \
        -filter_complex "[0:v][1:v]psnr=stats_file=$scratch/psnr:shortest=1" -f null -
    python3 -B - "$scratch" "${clip##*/}" "$rate" "$n" <<'PY'
from pathlib import Path
import sys
p, name, target = Path(sys.argv[1]), sys.argv[2], int(sys.argv[3])
values = [float(s.split('psnr_avg:')[1].split()[0]) for s in (p/'psnr').read_text().splitlines()]
times = [tuple(map(int, line.split(',')[1:4])) for line in (p/'sw.hash').read_text().splitlines()]
n = int(sys.argv[4])
actual = (p/'out.hevc').stat().st_size * 8 * 24/n
print(f'{name} decoded={len(times)} target={target} actual={actual:.0f} delta={(actual/target-1)*100:+.2f}% worstPSNR={min(values, default=0):.2f}',flush=True)
assert times == [(i,i,1) for i in range(n)], 'timestamp mismatch'
assert len(values) == n and min(values) >= 35, 'quality or frame count'
assert abs(actual/target-1) < 0.05, 'mean outside test tolerance'
PY
}
check_rate "$1/long.264" 1 3000000
check_rate "$1/h1.264" 10 6000000
check_rate "$1/u1.264" 20 24000000
check_rate "$2/hd10.hevc" 6 3000000
check_rate "$2/f10.hevc" 20 6000000
check_rate "$2/u10.hevc" 60 24000000
