#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Usage: build-gpup-iris.sh NATIVE_OBJECTS NEW_OUTPUT [meson setup options...]
set -euo pipefail
(( $# >= 2 )) || { echo "Expected native build directory and new output directory" >&2; exit 2; }
: "${MESA25:?Debian Mesa 25.0.7-2+deb13u1 source}" "${DRM_SRC:?libdrm 2.4.124 source}" "${DXG:?D3DKMT include directory}"
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/mesa/iris
native=$(realpath "$1")
drm=$(realpath "$DRM_SRC")
dxg=$(realpath "$DXG")
mesa=$(realpath "$MESA25")
out=$(realpath -m "$2")
shift 2
test "$(head -1 "$mesa/debian/changelog" | cut -d' ' -f2)" = '(25.0.7-2+deb13u1)'
test "$(cat "$mesa/VERSION")" = 25.0.7
test ! -e "$out" && test ! -L "$out" || { echo "Use a new output directory" >&2; exit 2; }
case "$out/" in "$mesa/"*) echo "Output must be outside Mesa source" >&2; exit 2;; esac
mkdir -p "$out"/{src,lib,drm}
cp -a "$mesa/." "$out/src/"
cd "$out/src"
patch -s --batch --fuzz=0 -p1 <"$src/mesa-25.0.7.patch"
# Match Debian's DRI loader symbol version, as in debian/rules.
printf '%s\n' '25.0.7-2+deb13u1' > VERSION
dest=src/gallium/drivers/iris/gpup
mkdir "$dest"
cp "$src"/{wddm.c,wddm.h,iris_gpup.h} "$root/native/gpup"/{device.h,transport.h,nodes.h,arl_abi.h} \
   "$root"/kernel/{gpup/gpup_drm.h,dxgdrm/dxgdrm.h} "$dxg/d3dkmthk.h" "$dest/"
# Keep the media code's private hash implementation separate from Gallium's.
"${LD:-ld}" -r "$native"/{va,gbm,gfx,vk_probe,cl,b3,b3_portable,b3_dispatch}.o -o "$out/media.o"
"${OBJCOPY:-objcopy}" --wildcard --localize-symbol='blake3_*' "$out/media.o" src/gallium/targets/dri/gpup_native.o
cd "$out"
meson setup build src --libdir=lib -Dbuildtype=release -Db_ndebug=true \
   -Dplatforms=x11,wayland -Dglx=dri -Dglvnd=enabled -Dgallium-drivers=iris \
   -Dgallium-va=disabled -Dvulkan-drivers= -Ddraw-use-llvm=false -Degl=enabled \
   -Dgbm=enabled -Dopengl=true -Dgles1=disabled -Dgles2=enabled --wrap-mode=nodownload "$@"
name=libgallium-25.0.7-2+deb13u1.so
ninja -C build "src/gallium/targets/dri/$name"
install -m 0644 "build/src/gallium/targets/dri/$name" lib/gpup.so
ln lib/gpup.so "lib/$name"
ln lib/gpup.so lib/gpup_drv_video.so
cd "$out/drm"
patch --batch --fuzz=0 -s -o xf86drm.c "$drm/xf86drm.c" <"$root/compat/libdrm/gpup-fd.patch"
python3 -B "$drm/gen_table_fourcc.py" "$drm/include/drm/drm_fourcc.h" generated_static_table_fourcc.h
"${CC:-cc}" -O2 -fPIC -shared -std=gnu11 -D_GNU_SOURCE -Wl,-z,defs,-z,now,-z,relro \
   -fvisibility=hidden -DHAVE_VISIBILITY=1 -DMAJOR_IN_SYSMACROS=1 \
   -DHAVE_OPEN_MEMSTREAM=1 -DHAVE_LIBDRM_ATOMIC_PRIMITIVES=1 \
   -I. -I"$drm" -I"$drm/include/drm" -I"$root/kernel/gpup" -I"$root/kernel/dxgdrm" \
   xf86drm.c "$drm"/xf86drm{Hash,Mode,Random,SL}.c -Wl,-soname,libdrm.so.2 -o ../lib/libdrm.so.2
cd "$out/lib"
sha256sum gpup.so libdrm.so.2
