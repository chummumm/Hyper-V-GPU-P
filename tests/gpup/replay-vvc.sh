#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Offline. Use the static FFmpeg 9.1 build from scripts/build-gpup-ffmpeg.sh.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(realpath "${1:?FFmpeg 9.1 source directory}")
build=$(realpath "${2:?FFmpeg build directory}")
testbin=$(realpath "${3:?path to xe-vvc}")
samples=$(realpath "${4:?directory of FATE inputs}")
: "${TMPDIR:?set TMPDIR to a private directory on disk}"
tmp=$(mktemp -d "$TMPDIR/gpup-vvc.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
(cd "$samples" && sha256sum --quiet -c "$here/vvc.sha256")
grep -qx '#define CONFIG_VVC_VAAPI_HWACCEL 1' "$build/config_components.h"
if [[ -n ${GPUP_VVC_UHD:-} ]]; then
    uhd=$(realpath -e "$GPUP_VVC_UHD")
fi
cd "$build"
wrap=()
for f in init uninit free_frame_priv cancel make_param_buffer make_slice_buffer issue; do
    wrap+=("-Wl,--wrap=ff_vaapi_decode_$f")
done
read -r -a flags <<<"$(pkg-config --cflags --libs libva libva-drm)"
"${CC:-cc}" -O2 -Wall -Werror -I. -I"$src" -I"${VA:-/usr/include}" \
    "$here/vvc-ffmpeg.c" libavformat/libavformat.a libavcodec/libavcodec.a \
    libavutil/libavutil.a -pthread -lm -latomic "${flags[@]}" "${wrap[@]}" -o "$tmp/capture"
files=()
while read -r _ name; do
    "$tmp/capture" "$samples/$name" >"$tmp/$name.va"
    files+=("$tmp/$name.va")
done <"$here/vvc.sha256"
[[ ${#files[@]} == 30 ]]
summary=$("$testbin" "${files[@]}")
echo "$summary"
grep -Fqx 'Xe2+Xe3+Xe3P VVC: 6489 frames (I/P/B 915/3138/2436), 8655 slices, max 45, 402 weighted lists, 12 scaled refs, 0 rejected' <<<"$summary"
if [[ -n ${GPUP_VVC_UHD:-} ]]; then
    (cd "$uhd" && sha256sum --quiet --strict -c SHA256SUMS)
    for bits in 8 10; do
        "$tmp/capture" "$uhd/uhd-$bits.vvc" >"$tmp/$bits.va"
        summary=$("$testbin" "$tmp/$bits.va")
        echo "$summary"
        [[ $summary == 'Xe2+Xe3+Xe3P VVC: 51 frames '*', 0 rejected' ]]
    done
fi
