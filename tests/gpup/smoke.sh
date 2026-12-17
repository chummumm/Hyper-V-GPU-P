#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Use a dedicated guest. RETIRE intentionally increments the loss counter once.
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
gpup-run ./check-vulkan12 --core13
gpup-run vainfo --display drm --device /dev/dri/renderD128 >"$out/va" 2>&1
grep 'Driver version' "$out/va"
if [[ ${GPUP_TEST_RUSTICL:-0} == 1 ]]; then
    gpup-rusticl python3 "$here/rusticl.py" "${GPUP_PREFIX:-/opt/gpup}/rusticl/libRusticlOpenCL.so.1"
fi
if [[ -n $clip ]]; then
    gpup-run python3 "$here/clients.py" "$clip" --rounds "${GPUP_ROUNDS:-3}"
fi
if [[ -n $cts ]]; then
    count=$(wc -l <"$here/cts.txt")
    cd "$out"
    gpup-run "$cts" --deqp-caselist-file="$here/cts.txt" --deqp-log-filename="$out/cts.qpa" | tee "$out/cts.log"
    grep -Eq "Passed:[[:space:]]+$count/$count " "$out/cts.log"
fi
echo 'gpup smoke: PASS'
