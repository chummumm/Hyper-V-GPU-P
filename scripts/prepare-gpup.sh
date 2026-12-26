#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: $0 WSL2-Linux-Kernel-source NEW-output-directory" >&2
    exit 2
fi
src=$(realpath -e "$1")
out=$(realpath -m "$2")
fixes=$(cd "$(dirname "$0")/../kernel/gpup" && pwd)
(cd "$src" && sha256sum --check --strict "$fixes/upstream.sha256")
mkdir -p "$(dirname "$out")"
mkdir "$out"
mkdir -p "$out/include/uapi/misc"
while read -r _ file; do
    case "$file" in
        drivers/hv/dxgkrnl/*) dest=${file##*/} ;;
        include/uapi/misc/d3dkmthk.h) dest=$file ;;
        *) exit 1 ;;
    esac
    install -m 0644 "$src/$file" "$out/$dest"
done < "$fixes/upstream.sha256"
install -m 0644 "$fixes"/{Makefile,dkms.conf,dxgquery.h,dxgdrm.h,gpup_drm.c,gpup_drm.h,gpup_policy.h,intel_devices.h,npup*.inc} "$out/"
for change in "$fixes"/000{1,2}-*.patch "$fixes"/drm-only.patch "$fixes"/0003-runtime.patch "$fixes"/0004-fdinfo.patch "$fixes"/0005-lifetime.patch "$fixes"/0006-priority.patch "$fixes"/0007-stats-period.patch "$fixes"/0008-accelp.patch; do
    patch --batch --fuzz=0 --no-backup-if-mismatch -d "$out" -p1 < "$change"
done
