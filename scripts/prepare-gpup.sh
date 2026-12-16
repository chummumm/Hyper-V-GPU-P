#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build a stand-alone experimental source tree. No change to the legacy target.
set -euo pipefail
[[ $# == 2 ]] || { echo "Usage: $0 WSL2-Linux-Kernel NEW-output-directory" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
kernel="$root/kernel/gpup"
"$root/scripts/prepare-dxgkrnl.sh" "$1" "$2"
patch --batch --fuzz=0 --no-backup-if-mismatch -p1 -d "$2" < "$kernel/drm-only.patch"
install -m 0644 "$kernel"/{Makefile,dkms.conf,gpup_drm.c,gpup_drm.h} "$root/kernel/dxgdrm/dxgdrm.h" "$2/"
