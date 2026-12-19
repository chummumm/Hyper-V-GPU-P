#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Optional CPU-only fixtures. The driver has no dependency on VVenC.
set -euo pipefail
[[ $# == 3 ]] || { echo 'Usage: generate-vvc-uhd.sh FULL-FFMPEG VVENCAPP NEW-DIRECTORY' >&2; exit 2; }
ff=$(realpath -e "$1")
encoder=$(realpath -e "$2")
umask 077
mkdir -- "$3"
cd -- "$3"
for bits in 8 10; do
    pix=yuv420p
    fmt=yuv420
    tiles=1x1
    extra=()
    if [[ $bits == 10 ]]; then
        pix=yuv420p10le
        fmt=yuv420_10
        tiles=2x2
        extra=(--additional 'ColourPrimaries=bt2020:TransferCharacteristics=smpte2084:MatrixCoefficients=bt2020nc')
    fi
    "$ff" -loglevel error -nostdin -f lavfi -i "testsrc2=size=3840x2160:rate=24,format=$pix" \
        -frames:v 17 -f rawvideo - |
        "$encoder" -i - -s 3840x2160 -c "$fmt" --internal-bitdepth "$bits" -f 17 -r 24 \
            -q 30 --preset faster --tiles "$tiles" "${extra[@]}" -o "uhd-$bits.vvc"
done
sha256sum uhd-{8,10}.vvc > SHA256SUMS
