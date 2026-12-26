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
[[ $pkg == hyperv-accelp && ${deb##*/} == "hyperv-accelp_${ver}_amd64.deb" ]]
[[ $(dpkg-deb -f "$deb" Architecture) == amd64 ]]
(cd "$dir"; sha256sum "${deb##*/}" | cmp - SHA256SUMS)
deps=$(dpkg-deb -f "$deb" Depends | tr ',\n' '  ')
for dep in dkms linux-headers-amd64 kmod ffmpeg vainfo weston clinfo vulkan-tools htop procps; do
    [[ " $deps " == *" $dep "* ]] || { echo "Missing dependency $dep" >&2; exit 1; }
done
for field in Replaces Conflicts; do
    list=$(dpkg-deb -f "$deb" "$field")
    for old in hyperv-gpup hyperv-gpup-compiler hyperv-gpup-rusticl; do
        [[ ",${list// /}," == *",$old,"* ]]
    done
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
test ! -e opt/gpup
test ! -e usr/lib/modules-load.d/gpup.conf
grep -Fxq 'PACKAGE_NAME="accelp"' "usr/src/accelp-$module/dkms.conf"
grep -Fxq 'BUILT_MODULE_NAME[0]="accelp"' "usr/src/accelp-$module/dkms.conf"
grep -Fq "dkms install accelp/$module" DEBIAN/postinst
grep -Fq "dkms remove accelp/$module" DEBIAN/prerm
cmp "usr/src/accelp-$module/dkms.conf" "$root/kernel/gpup/dkms.conf"
for file in Makefile npup.inc npup_bo.inc npup_transport.inc npup_submit.inc gpup_drm.c intel_devices.h gpup_drm.h dxgdrm.h; do
    cmp "usr/src/accelp-$module/$file" "$root/kernel/gpup/$file"
done
clc=usr/share/doc/hyperv-accelp/licenses/mesa-libclc
test -s "$clc/LICENSE.TXT"
test "$(cat "$clc/revision")" = "$(sed -n 's/^revision=//p' "$root/scripts/build-mesa-libclc.sh")"
test "$(grep -Ec '^[[:xdigit:]]{64}  spirv(64)?-mesa3d-\.spv$' "$clc/builtins.sha256")" = 2
test "$(dpkg-deb -f "$deb" Installed-Size)" -gt 0
grep -Fxq 'AUTOINSTALL="yes"' "usr/src/accelp-$module/dkms.conf"
grep -Fxq accelp usr/lib/modules-load.d/accelp.conf
for cmd in accelpctl accelp-probe accelp-wayland accelp-run accelp-video accelp-rusticl; do test -x "usr/bin/$cmd"; done
for old in usr/bin/gpup-*; do [[ ! -e "$old" && ! -L "$old" ]]; done
cmp usr/bin/accelpctl "$root/scripts/accelpctl"
cmp usr/bin/accelp-wayland "$root/compat/wayland/accelp-wayland"
cmp usr/bin/accelp-video "$root/scripts/accelp-video"
cmp usr/bin/accelp-run "$root/scripts/accelp-run"
# Query only the launch environment, with no device access.
prefix="$PWD/opt/accelp"
test "$(ACCELP_PREFIX="$prefix" usr/bin/accelp-run printenv OCL_ICD_VENDORS)" = "$prefix/lib/accelp.so"
test "$(ACCELP_PREFIX="$prefix" usr/bin/accelp-rusticl printenv OCL_ICD_VENDORS)" = "$prefix/rusticl/libRusticlOpenCL.so.1"
cmp usr/share/doc/hyperv-accelp/copyright "$root/NOTICE.md"
test -s usr/share/doc/hyperv-accelp/configure-monitors.py
test ! -d usr/local
test ! -d opt/accelp/video
test -f opt/accelp/rusticl/libRusticlOpenCL.so.1
test -x opt/accelp/compiler/usr/bin/ocloc-26.44.1
(cd opt/accelp/compiler; sha256sum --quiet --strict -c "$root/packaging/compiler.sha256")
(cd opt/accelp/rusticl/runtime; sha256sum --quiet --strict -c "$root/packaging/rusticl-runtime.sha256")
for path in lib/accelp_drv_video.so lib/accelp_gbm.so lib/gbm/accelp_gbm.so lib/libgallium-26.3.2.so \
            musl/accelp_drv_video.so; do
    test opt/accelp/lib/accelp.so -ef "opt/accelp/$path"
done
test "$(cat opt/accelp/config/media/accelp.icd)" = /opt/accelp/lib/accelp.so
for old in opt/accelp/lib/gpup* opt/accelp/lib/gbm/gpup* opt/accelp/musl/gpup* opt/accelp/config/media/gpup* usr/lib/x86_64-linux-gnu/dri/gpup*; do
    [[ ! -e "$old" && ! -L "$old" ]]
done
test -s opt/accelp/musl/libdrm.so.2
test -s opt/accelp/musl/libva.so.2
test "$(readlink usr/lib/x86_64-linux-gnu/dri/accelp_drv_video.so)" = /opt/accelp/lib/accelp_drv_video.so
icd=etc/vulkan/icd.d/intel_icd.x86_64.json
ldconf=etc/ld.so.conf.d/00-accelp.conf
cmp "$icd" "$root/packaging/intel_icd.x86_64.json"
test "$(cat "$ldconf")" = /opt/accelp/lib
for loader in libgbm.so.1 libEGL_mesa.so.0 libGLX_mesa.so.0 libdrm.so.2; do
    test -s "opt/accelp/lib/$loader"
done
grep -Fxq 'activate-noawait ldconfig' DEBIAN/triggers
for file in "$icd" "$ldconf"; do
    grep -Fxq "/$file" DEBIAN/conffiles
    grep -Fq "$(sha256sum "$file" | cut -d' ' -f1)" DEBIAN/preinst
done
python3 -B - "$icd" <<'PY'
import json, pathlib, sys
base = pathlib.Path("opt/accelp")
icd = json.loads(pathlib.Path(sys.argv[1]).read_text())["ICD"]
local = json.loads((base/"lib/accelp_icd.json").read_text())["ICD"]
assert icd["api_version"] == local["api_version"] == "1.4.0"
assert (base/"lib"/icd["library_path"]).samefile(base/"lib"/local["library_path"])
PY
echo "Single Debian package $ver, DKMS $module, loaders and compute runtimes: PASS"
