#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Supply a short, non-static Profile 8.1 clip with RPU and visible reshaping.
set -euo pipefail
umask 077
[[ $# == 1 && -f $1 ]] || { echo "Usage: $0 short-clip.mkv" >&2; exit 2; }
d=$(mktemp -d "$PWD/dolby-XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
export TMPDIR="$d" TMP="$d" TEMP="$d"
lib=${ACCELP_PREFIX:-/opt/accelp}/lib
tools=${GPUP_SDR_TOOLS:-/usr/bin}
export LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export VK_DRIVER_FILES="$lib/accelp_icd.json" LIBVA_DRIVERS_PATH="$lib" LIBVA_DRIVER_NAME=accelp
ff=("$tools/ffmpeg" -v error -nostdin -xerror)
probe=("$tools/ffprobe" -v error -select_streams v:0)
frames=$("${probe[@]}" -count_packets -show_entries stream=nb_read_packets -of csv=p=0 "$1" | cut -d, -f1 | sed -n '1p')
[[ $frames =~ ^[0-9]+$ ]] && ((frames >= 3 && frames <= 120)) || exit 2
"${GPUP_VIDEO:-accelp-video}" dolby-sdr "$1" "$d/output.mkv" 1280 >"$d/log" 2>&1 ||
  { tail -8 "$d/log"; exit 1; }
grep -E "^native-VA AVC encoded=$frames " "$d/log"
grep -E "^native-video completed=$frames .* downloads=0$" "$d/log"
"${probe[@]}" -count_frames -show_entries stream=width,pix_fmt,color_range,color_space,color_transfer,color_primaries,nb_read_frames -of csv=p=0 "$d/output.mkv" |
  grep -Fx "1280,yuv420p,tv,bt709,bt709,bt709,$frames"
"${probe[@]}" -show_entries 'frame_side_data=side_data_type:stream_side_data=side_data_type' -of default=nw=1 "$d/output.mkv" >"$d/meta"
if grep -Ei 'Dolby|DOVI|light level|mastering|HDR' "$d/meta"; then exit 1; fi

# Reference uses software decode and a separate libplacebo output, with
# no VA surface imports. Compare by frame number to avoid container jitter.
vf='libplacebo=w=1280:h=-2:format=nv12:colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv'
"${ff[@]}" -init_hw_device vulkan=vk:0 -filter_hw_device vk -i "$1" -i "$d/output.mkv" \
  -filter_complex "[0:v:0]${vf}:apply_dolbyvision=1,format=nv12,settb=1/24,setpts=N[a];[1:v:0]format=nv12,settb=1/24,setpts=N[b];[a][b]psnr=stats_file=-:shortest=1" \
  -an -f null - >"$d/psnr"
awk -v n="$frames" 'BEGIN {min=100} {for(i=1;i<=NF;i++)if($i~/^psnr_avg:/){split($i,a,":");k++;if(a[2]+0<min)min=a[2]+0}} END {print "compared="k,"minimum PSNR="min; if (k!=n || min<30)exit 1}' "$d/psnr"
# Keep the tone curve and dithering deterministic for the RPU control.
for apply in 0 1; do
  "${ff[@]}" -init_hw_device vaapi=va:/dev/dri/renderD128 -init_hw_device vulkan=vk@va -filter_hw_device vk \
    -hwaccel vaapi -hwaccel_device va -hwaccel_output_format vaapi -i "$1" -frames:v 3 \
    -vf "hwmap=mode=read,${vf}:apply_dolbyvision=$apply:peak_detect=0:dithering=none,hwdownload,format=nv12" \
    -an -f rawvideo "$d/$apply"
done
python3 -B - "$d" <<'PY'
from pathlib import Path
import sys
a,b = [(Path(sys.argv[1])/name).read_bytes() for name in ('0','1')]
assert a and len(a)==len(b)
changed=sum(x!=y for x,y in zip(a,b))
print(f"RPU on/off changed {changed}/{len(a)} bytes")
if not changed:
    raise SystemExit("No measurable RPU effect in the first three frames")
PY
