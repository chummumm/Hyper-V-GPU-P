#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Usage: build-gpup-iris.sh NATIVE_OBJECTS NEW_OUTPUT [meson setup options...]
set -euo pipefail
(( $# >= 2 )) || { echo "Expected native build directory and new output directory" >&2; exit 2; }
: "${MESA:?Mesa 26.3.2 source}" "${DRM_SRC:?libdrm 2.4.124 source}" "${DXG:?D3DKMT include directory}"
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/mesa/iris
native=$(realpath "$1")
drm=$(realpath "$DRM_SRC")
dxg=$(realpath "$DXG")
mesa=$(realpath "$MESA")
out=$(realpath -m "$2")
shift 2
version=26.3.2
[[ $(cat "$mesa/VERSION") == "$version" ]] || { echo "Expected Mesa $version" >&2; exit 2; }
test ! -e "$out" && test ! -L "$out" || { echo "Use a new output directory" >&2; exit 2; }
case "$out/" in "$mesa/"*) echo "Output must be outside Mesa source" >&2; exit 2;; esac
mkdir -p "$out"/{src,lib,drm}
cp -a "$mesa/." "$out/src/"
cd "$out/src"
patch -s --batch --fuzz=0 -p1 <"$src/mesa-$version.patch"
patch -s --batch --fuzz=0 -p1 <"$src/queues.patch"
patch -s --batch --fuzz=0 -p1 <"$src/buffer-read.patch"
patch -s --batch --fuzz=0 -p1 <"$src/core14.patch"
patch -s --batch --fuzz=0 -p1 <"$src/loader.patch"
patch -s --batch --fuzz=0 -p1 <"$src/gbm-display.patch"
patch -s --batch --fuzz=0 -p1 <"$src/image-layout.patch"
patch -s --batch --fuzz=0 -p1 <"$src/wait-loss.patch"
cp "$src/gpup_anv.c" "$src/gpup_external.h" src/intel/vulkan/
dest=src/gallium/drivers/iris/gpup
mkdir "$dest"
cp "$src"/{wddm.c,wddm.h,iris_gpup.h,render-client.h} "$root/native/gpup"/{device.h,transport.h,nodes.h,hw.h,backend.h,intel_backend.h,intel_targets.h,arl_backend.h,arl_abi.h} \
   "$root"/kernel/gpup/{gpup_drm.h,dxgdrm.h,intel_devices.h} "$dxg/d3dkmthk.h" "$dest/"
if [[ ${GPUP_RUSTICL_ONLY:-0} == 1 ]]; then
   patch -s --batch --fuzz=0 -p1 < "$root/mesa/rusticl/va-sharing.patch"
   patch -s --batch --fuzz=0 -p1 < "$root/mesa/rusticl/gpup-vm.patch"
   clc=$(realpath -e "${GPUP_CLC:?run scripts/build-mesa-libclc.sh first}")
   export PKG_CONFIG_PATH="$clc/prefix/share/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
   builtins="$clc/prefix/share/mesa-clc"
   [[ $(pkg-config --variable=libexecdir mesa-libclc) == "$builtins" ]]
   (cd "$builtins"; sha256sum --strict -c "$clc/builtins.sha256")
   cd "$out"
   meson setup build src --prefix=/opt/accelp --libdir=lib \
      -Dbuildtype=plain -Ddebug=false -Db_ndebug=true -Dc_args="-O1 -include $src/c23.h" \
      -Dcpp_args="-O1 -include $src/c23.h" -Dgallium-drivers=iris -Dgallium-rusticl=true \
      -Dllvm=enabled -Ddraw-use-llvm=false -Dstatic-libclc=all -Dmesa-clc-bundle-headers=enabled \
      -Dvulkan-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled \
      -Dgallium-va=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
      -Dlibunwind=disabled -Dzstd=disabled --wrap-mode=nodownload "$@"
   # No silent fallback to libclc from the distribution or dynamic loading.
   for spv in spirv-mesa3d-.spv spirv64-mesa3d-.spv; do
      grep -Fq "$builtins/$spv" build/build.ninja || exit 1
   done
   target=src/gallium/targets/rusticl/libRusticlOpenCL.so.1.0.0
   ninja -C build "$target"
   "${STRIP:-strip}" -s -o lib/libRusticlOpenCL.so.1 "build/$target"
   chrpath -d lib/libRusticlOpenCL.so.1
   exit 0
fi
"${LD:-ld}" -r "$native"/{va,gbm,gfx,cl}.o -o src/gallium/targets/dri/gpup_native.o
cd "$out"
# The public GL/VA/Vulkan entry points live in the same ELF. Keep
# conversions compatible with late loading in both glibc and musl.
meson setup build src --prefix=/opt/accelp --libdir=lib \
   -Dc_args="-O1 -include $src/c23.h" -Dcpp_args="-O1 -include $src/c23.h" \
   -Dgbm-backends-path=/opt/accelp/lib/gbm -Ddri-drivers-path=/opt/accelp/lib/dri \
   -Dlibunwind=disabled -Dzstd=disabled -Dintel-rt=disabled -Dbuildtype=plain -Ddebug=false -Db_ndebug=true \
   -Dplatforms=x11,wayland -Dglx=dri -Dglvnd=enabled -Dgallium-drivers=iris \
   -Dgallium-va=disabled -Dvulkan-drivers=intel -Ddraw-use-llvm=false -Degl=enabled \
   -Dgbm=enabled -Dopengl=true -Dgles1=disabled -Dgles2=enabled --wrap-mode=nodownload "$@"
name=libgallium-$version.so
ninja -C build "src/gallium/targets/dri/$name" src/gbm/libgbm.so.1.0.0 \
   src/gbm/backends/dri/dri_gbm.so src/egl/libEGL_mesa.so.0.0.0 \
   src/glx/libGLX_mesa.so.0.0.0 src/gallium/targets/dril/libdril_dri.so
install -d lib/{gbm,dri}
stage() {
   install -m 0644 "build/src/$1" "lib/$2"
   chrpath -d "lib/$2"
   "${STRIP:-strip}" -s "lib/$2"
}
stage "gallium/targets/dri/$name" accelp.so
stage gallium/targets/dril/libdril_dri.so dri/libdril_dri.so
stage gbm/backends/dri/dri_gbm.so gbm/dri_gbm.so
stage gbm/libgbm.so.1 libgbm.so.1
stage egl/libEGL_mesa.so.0 libEGL_mesa.so.0
stage glx/libGLX_mesa.so.0 libGLX_mesa.so.0
ln -s libdril_dri.so lib/dri/iris_dri.so
# Fail the build if the host ABI leaked back into the result.
readelf -dW lib/accelp.so >driver.dynamic
readelf --dyn-syms -W lib/accelp.so >driver.symbols
if grep -Eq 'STATIC_TLS|RPATH|RUNPATH' driver.dynamic ||
   grep -Eq 'UND +(__isoc23_|wl_display_dispatch_queue_timeout|wl_display_create_queue_with_name|wl_fixes_interface)' driver.symbols; then
   echo "Runtime ABI mismatch, inspect driver.dynamic and driver.symbols" >&2
   exit 1
fi
for sym in __vaDriverInit_1_22 gbmint_get_backend vk_icdGetInstanceProcAddr clIcdGetPlatformIDsKHR _mesa_glapi_set_context; do
   grep -Eq "GLOBAL +DEFAULT +[0-9]+ +$sym(@|$)" driver.symbols || { echo "Missing $sym" >&2; exit 1; }
done
ln lib/accelp.so "lib/$name"
ln lib/accelp.so lib/accelp_drv_video.so
# The normal backend search uses the gbm subdirectory. Keep the explicit
# GBM_BACKENDS_PATH entry for existing launchers as well.
ln lib/accelp.so lib/accelp_gbm.so
ln -s ../accelp_gbm.so lib/gbm/accelp_gbm.so
# A relative path keeps the private ICD manifest relocatable.
cp "$src/accelp_icd.json" lib/
cd "$out/drm"
patch --batch --fuzz=0 -s -o xf86drm.c "$drm/xf86drm.c" <"$root/compat/libdrm/gpup-fd.patch"
python3 -B "$drm/gen_table_fourcc.py" "$drm/include/drm/drm_fourcc.h" generated_static_table_fourcc.h
"${CC:-cc}" -O2 -fPIC -shared -std=gnu11 -D_GNU_SOURCE -Wl,-z,defs,-z,now,-z,relro \
   -fvisibility=hidden -DHAVE_VISIBILITY=1 -DMAJOR_IN_SYSMACROS=1 \
   -DHAVE_OPEN_MEMSTREAM=1 -DHAVE_LIBDRM_ATOMIC_PRIMITIVES=1 \
   -I. -I"$drm" -I"$drm/include/drm" -I"$root/kernel/gpup" \
   xf86drm.c "$drm"/xf86drm{Hash,Mode,Random,SL}.c -Wl,-soname,libdrm.so.2 -o ../lib/libdrm.so.2
cd "$out/lib"
sha256sum accelp.so libdrm.so.2
