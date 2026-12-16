#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
objects=false
if [[ ${1:-} == --objects-only ]]; then objects=true; shift; fi
test $# -eq 1 || { echo "Usage: $0 [--objects-only] output-dir" >&2;exit 2; }
root="$(cd "$(dirname "$0")/.." && pwd)"
src="$root/native/gpup"
mkdir -p "$1" && cd "$1"
: "${MESA:?Mesa source}" "${DXG:?D3DKMT include directory}"
: "${IGT:?IGT GPU Tools 2.0 source}"
python3 -B "$src/prepare-igt.py" "$IGT"
python3 -B "$src/prepare-compute.py"
python3 -B "$src/prepare-pq.py" "$IGT"
python3 -B "$src/prepare-hevc.py" "$MESA"
python3 -B "$src/prepare-av1.py" "$MESA"
VA=${VA:-/usr/include}
DRMINC=${DRMINC:-/usr/include/libdrm}
gen="$MESA/src/intel/genxml"
python3 -B "$src/stubs.py" "$VA/va/va_backend.h"
python3 -B "$gen/gen_pack_header.py" "$gen/gen125.xml" --engines=video --pack > gen125_video_pack.h
cat > build.ninja <<NINJA
rule cc
  command = ${CC:-cc} -O2 -fPIC -pthread -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -DHAVE_ENDIAN_H -DHAVE_STRUCT_TIMESPEC -DHAVE___BUILTIN_CLZ -DHAVE___BUILTIN_CTZ -DHAVE___BUILTIN_POPCOUNT -DHAVE___BUILTIN_EXPECT -I. -isystem "$IGT/lib" \$extra -I"$root/kernel/gpup" -I"$root/kernel/dxgdrm" -isystem "$DRMINC" -isystem "$VA" -isystem "$MESA/src" -isystem "$MESA/include" -isystem "$gen" -I"$DXG" -MMD -MF \$out.d -c \$in -o \$out
  depfile = \$out.d
rule link
  command = ${CC:-cc} -shared -pthread -Wl,--version-script="$src/exports.map" -Wl,-z,defs \$in -lm -o \$out
build va.o: cc $src/driver.c
build gbm.o: cc $src/gbm.c
build gfx.o: cc $src/render.c
  extra = -Wno-unused-variable -Wno-unused-but-set-variable
build vk_probe.o: cc $src/vk_probe.c
build cl.o: cc $src/opencl.c
  extra = -Wno-unused-function
build b3.o: cc $MESA/src/util/blake3/blake3.c
build b3_portable.o: cc $MESA/src/util/blake3/blake3_portable.c
  extra = -Wno-unused-function
build b3_dispatch.o: cc $MESA/src/util/blake3/blake3_dispatch.c
  extra = -Wno-unused-function -DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_AVX512
build gpup.so: link va.o gbm.o gfx.o vk_probe.o cl.o b3.o b3_portable.o b3_dispatch.o | $src/exports.map
NINJA
if "$objects"; then
  ninja -f build.ninja va.o gbm.o gfx.o cl.o b3.o b3_portable.o b3_dispatch.o
  exit 0
fi
ninja -f build.ninja
for alias in gpup_drv_video.so gpup_gbm.so; do
  if [[ -e "$alias" || -L "$alias" ]]; then
    [[ -L "$alias" && $(readlink "$alias") == gpup.so ]] ||
      { echo "Refusing to replace unrelated $alias" >&2; exit 1; }
  else
    ln -s gpup.so "$alias"
  fi
done
