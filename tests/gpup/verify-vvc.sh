#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# No arguments implicitly select a device. --reference only uses software.
set -euo pipefail
[[ $# == 3 && ($1 == --reference || $1 == /dev/dri/renderD[0-9]*) ]] || {
  echo 'Usage: verify-vvc.sh --reference|/dev/dri/renderD128 FFMPEG FATE-DIRECTORY' >&2
  exit 2
}
here=$(cd "$(dirname "$0")" && pwd)
device=$1
ff=$(realpath -e "$2")
if [[ -n ${GPUP_VVC_UHD:-} ]]; then
  uhd=$(realpath -e "$GPUP_VVC_UHD")
fi
cd "$3"
sha256sum --quiet --strict -c "$here/vvc.sha256"
: "${TMPDIR:?set TMPDIR to a private directory on disk}"
tmp=$(mktemp -d "$TMPDIR/gpup-compare.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
if [[ $device != --reference ]]; then
  [[ -c $device ]]
  export LIBVA_DRIVER_NAME=accelp LIBVA_DRIVERS_PATH="${ACCELP_PREFIX:-/opt/accelp}/lib"
  export LD_LIBRARY_PATH="$LIBVA_DRIVERS_PATH${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
  "${GPUP_PROBE:-accelp-probe}" --report "$device" | python3 -c '
import json, sys
d = json.load(sys.stdin)
if not (d["compatible_kernel"] and d.get("codecs", {}).get("vvc_decode")):
    sys.exit("VVC is unavailable for this device and route")'
fi
hashes() {
  local fmt=$1 input=$2
  shift 2
  # The GPU branch requires hardware frames at hwdownload. A software
  # fallback therefore fails the filter graph and cannot pass this test.
  local -a filter=()
  if (( $# )); then filter=(-vf "hwdownload,format=$fmt"); fi
  "$ff" -v error -nostdin -xerror "$@" -f vvc -i "$input" -map 0:v:0 -an \
    "${filter[@]}" -fps_mode passthrough -pix_fmt "$fmt" -f framehash -hash sha256 - |
    awk -F', *' '!/^#/ {print $5, $6; n++} END{if (!n) exit 1}'
}
frames=0
streams=0
compare() {
  local name=$1 fmt
  case "${name##*/}" in
    CodingToolsSets_A_2.bit|Hierarchical.bit|uhd-8.vvc) fmt=nv12 ;;
    *) fmt=p010le ;;
  esac
  hashes "$fmt" "$name" >"$tmp/reference"
  if [[ $device != --reference ]]; then
    hashes "$fmt" "$name" -hwaccel vaapi -hwaccel_device "$device" -hwaccel_output_format vaapi >"$tmp/hw"
    cmp -s "$tmp/reference" "$tmp/hw" || { echo "VVC frame mismatch on $name" >&2; exit 1; }
  fi
  frames=$((frames+$(wc -l <"$tmp/reference")))
  streams=$((streams+1))
}
while read -r _ name; do compare "$name"; done <"$here/vvc.sha256"
[[ $streams == 30 && $frames == 2097 ]]
if [[ -n ${GPUP_VVC_UHD:-} ]]; then
  (cd "$uhd" && sha256sum --quiet --strict -c SHA256SUMS)
  for bits in 8 10; do
    before=$frames
    compare "$uhd/uhd-$bits.vvc"
    [[ $((frames-before)) == 17 ]]
  done
fi
mode='software reference only'
if [[ $device != --reference ]]; then mode='VA-API matched software'; fi
echo "VVC $mode, $streams inputs, $frames output frames"
