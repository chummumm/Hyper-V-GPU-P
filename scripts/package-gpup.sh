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
version=0.9.0
module=0.4.0
start() {
    name=$1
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
Depends: $2
Description: Hyper-V GPU-P for Debian 13, $3
EOF
}
finish() {
    chmod -R u=rwX,go=rX "$pkg"
    dpkg-deb --root-owner-group -Zxz -z3 --build "$pkg" "$dest/${name}_${version}_amd64.deb"
}
start hyperv-gpup 'dkms, kmod, libdrm2, libexpat1, libzstd1, zlib1g, libva2, libva-drm2, libvulkan1, libxcb1, libx11-xcb1, libxcb-dri3-0, libxcb-present0, libxcb-xfixes0, libxcb-sync1, libxcb-randr0, libxcb-shm0, libxcb-keysyms1, libxshmfence1, libwayland-client0, libstdc++6, libgcc-s1, libc6 (>= 2.41), python3' 'DRM DKMS source and unified graphics and media driver'
install -d "$pkg/usr/src" "$pkg/usr/bin" "$pkg/usr/lib/modules-load.d" "$base/config/media"
cp -a "$inputs/src/gpup-$module" "$pkg/usr/src/"
cp -a "$inputs/lib" "$base/"
cp -a "$inputs/licenses" "$doc/"
test "$base/lib/gpup.so" -ef "$base/lib/gpup_drv_video.so"
install -m644 "$root/scripts/configure-monitors.py" "$doc/"
install -m755 "$root/scripts"/gpup-{run,video} "$root/compat/wayland/gpup-wayland" "$pkg/usr/bin/"
echo gpup >"$pkg/usr/lib/modules-load.d/gpup.conf"
echo /opt/gpup/lib/gpup.so >"$base/config/media/gpup.icd"
echo '{"file_format_version":"1.0.0","ICD":{"library_path":"libEGL_mesa.so.0"}}' >"$base/config/egl.json"
cat >"$pkg/DEBIAN/preinst" <<'SH'
#!/bin/sh
set -eu
test -d "/lib/modules/$(uname -r)/build" || { echo 'Install matching Linux headers first' >&2; exit 1; }
p=/opt/gpup/musl/gpup_drv_video.so
if test -e "$p" && ! test "$p" -ef /opt/gpup/lib/gpup.so; then
    echo 'Existing media alias is managed independently. Check it before installation.' >&2
    exit 1
fi
# 0.8.0 did not unregister its DKMS tree on upgrade. Do it before
# dpkg removes the package-owned sources and leaves a dangling entry.
if [ "$1" = upgrade ] && [ "$2" = 0.8.0 ] &&
   [ "$(readlink -f /var/lib/dkms/gpup/0.3.0/source)" = /usr/src/gpup-0.3.0 ] &&
   [ -f /usr/src/gpup-0.3.0/dkms.conf ]; then
    dkms remove gpup/0.3.0 --all
fi
SH
cat >"$pkg/DEBIAN/postinst" <<'SH'
#!/bin/sh
set -eu
[ "$1" = configure ] || exit 0
k=$(uname -r)
if [ ! -e /var/lib/dkms/gpup/0.4.0/source ]; then dkms add gpup/0.4.0; fi
dkms install gpup/0.4.0 -k "$k"
p=/opt/gpup/musl/gpup_drv_video.so
if test -e "$p"; then
    ln /opt/gpup/lib/gpup.so "$p.new-$$"
    mv -Tf "$p.new-$$" "$p"
fi
echo 'No live module switch. Load gpup when the GPU is idle.'
SH
cat >"$pkg/DEBIAN/prerm" <<'SH'
#!/bin/sh
set -eu
if [ "$1" = remove ]; then
    p=/opt/gpup/musl/gpup_drv_video.so
    if test "$p" -ef /opt/gpup/lib/gpup.so; then rm "$p"; fi
    if [ -e /var/lib/dkms/gpup/0.4.0/source ]; then dkms remove gpup/0.4.0 --all; fi
fi
SH
chmod +x "$pkg"/DEBIAN/{preinst,postinst,prerm}
finish

start hyperv-gpup-rusticl "hyperv-gpup (= $version), ocl-icd-libopencl1, libedit2, libffi8, libtinfo6" 'Rusticl and private LLVM runtime'
install -d "$base/rusticl/vendors" "$base/rusticl/runtime" "$pkg/usr/bin"
(cd "$inputs/runtime"; sha256sum --quiet --strict -c "$root/packaging/rusticl-runtime.sha256")
while read -r hash file; do
    install -m644 "$inputs/runtime/$file" "$base/rusticl/runtime/"
done <"$root/packaging/rusticl-runtime.sha256"
install -m644 "$inputs/libRusticlOpenCL.so.1" "$base/rusticl/"
cp -a "$inputs/runtime-licenses" "$doc/"
ln -s gpup-run "$pkg/usr/bin/gpup-rusticl"
echo /opt/gpup/rusticl/libRusticlOpenCL.so.1 >"$base/rusticl/vendors/rusticl.icd"
finish

start hyperv-gpup-compiler "hyperv-gpup (= $version), ocl-icd-libopencl1" 'private media OpenCL compiler'
(cd "$inputs/compiler"; sha256sum --quiet --strict -c "$root/packaging/compiler.sha256")
install -d "$base/compiler"
cp -a "$inputs/compiler/usr" "$base/compiler/"
(cd "$base/compiler"; find usr -type f -print0 | sort -z | xargs -0 sha256sum | cmp - "$root/packaging/compiler.sha256")
install -m644 "$inputs/igc-license" "$doc/"
finish
