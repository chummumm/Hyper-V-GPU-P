#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Offline CI. No device, privileges or network required.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
: "${WSL_SRC:?provide the pinned WSL2 source checkout}"
: "${TMPDIR:?provide a private on-disk working directory}"
tmp=$(mktemp -d "$TMPDIR/gpup-ci.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
bash scripts/prepare-gpup.sh "$WSL_SRC" "$tmp/module"
"${CC:-cc}" -O2 -Wall -Werror -Wno-unused-function -Inative/gpup -Ikernel/gpup \
    -isystem "${DRMINC:-/usr/include/libdrm}" -I"$tmp/module/include/uapi/misc" \
    tests/gpup/contract.c -o "$tmp/contract"
"$tmp/contract" --offline
if [[ -n ${KERNEL_BUILD:-} ]]; then
    make -C "$KERNEL_BUILD" M="$tmp/module" modules
    modinfo -F version "$tmp/module/gpup.ko" | grep -Fx 0.3.0
fi
if [[ -n ${MESA:-} ]]; then
    test "$(cat "$MESA/VERSION")" = 26.3.2
    cp -a "$MESA" "$tmp/mesa"
    for patch in iris/mesa-26.3.2.patch iris/queues.patch rusticl/va-sharing.patch; do
        patch -s --batch --fuzz=0 -d "$tmp/mesa" -p1 <"mesa/$patch"
    done
fi
for f in scripts/{*.sh,gpup-run,gpup-video} tests/gpup/*.sh; do bash -n "$f"; done
echo 'gpup offline CI: PASS'
