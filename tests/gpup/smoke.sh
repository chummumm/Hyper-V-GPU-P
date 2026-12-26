#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Use a dedicated guest. RETIRE increments the loss counter once, twice with GPUP_TEST_VK14.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
objects=$(realpath -e "$1")
clip=
if [[ -n ${GPUP_STRESS_CLIP:-} ]]; then clip=$(realpath -e "$GPUP_STRESS_CLIP"); fi
cts=
if [[ -n ${GPUP_CTS:-} ]]; then cts=$(realpath -e "$GPUP_CTS"); fi
if [[ -z ${TMPDIR:-} ]]; then echo "Set TMPDIR to a private disk directory" >&2; exit 2; fi
out=$(mktemp -d "$TMPDIR/gpup-smoke.XXXXXXXX")
trap 'rm -rf -- "$out"' EXIT
cd "$objects"
./contract --offline
if [[ ${GPUP_TEST_FDINFO:-0} == 1 ]]; then
    python3 "$here/fdinfo.py"
fi
./identity || { rc=$?; [[ $rc == 77 ]] || exit "$rc"; echo 'Version metadata unavailable'; }
./contract
./fences
accelp-run ./check-vulkan12 --core13
if [[ ${GPUP_TEST_VK14:-0} == 1 ]]; then
    ./priority
    accelp-run ./vk-msaa
    if [[ ${GPUP_TEST_TILE64:-0} == 1 ]]; then
        check_tile64() {
            INTEL_DEBUG=bat,nocolor accelp-run ./vk-msaa 1 "$@" >"$out/batch" 2>&1 || {
                tail -n 4 "$out/batch" >&2
                return 1
            }
            # Assert actual surface state. Vulkan OPTIMAL alone is ambiguous.
            grep -Eq 'Tile Mode: [[:digit:]]+ \(TILE64\)' "$out/batch"
            echo "Tile64 surface state and MSAA4 pixels verified at $1x$2"
        }
        check_tile64 509 277
        check_tile64 1280 720
        check_tile64 1920 1080
        if [[ ${GPUP_TEST_1G:-0} == 1 ]]; then check_tile64 3840 2160; fi
    fi
    large=()
    if [[ ${GPUP_TEST_1G:-0} == 1 ]]; then large+=(--large); fi
    accelp-run ./check-vulkan12 --core14 128 "${large[@]}"
    accelp-run ./vk-retire
fi
accelp-run python3 -B "$here/image-share.py"
accelp-run ./check-vpp
if command -v vainfo >/dev/null; then
    accelp-run vainfo --display drm --device /dev/dri/renderD128 >"$out/va" 2>&1
    grep 'Driver version' "$out/va"
fi
if [[ ${GPUP_TEST_RUSTICL:-0} == 1 ]]; then
    accelp-rusticl python3 "$here/rusticl.py" "${ACCELP_PREFIX:-/opt/accelp}/rusticl/libRusticlOpenCL.so.1"
fi
if [[ -n $clip ]]; then
    accelp-run python3 "$here/clients.py" "$clip" --rounds "${GPUP_ROUNDS:-3}"
fi
if [[ -n $cts ]]; then
    count=$(wc -l <"$here/cts.txt")
    cd "$out"
    accelp-run "$cts" --deqp-caselist-file="$here/cts.txt" --deqp-log-filename="$out/cts.qpa" | tee "$out/cts.log"
    grep -Eq "Passed:[[:space:]]+$count/$count " "$out/cts.log"
fi
echo 'gpup smoke: PASS'
