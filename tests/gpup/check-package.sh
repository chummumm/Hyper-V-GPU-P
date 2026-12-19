#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Verify the release directory offline. No installation, root or GPU required.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
dir=$(realpath -e "${1:?directory containing the Debian package and SHA256SUMS}")
: "${TMPDIR:?choose a private work directory on disk}"
tmp=$(mktemp -d "$TMPDIR/gpup-package.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
shopt -s nullglob
packages=("$dir"/*.deb)
(( ${#packages[@]} == 1 )) || { echo 'Expected one complete .deb' >&2; exit 1; }
deb=${packages[0]}
pkg=$(dpkg-deb -f "$deb" Package)
ver=$(dpkg-deb -f "$deb" Version)
[[ $pkg == hyperv-gpup && ${deb##*/} == "hyperv-gpup_${ver}_amd64.deb" ]]
[[ $(dpkg-deb -f "$deb" Architecture) == amd64 ]]
(cd "$dir"; sha256sum "${deb##*/}" | cmp - SHA256SUMS)
deps=$(dpkg-deb -f "$deb" Depends | tr ',\n' '  ')
for dep in dkms linux-headers-amd64 kmod ffmpeg vainfo weston clinfo vulkan-tools htop procps; do
    [[ " $deps " == *" $dep "* ]] || { echo "Missing dependency $dep" >&2; exit 1; }
done
for field in Replaces Provides Conflicts; do
    list=$(dpkg-deb -f "$deb" "$field")
    [[ $list == *hyperv-gpup-rusticl* && $list == *hyperv-gpup-compiler* ]]
done
dpkg-deb --raw-extract "$deb" "$tmp/package"
cd "$tmp/package"
md5sum --quiet -c DEBIAN/md5sums
for hook in preinst postinst prerm; do
    test -x "DEBIAN/$hook"
    sh -n "DEBIAN/$hook"
    if grep -Eq '@[A-Z0-9_]+@' "DEBIAN/$hook"; then exit 1; fi
done
module=$(sed -n 's/^PACKAGE_VERSION="\([0-9.]*\)"$/\1/p' "$root/kernel/gpup/dkms.conf")
cmp "usr/src/gpup-$module/dkms.conf" "$root/kernel/gpup/dkms.conf"
for file in gpup_drm.c intel_devices.h gpup_drm.h dxgdrm.h; do
    cmp "usr/src/gpup-$module/$file" "$root/kernel/gpup/$file"
done
clc=usr/share/doc/hyperv-gpup/licenses/mesa-libclc
test -s "$clc/LICENSE.TXT"
test "$(cat "$clc/revision")" = "$(sed -n 's/^revision=//p' "$root/scripts/build-mesa-libclc.sh")"
test "$(grep -Ec '^[[:xdigit:]]{64}  spirv(64)?-mesa3d-\.spv$' "$clc/builtins.sha256")" = 2
test "$(dpkg-deb -f "$deb" Installed-Size)" -gt 0
grep -Fxq 'AUTOINSTALL="yes"' "usr/src/gpup-$module/dkms.conf"
grep -Fxq gpup usr/lib/modules-load.d/gpup.conf
for cmd in gpup-probe gpup-wayland gpup-run gpup-video gpup-rusticl; do test -x "usr/bin/$cmd"; done
cmp usr/bin/gpup-wayland "$root/compat/wayland/gpup-wayland"
cmp usr/bin/gpup-video "$root/scripts/gpup-video"
cmp usr/bin/gpup-run "$root/scripts/gpup-run"
cmp usr/share/doc/hyperv-gpup/copyright "$root/NOTICE.md"
test -s usr/share/doc/hyperv-gpup/configure-monitors.py
test ! -d usr/local
test ! -d opt/gpup/video
test -f opt/gpup/rusticl/libRusticlOpenCL.so.1
test -x opt/gpup/compiler/usr/bin/ocloc-26.44.1
(cd opt/gpup/compiler; sha256sum --quiet --strict -c "$root/packaging/compiler.sha256")
(cd opt/gpup/rusticl/runtime; sha256sum --quiet --strict -c "$root/packaging/rusticl-runtime.sha256")
for path in lib/gpup_drv_video.so lib/gpup_gbm.so lib/gbm/gpup_gbm.so lib/libgallium-26.3.2.so \
            musl/gpup_drv_video.so; do
    test opt/gpup/lib/gpup.so -ef "opt/gpup/$path"
done
test -s opt/gpup/musl/libdrm.so.2
test -s opt/gpup/musl/libva.so.2
test "$(readlink usr/lib/x86_64-linux-gnu/dri/gpup_drv_video.so)" = /opt/gpup/lib/gpup_drv_video.so
icd=etc/vulkan/icd.d/intel_icd.x86_64.json
ldconf=etc/ld.so.conf.d/00-gpup.conf
cmp "$icd" "$root/packaging/intel_icd.x86_64.json"
test "$(cat "$ldconf")" = /opt/gpup/lib
for loader in libgbm.so.1 libEGL_mesa.so.0 libGLX_mesa.so.0 libdrm.so.2; do
    test -s "opt/gpup/lib/$loader"
done
grep -Fxq 'activate-noawait ldconfig' DEBIAN/triggers
for file in "$icd" "$ldconf"; do
    grep -Fxq "/$file" DEBIAN/conffiles
    grep -Fq "$(sha256sum "$file" | cut -d' ' -f1)" DEBIAN/preinst
done
python3 -B - "$icd" <<'PY'
import json, pathlib, sys
base = pathlib.Path("opt/gpup")
icd = json.loads(pathlib.Path(sys.argv[1]).read_text())["ICD"]
local = json.loads((base/"lib/gpup_icd.json").read_text())["ICD"]
assert icd["api_version"] == local["api_version"] == "1.4.0"
assert (base/"lib"/icd["library_path"]).samefile(base/"lib"/local["library_path"])
PY
echo "Single Debian package $ver, DKMS $module, loaders and compute runtimes: PASS"
