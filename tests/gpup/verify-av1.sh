#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Encode/read back on the guest, then run the independent check wherever
# FFmpeg has libdav1d. Use the same samples and a fresh evidence directory.
set -euo pipefail
umask 077
[[ $# == 4 && ( $1 == encode || $1 == check ) ]] || {
  echo "Usage: $0 encode|check avc-dir hevc-dir result-dir" >&2; exit 2;
}
mkdir -p "$4"
dir=$(realpath -e "$4")
scratch=$(mktemp -d "$dir/work-XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export TMPDIR="$scratch" TEMP="$scratch" TMP="$scratch"
if [[ $1 == encode ]];then
  [[ ! -e /dev/dxg && -c /dev/dri/renderD128 && -r ./accelp_drv_video.so ]]
  export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=accelp
fi
mode=$1
ff=(timeout -k 3 150 "${FFMPEG:-ffmpeg}" -v error -nostdin -xerror -y)
hw=(-hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi)
test_video() {
  local clip=$1 n=$2 copies=$3 rate=$4 fmt=nv12
  local file="$dir/${clip##*/}" src="$scratch/s.${clip##*.}"
  [[ $clip != *.hevc ]] || fmt=p010le
  for ((i=0; i<copies; i++));do cat "$clip";done > "$src"
  if [[ $mode == encode ]];then
    "${ff[@]}" "${hw[@]}" -i "$src" -frames:v "$n" -an -fps_mode passthrough -c:v av1_vaapi \
        -profile:v main -low_power 1 -rc_mode AVBR -b:v "$rate" -bf 0 -g 24 -async_depth 1 -f ivf \
        "$file.ivf" 2>"$scratch/log" || { tail -14 "$scratch/log";exit 1; }
    grep "AVBR target=$rate fps=24/1 " "$scratch/log"
    grep "AV1 encoded=$n IDR=$((n/24)) P=$((n-n/24))$" "$scratch/log"
    grep -q "completed=$n .*downloads=0$" "$scratch/log"
    "${ff[@]}" "${hw[@]}" -c:v av1 -i "$file.ivf" -vf hwdownload,format="$fmt" \
        -pix_fmt "$fmt" -fps_mode passthrough -f framehash -hash sha256 "$file.hw" 2>"$scratch/log" ||
        { tail -16 "$scratch/log";exit 1; }
    grep -q "completed=$n .*downloads=$n$" "$scratch/log"
    (cd "$dir";sha256sum "${file##*/}".ivf)
    return
  fi
  "${ff[@]}" -c:v libdav1d -i "$file.ivf" -fps_mode passthrough -pix_fmt "$fmt" \
      -f framehash -hash sha256 "$scratch/sw"
  for hashes in "$file.hw" "$scratch/sw";do grep -qx '#tb 0: 1/24' "$hashes";done
  diff -q <(grep '^0,' "$file.hw") <(grep '^0,' "$scratch/sw")
  ffprobe -v error -select_streams v:0 -show_frames -show_entries frame=pict_type -of csv=p=0 \
      "$file.ivf" >"$scratch/types"
  "${ff[@]}" -i "$src" -c:v libdav1d -i "$file.ivf" \
      -filter_complex "[0:v]settb=1/24,setpts=N[a];[1:v]settb=1/24,setpts=N[b];[a][b]psnr=stats_file=$scratch/psnr:shortest=1" -f null -
  python3 -B - "$scratch" "$file.ivf" "$rate" "$n" <<'PY'
import sys
from pathlib import Path
p,file,rate,n=Path(sys.argv[1]),Path(sys.argv[2]),int(sys.argv[3]),int(sys.argv[4])
assert (p/'types').read_text().splitlines()==['I' if i%24==0 else 'P' for i in range(n)]
times=[tuple(map(int,line.split(',')[1:4])) for line in (p/'sw').read_text().splitlines() if line.startswith('0,')]
assert times==[(i,i,1) for i in range(n)]
psnr=[float(line.split('psnr_avg:')[1].split()[0]) for line in (p/'psnr').read_text().splitlines()]
# Remove the IVF file header and one record header per frame.
bps=(file.stat().st_size-32-12*n)*8*24/n
print(f'{file.name} verified={n} target={rate} actual={bps:.0f} delta={(bps/rate-1)*100:+.2f}% worstPSNR={min(psnr):.2f}',flush=True)
assert len(psnr)==n and min(psnr)>=35 and abs(bps/rate-1)<.05
PY
}
test_video "$2/long.264" 240 1 3000000
test_video "$2/h1.264" 240 10 6000000
test_video "$2/u1.264" 240 20 24000000
test_video "$3/hd10.hevc" 216 6 3000000
test_video "$3/f10.hevc" 240 20 6000000
test_video "$3/u10.hevc" 240 60 24000000
