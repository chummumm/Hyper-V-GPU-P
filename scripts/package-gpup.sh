#!/bin/bash
# SPDX-License-Identifier: MIT
# Staging inputs are described in docs/PRODUCTION.zh-CN.md.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
inputs=$(realpath -e "${1:?input tree}")
dest=$(realpath -m "${2:?new package directory}")
mkdir "$dest"
scratch=$(mktemp -d "$dest/.deb.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
version=0.13.0~dev1
module=$(sed -n 's/^PACKAGE_VERSION="\([0-9.]*\)"$/\1/p' "$root/kernel/gpup/dkms.conf")
[[ $module =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
cmp "$root/kernel/gpup/dkms.conf" "$inputs/src/accelp-$module/dkms.conf"
for header in Makefile npup.inc npup_bo.inc npup_transport.inc npup_submit.inc intel_devices.h dxgdrm.h gpup_drm.h gpup_drm.c; do
    cmp "$root/kernel/gpup/$header" "$inputs/src/accelp-$module/$header"
done
# A single package owns every driver entry point. Private LLVM and IGC
# stay in their own loader paths even when they are installed together.
name=hyperv-accelp
pkg=$scratch/$name
base=$pkg/opt/accelp
doc=$pkg/usr/share/doc/$name
install -d "$base" "$doc" "$pkg/DEBIAN"
cp "$root/NOTICE.md" "$doc/copyright"
cp -a "$root/LICENSES" "$doc/"
cat >"$pkg/DEBIAN/control" <<EOF
Package: $name
Version: $version
Architecture: amd64
Maintainer: Hyper-V Accel-P contributors <noreply@users.noreply.github.com>
Section: graphics
Priority: optional
Depends: dkms, linux-headers-amd64, kmod, libc6 (>= 2.41), libstdc++6, libgcc-s1,
 libdrm2, libexpat1, libzstd1, zlib1g, libva2, libva-drm2, libvulkan1,
 libgbm1, libegl1, libgl1, libglx0, libx11-6, libx11-xcb1, libxext6, libxxf86vm1,
 libxcb1, libxcb-dri3-0, libxcb-present0, libxcb-xfixes0, libxcb-sync1,
 libxcb-randr0, libxcb-glx0, libxcb-shm0, libxcb-keysyms1, libxshmfence1,
 libwayland-client0, ocl-icd-libopencl1, libedit2, libffi8, libtinfo6,
 python3, weston, ffmpeg, vainfo, vulkan-tools, mesa-utils, clinfo, procps, htop
Conflicts: hyperv-gpup, hyperv-gpup-compiler, hyperv-gpup-rusticl
Replaces: hyperv-gpup, hyperv-gpup-compiler, hyperv-gpup-rusticl
Description: Hyper-V Accel-P graphics, media and Intel NPU support for Debian 13
 Includes the DRM DKMS source, Mesa driver, video interfaces, media compiler,
 Rusticl with private LLVM runtime, Wayland launcher and monitoring tools.
EOF
install -d "$pkg/usr/src" "$pkg/usr/bin" "$pkg/usr/lib/modules-load.d" "$base/config/media"
cp -a "$inputs/src/accelp-$module" "$pkg/usr/src/"
cp -a "$inputs/lib" "$base/"
cp -a "$inputs/licenses" "$doc/"
install -m644 "$root/native/gpup/VVC-NOTICES.txt" "$doc/licenses/"
install -m755 "$inputs/bin/accelp-probe" "$pkg/usr/bin/"
test "$base/lib/accelp.so" -ef "$base/lib/accelp_drv_video.so"
install -m644 "$root/scripts/configure-monitors.py" "$doc/"
install -m755 "$root/scripts"/accelp-{run,video} "$root/compat/wayland/accelp-wayland" "$pkg/usr/bin/"
install -d "$base/musl"
install -m644 "$inputs"/musl/{libva.so.2,libdrm.so.2} "$base/musl/"
ln "$base/lib/accelp.so" "$base/musl/accelp_drv_video.so"
echo accelp >"$pkg/usr/lib/modules-load.d/accelp.conf"

# A dedicated GPU-P guest needs matching EGL, GLX, GBM, libdrm and
# Gallium loaders. Keep the compiler, LLVM and musl runtimes private.
icd=/etc/vulkan/icd.d/intel_icd.x86_64.json
ldconf=/etc/ld.so.conf.d/00-accelp.conf
install -Dm644 "$root/packaging/intel_icd.x86_64.json" "$pkg$icd"
install -d "$pkg/etc/ld.so.conf.d" "$pkg/usr/lib/x86_64-linux-gnu/dri"
ln -s /opt/accelp/lib/accelp_drv_video.so "$pkg/usr/lib/x86_64-linux-gnu/dri/accelp_drv_video.so"
echo /opt/accelp/lib >"$pkg$ldconf"
printf '%s\n' "$icd" "$ldconf" >"$pkg/DEBIAN/conffiles"
echo 'activate-noawait ldconfig' >"$pkg/DEBIAN/triggers"
echo /opt/accelp/lib/accelp.so >"$base/config/media/accelp.icd"
echo '{"file_format_version":"1.0.0","ICD":{"library_path":"libEGL_mesa.so.0"}}' >"$base/config/egl.json"
cat >"$pkg/DEBIAN/preinst" <<'SH'
#!/bin/sh
set -eu
# Run before unregistering the previous sources. The meta-package tracks
# future releases but need not provide headers for the running kernel.
if [ ! -e "/lib/modules/$(uname -r)/build/Makefile" ]; then
    echo "Install linux-headers-$(uname -r) and linux-headers-amd64 before upgrading accelp." >&2
    exit 1
fi
# Earlier installations may already have the exact same loader entries.
# Do not adopt a different driver, earlier distro manifest or local override.
check_config() {
    if [ ! -e "$1" ] && [ ! -L "$1" ]; then return; fi
    if [ -L "$1" ] || [ ! -f "$1" ] ||
       ! printf '%s  %s\n' "$2" "$1" | sha256sum --quiet --check; then
        echo "Existing $1 differs from the Accel-P configuration. Check it before installation." >&2
        exit 1
    fi
}
icd=/etc/vulkan/icd.d/intel_icd.x86_64.json
check_config "$icd" @ICD_SHA@
check_config /etc/ld.so.conf.d/00-accelp.conf @LDCONF_SHA@
# A vendor SONAME must not alias a different Mesa build.
for lib in $(ldconfig -p | awk '$1 == "libgallium-26.3.2.so" {print $NF}'); do
    if [ -e "$lib" ] && ! test "$lib" -ef /opt/accelp/lib/accelp.so; then
        echo "Another Mesa build provides $lib. Resolve this loader conflict first." >&2
        exit 1
    fi
done
alias=/usr/lib/x86_64-linux-gnu/dri/accelp_drv_video.so
if { [ -e "$alias" ] || [ -L "$alias" ]; } &&
   [ "$(readlink "$alias" || :)" != /opt/accelp/lib/accelp_drv_video.so ]; then
    echo "Existing $alias is managed independently. Check it before installation." >&2
    exit 1
fi
p=/opt/accelp/musl/accelp_drv_video.so
if test -e "$p" && ! test "$p" -ef /opt/accelp/lib/accelp.so; then
    echo 'Existing media alias is managed independently. Check it before installation.' >&2
    exit 1
fi
# A package rename triggers the previous package's prerm remove.
# Leave any independently installed DKMS tree alone.
for file in /opt/accelp/musl/libva.so.2 /opt/accelp/musl/libdrm.so.2; do
    if [ -e "$file" ] || [ -L "$file" ]; then
        if ! dpkg-query -L hyperv-accelp 2>/dev/null | grep -Fxq "$file"; then
            echo "Existing $file is managed independently." >&2
            exit 1
        fi
    fi
done
SH
cat >"$pkg/DEBIAN/postinst" <<'SH'
#!/bin/sh
set -eu
[ "$1" = configure ] || exit 0
k=$(uname -r)
if [ ! -e /var/lib/dkms/accelp/@MODULE@/source ]; then dkms add accelp/@MODULE@; fi
dkms install accelp/@MODULE@ -k "$k"
# Also build for kernels staged for the next boot.
for tree in /lib/modules/*; do
    other=${tree##*/}
    [ "$other" != "$k" ] || continue
    [ -s "/boot/vmlinuz-$other" ] && [ -e "$tree/build/Makefile" ] || continue
    dkms install accelp/@MODULE@ -k "$other"
done
for alias in lib/accelp_drv_video.so lib/accelp_gbm.so lib/libgallium-26.3.2.so musl/accelp_drv_video.so; do
    test "/opt/accelp/$alias" -ef /opt/accelp/lib/accelp.so
done
echo 'No live module switch. Load accelp after the old module is idle and unloaded.'
SH
cat >"$pkg/DEBIAN/prerm" <<'SH'
#!/bin/sh
set -eu
if [ "$1" = remove ]; then
    if [ -e /var/lib/dkms/accelp/@MODULE@/source ]; then dkms remove accelp/@MODULE@ --all; fi
fi
SH
sed -i -e "s/@ICD_SHA@/$(sha256sum "$pkg$icd" | cut -d' ' -f1)/" \
       -e "s/@LDCONF_SHA@/$(sha256sum "$pkg$ldconf" | cut -d' ' -f1)/" "$pkg/DEBIAN/preinst"
sed -i "s/@MODULE@/$module/g" "$pkg"/DEBIAN/{postinst,prerm}
chmod +x "$pkg"/DEBIAN/{preinst,postinst,prerm}

install -d "$base/rusticl/vendors" "$base/rusticl/runtime" "$pkg/usr/bin"
(cd "$inputs/runtime"; sha256sum --quiet --strict -c "$root/packaging/rusticl-runtime.sha256")
while read -r _ file; do
    install -m644 "$inputs/runtime/$file" "$base/rusticl/runtime/"
done <"$root/packaging/rusticl-runtime.sha256"
install -m644 "$inputs/libRusticlOpenCL.so.1" "$base/rusticl/"
for file in revision builtins.sha256 LICENSE.TXT; do
    test -s "$inputs/licenses/mesa-libclc/$file"
done
cp -a "$inputs/runtime-licenses" "$doc/"
ln -s accelp-run "$pkg/usr/bin/accelp-rusticl"
install -m755 "$root/scripts/accelpctl" "$pkg/usr/bin/"
echo /opt/accelp/rusticl/libRusticlOpenCL.so.1 >"$base/rusticl/vendors/rusticl.icd"

(cd "$inputs/compiler"; sha256sum --quiet --strict -c "$root/packaging/compiler.sha256")
install -d "$base/compiler"
cp -a "$inputs/compiler/usr" "$base/compiler/"
(cd "$base/compiler"; find usr -type f -print0 | sort -z | xargs -0 sha256sum | cmp - "$root/packaging/compiler.sha256")
install -m644 "$inputs/igc-license" "$doc/"

(cd "$pkg"; find opt usr -type f -print0 | LC_ALL=C sort -z | xargs -0 md5sum > DEBIAN/md5sums)
chmod -R u=rwX,go=rX "$pkg"
# Count the payload in KiB, counting a hard-linked inode only once.
installed=$(cd "$pkg"; find etc opt usr -printf '%D:%i %y %s\n' |
    awk '!seen[$1]++ { n += ($2 == "f" || $2 == "l") ? int(($3+1023)/1024) : 1 } END { print n }')
printf 'Installed-Size: %s\n' "$installed" >>"$pkg/DEBIAN/control"
dpkg-deb --root-owner-group -Zxz -z6 --build "$pkg" "$dest/${name}_${version}_amd64.deb"
