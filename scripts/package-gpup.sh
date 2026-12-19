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
version=0.12.0
module=$(sed -n 's/^PACKAGE_VERSION="\([0-9.]*\)"$/\1/p' "$root/kernel/gpup/dkms.conf")
[[ $module =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
cmp "$root/kernel/gpup/dkms.conf" "$inputs/src/gpup-$module/dkms.conf"
for header in intel_devices.h dxgdrm.h gpup_drm.h gpup_drm.c; do
    cmp "$root/kernel/gpup/$header" "$inputs/src/gpup-$module/$header"
done
# A single package owns every driver entry point. Private LLVM and IGC
# stay in their own loader paths even when they are installed together.
name=hyperv-gpup
pkg=$scratch/$name
base=$pkg/opt/gpup
doc=$pkg/usr/share/doc/$name
install -d "$base" "$doc" "$pkg/DEBIAN"
cp "$root/NOTICE.md" "$doc/copyright"
cp -a "$root/LICENSES" "$doc/"
cat >"$pkg/DEBIAN/control" <<EOF
Package: $name
Version: $version
Architecture: amd64
Maintainer: Hyper-V GPU-P contributors <noreply@users.noreply.github.com>
Section: graphics
Priority: optional
Depends: dkms, linux-headers-amd64, kmod, libc6 (>= 2.41), libstdc++6, libgcc-s1,
 libdrm2, libexpat1, libzstd1, zlib1g, libva2, libva-drm2, libvulkan1,
 libgbm1, libegl1, libgl1, libglx0, libx11-6, libx11-xcb1, libxext6, libxxf86vm1,
 libxcb1, libxcb-dri3-0, libxcb-present0, libxcb-xfixes0, libxcb-sync1,
 libxcb-randr0, libxcb-glx0, libxcb-shm0, libxcb-keysyms1, libxshmfence1,
 libwayland-client0, ocl-icd-libopencl1, libedit2, libffi8, libtinfo6,
 python3, weston, ffmpeg, vainfo, vulkan-tools, mesa-utils, clinfo, procps, htop
Provides: hyperv-gpup-compiler (= $version), hyperv-gpup-rusticl (= $version)
Conflicts: hyperv-gpup-compiler, hyperv-gpup-rusticl
Replaces: hyperv-gpup-compiler, hyperv-gpup-rusticl
Description: Intel Hyper-V GPU-P graphics, media and compute for Debian 13
 Includes the DRM DKMS source, Mesa driver, video interfaces, media compiler,
 Rusticl with private LLVM runtime, Wayland launcher and monitoring tools.
EOF
install -d "$pkg/usr/src" "$pkg/usr/bin" "$pkg/usr/lib/modules-load.d" "$base/config/media"
cp -a "$inputs/src/gpup-$module" "$pkg/usr/src/"
cp -a "$inputs/lib" "$base/"
cp -a "$inputs/licenses" "$doc/"
install -m644 "$root/native/gpup/VVC-NOTICES.txt" "$doc/licenses/"
install -m755 "$inputs/bin/gpup-probe" "$pkg/usr/bin/"
test "$base/lib/gpup.so" -ef "$base/lib/gpup_drv_video.so"
install -m644 "$root/scripts/configure-monitors.py" "$doc/"
install -m755 "$root/scripts"/gpup-{run,video} "$root/compat/wayland/gpup-wayland" "$pkg/usr/bin/"
install -d "$base/musl"
install -m644 "$inputs"/musl/{libva.so.2,libdrm.so.2} "$base/musl/"
ln "$base/lib/gpup.so" "$base/musl/gpup_drv_video.so"
echo gpup >"$pkg/usr/lib/modules-load.d/gpup.conf"

# A dedicated GPU-P guest needs matching EGL, GLX, GBM, libdrm and
# Gallium loaders. Keep the compiler, LLVM and musl runtimes private.
icd=/etc/vulkan/icd.d/intel_icd.x86_64.json
ldconf=/etc/ld.so.conf.d/00-gpup.conf
install -Dm644 "$root/packaging/intel_icd.x86_64.json" "$pkg$icd"
install -d "$pkg/etc/ld.so.conf.d" "$pkg/usr/lib/x86_64-linux-gnu/dri"
ln -s /opt/gpup/lib/gpup_drv_video.so "$pkg/usr/lib/x86_64-linux-gnu/dri/gpup_drv_video.so"
echo /opt/gpup/lib >"$pkg$ldconf"
printf '%s\n' "$icd" "$ldconf" >"$pkg/DEBIAN/conffiles"
echo 'activate-noawait ldconfig' >"$pkg/DEBIAN/triggers"
echo /opt/gpup/lib/gpup.so >"$base/config/media/gpup.icd"
echo '{"file_format_version":"1.0.0","ICD":{"library_path":"libEGL_mesa.so.0"}}' >"$base/config/egl.json"
cat >"$pkg/DEBIAN/preinst" <<'SH'
#!/bin/sh
set -eu
# Run before unregistering the previous sources. The meta-package tracks
# future releases but need not provide headers for the running kernel.
if [ ! -e "/lib/modules/$(uname -r)/build/Makefile" ]; then
    echo "Install linux-headers-$(uname -r) and linux-headers-amd64 before upgrading gpup." >&2
    exit 1
fi
# Earlier installations may already have the exact same loader entries.
# Do not adopt a different driver, earlier distro manifest or local override.
check_config() {
    if [ ! -e "$1" ] && [ ! -L "$1" ]; then return; fi
    if [ -L "$1" ] || [ ! -f "$1" ] ||
       ! printf '%s  %s\n' "$2" "$1" | sha256sum --quiet --check; then
        echo "Existing $1 differs from the GPU-P configuration. Check it before installation." >&2
        exit 1
    fi
}
icd=/etc/vulkan/icd.d/intel_icd.x86_64.json
# Accept the previous unmodified ICD only when replacing our own package.
if [ "$1" = upgrade ] && [ ! -L "$icd" ] && [ -f "$icd" ] &&
   dpkg-query -L hyperv-gpup | grep -Fxq "$icd" &&
   [ "$(sha256sum "$icd" | cut -d' ' -f1)" = b5ce7ddfd9ec41a15f6f0234e7347acf513d2d03bfcca801dc50a6cf5b36aa80 ]; then
    :
else
    check_config "$icd" @ICD_SHA@
fi
check_config /etc/ld.so.conf.d/00-gpup.conf @LDCONF_SHA@
# A vendor SONAME must not alias a different Mesa build.
for lib in $(ldconfig -p | awk '$1 == "libgallium-26.3.2.so" {print $NF}'); do
    if [ -e "$lib" ] && ! test "$lib" -ef /opt/gpup/lib/gpup.so; then
        echo "Another Mesa build provides $lib. Resolve this loader conflict first." >&2
        exit 1
    fi
done
alias=/usr/lib/x86_64-linux-gnu/dri/gpup_drv_video.so
if { [ -e "$alias" ] || [ -L "$alias" ]; } &&
   [ "$(readlink "$alias" || :)" != /opt/gpup/lib/gpup_drv_video.so ]; then
    echo "Existing $alias is managed independently. Check it before installation." >&2
    exit 1
fi
p=/opt/gpup/musl/gpup_drv_video.so
if test -e "$p" && ! test "$p" -ef /opt/gpup/lib/gpup.so; then
    echo 'Existing media alias is managed independently. Check it before installation.' >&2
    exit 1
fi
# Before the first integrated package the two musl libraries could be
# installed manually. Only adopt the release copies or package-owned files.
check_legacy_lib() {
    file="/opt/gpup/musl/$1"
    if [ ! -e "$file" ] && [ ! -L "$file" ]; then return; fi
    if dpkg-query -L hyperv-gpup 2>/dev/null | grep -Fxq "$file"; then return; fi
    if [ -L "$file" ] || ! printf '%s  %s\n' "$2" "$file" | sha256sum --quiet --check; then
        echo "Existing $file is managed independently. Check it before installation." >&2
        exit 1
    fi
}
check_legacy_lib libva.so.2 c5719f236d9d47f1bc3cc3559dc2558156e2522ee922909697d4e9c1108f6e07
check_legacy_lib libdrm.so.2 ccf1c5cb8e1a297fe301a150fbcd0537c874cecb52721f949b275023bbb06938
# Remove an old package-owned tree while its sources are still present.
# Never unregister a DKMS tree that points elsewhere.
if [ "$1" = upgrade ]; then
    case "$2" in
        0.8.0) old=0.3.0 ;;
        0.9.0) old=0.4.0 ;;
        0.10.0) old=0.5.0 ;;
        *) exit 0 ;;
    esac
    if [ -L "/var/lib/dkms/gpup/$old/source" ] &&
       [ "$(readlink -f "/var/lib/dkms/gpup/$old/source")" = "/usr/src/gpup-$old" ] &&
       [ -f "/usr/src/gpup-$old/dkms.conf" ]; then
        dkms remove "gpup/$old" --all
    fi
fi
SH
cat >"$pkg/DEBIAN/postinst" <<'SH'
#!/bin/sh
set -eu
[ "$1" = configure ] || exit 0
k=$(uname -r)
if [ ! -e /var/lib/dkms/gpup/@MODULE@/source ]; then dkms add gpup/@MODULE@; fi
dkms install gpup/@MODULE@ -k "$k"
# Upgrading gpup unregisters the old version for all kernels. A kernel
# already installed for the next boot will not trigger its hooks again.
for tree in /lib/modules/*; do
    other=${tree##*/}
    [ "$other" != "$k" ] || continue
    [ -s "/boot/vmlinuz-$other" ] && [ -e "$tree/build/Makefile" ] || continue
    dkms install gpup/@MODULE@ -k "$other"
done
for alias in lib/gpup_drv_video.so lib/gpup_gbm.so lib/libgallium-26.3.2.so musl/gpup_drv_video.so; do
    test "/opt/gpup/$alias" -ef /opt/gpup/lib/gpup.so
done
echo 'No live module switch. Load gpup when the GPU is idle.'
SH
cat >"$pkg/DEBIAN/prerm" <<'SH'
#!/bin/sh
set -eu
if [ "$1" = remove ]; then
    if [ -e /var/lib/dkms/gpup/@MODULE@/source ]; then dkms remove gpup/@MODULE@ --all; fi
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
ln -s gpup-run "$pkg/usr/bin/gpup-rusticl"
echo /opt/gpup/rusticl/libRusticlOpenCL.so.1 >"$base/rusticl/vendors/rusticl.icd"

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
