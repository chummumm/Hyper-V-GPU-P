#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Optional, application-local musl builds. Do not install in system paths.
set -euo pipefail
test $# -eq 1 || { echo "usage: $0 output-directory" >&2; exit 2; }
root="$(cd "$(dirname "$0")/.." && pwd)"
: "${DRM_SRC:?absolute path to libdrm 2.4.124}" "${VA_SRC:?absolute path to libva 2.22.0}"
: "${VA:?absolute path to include directory with generated va/va_version.h}" "${DXG:?D3DKMT include directory}"
mkdir -p "$1/uapi"
cd "$1"
cc=${MUSL_CC:-musl-gcc}
sys=${KERNEL_UAPI:-/usr/include}
ln -sfn "$sys/linux" uapi/linux
ln -sfn "$sys/asm-generic" uapi/asm-generic
ln -sfn "$sys/x86_64-linux-gnu/asm" uapi/asm
python3 -B "$DRM_SRC/gen_table_fourcc.py" "$DRM_SRC/include/drm/drm_fourcc.h" generated_static_table_fourcc.h
patch --batch --fuzz=0 -s -o xf86drm.c "$DRM_SRC/xf86drm.c" <"$root/compat/libdrm/gpup-id.patch"
patch --batch --fuzz=0 -s -o va.c "$VA_SRC/va/va.c" <"$root/compat/libva/gpup-loader.patch"
common=(-O2 -fPIC -shared -std=gnu11 -D_GNU_SOURCE -Wl,-z,defs,-z,now,-z,relro)
"$cc" "${common[@]}" -fvisibility=hidden -DHAVE_VISIBILITY=1 -DMAJOR_IN_SYSMACROS=1 \
   -DHAVE_OPEN_MEMSTREAM=1 -DHAVE_LIBDRM_ATOMIC_PRIMITIVES=1 -I. -I"$DRM_SRC" \
   -I"$DRM_SRC/include/drm" -isystem uapi -I"$root/kernel/gpup" -I"$root/kernel/dxgdrm" \
   -I"$root/native/gpup" -I"$DXG" "$root/compat/libdrm/gpup-ids.c" xf86drm.c \
   "$DRM_SRC"/xf86drm{Hash,Mode,Random,SL}.c -Wl,-soname,libdrm.so.2 -o libdrm.so.2
"$cc" "${common[@]}" -pthread -I"$VA" -I"$VA_SRC/va" -I"$VA_SRC" -DHAVE_SECURE_GETENV \
   -DSYSCONFDIR='"/etc"' -DVA_DRIVERS_PATH='"/usr/lib/dri"' va.c "$VA_SRC"/va/va_{compat,str,trace}.c \
   -Wl,-soname,libva.so.2 -Wl,--version-script,"$VA_SRC/va/libva.syms" -o libva.so.2
