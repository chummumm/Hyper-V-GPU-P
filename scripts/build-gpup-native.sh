#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
test $# -eq 1 || { echo "Usage: $0 output-dir" >&2;exit 2; }
root="$(cd "$(dirname "$0")/.." && pwd)"
src="$root/native/gpup"
mkdir -p "$1" && cd "$1"
: "${MESA:?Mesa source}" "${NEO:?Intel compute-runtime source}" "${GMM:?gmmlib source}" "${DXG:?D3DKMT include directory}"
: "${IGT:?IGT GPU Tools 2.0 source}"
python3 -B "$src/prepare-igt.py" "$IGT"
VA=${VA:-/usr/include}
DRMINC=${DRMINC:-/usr/include/libdrm}
gen="$MESA/src/intel/genxml"
python3 -B "$src/stubs.py" "$VA/va/va_backend.h"
python3 -B "$gen/gen_pack_header.py" "$gen/gen125.xml" --engines=video --pack > gen125_video_pack.h
cat > build.ninja <<NINJA
rule cc
  command = ${CC:-cc} -O2 -fPIC -pthread -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -DHAVE_ENDIAN_H -DHAVE_STRUCT_TIMESPEC -DHAVE___BUILTIN_CLZ -DHAVE___BUILTIN_CTZ -DHAVE___BUILTIN_POPCOUNT -DHAVE___BUILTIN_EXPECT -I. -isystem "$IGT/lib" \$extra -I"$root/kernel/gpup" -I"$root/kernel/dxgdrm" -isystem "$DRMINC" -isystem "$VA" -isystem "$MESA/src" -isystem "$MESA/include" -isystem "$gen" -I"$DXG" -MMD -MF \$out.d -c \$in -o \$out
  depfile = \$out.d
rule cxx
  command = ${CXX:-c++} -std=c++20 -O2 -fPIC -I "$GMM/Source/inc/umKmInc" -I "$NEO/shared/wsl_compute_helper/source" -MMD -MF \$out.d -c \$in -o \$out
  depfile = \$out.d
rule link
  command = ${CXX:-c++} -shared -pthread -Wl,--version-script="$src/exports.map" -Wl,-z,defs \$in -ldl -o \$out
build va.o: cc $src/driver.c
build context.o: cxx $src/context.cpp
build gfx.o: cc $src/render.c
  extra = -Wno-unused-variable -Wno-unused-but-set-variable
build vk_probe.o: cc $src/vk_probe.c
build gpup.so: link va.o context.o gfx.o vk_probe.o | $src/exports.map
NINJA
ninja -f build.ninja
if [[ -e gpup_drv_video.so || -L gpup_drv_video.so ]]; then
  [[ -L gpup_drv_video.so && $(readlink gpup_drv_video.so) == gpup.so ]] ||
    { echo "Refusing to replace unrelated VA driver" >&2; exit 1; }
else
  ln -s gpup.so gpup_drv_video.so
fi
