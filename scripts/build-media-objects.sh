#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
test $# -eq 1 || { echo "Usage: $0 output-dir" >&2;exit 2; }
root="$(cd "$(dirname "$0")/.." && pwd)"
src="$root/native/gpup"
mkdir -p "$1" && cd "$1"
: "${MESA:?Mesa source}" "${DXG:?D3DKMT include directory}"
: "${IGT:?IGT GPU Tools 2.0 source}"
python3 -B "$src/prepare-igt.py" "$IGT"
python3 -B "$src/prepare-compute.py"
python3 -B "$src/prepare-pq.py" "$IGT"
python3 -B "$src/prepare-xelp.py" "$MESA"
python3 -B "$src/prepare-hevc.py" "$MESA"
python3 -B "$src/prepare-av1.py" "$MESA"
VA=${VA:-/usr/include}
DRMINC=${DRMINC:-/usr/include/libdrm}
gen="$MESA/src/intel/genxml"
python3 -B "$src/stubs.py" "$VA/va/va_backend.h"
for ip in 120:gen120 125:gen125 200:xe2 300:xe3 350:xe3p; do
  python3 -B "$gen/gen_pack_header.py" "$gen/${ip#*:}.xml" --engines=video --pack > "gen${ip%:*}_video_pack.h"
  python3 -B "$gen/gen_pack_header.py" "$gen/${ip#*:}.xml" --engines=render,blitter,compute --pack > "gen${ip%:*}_compute_pack.h"
done
cat > build.ninja <<NINJA
rule cc
  command = ${CC:-cc} -O2 -fPIC -pthread -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -DHAVE_ENDIAN_H -DHAVE_STRUCT_TIMESPEC -DHAVE___BUILTIN_CLZ -DHAVE___BUILTIN_CTZ -DHAVE___BUILTIN_POPCOUNT -DHAVE___BUILTIN_EXPECT -I. -isystem "$IGT/lib" \$extra -I"$root/kernel/gpup" -isystem "$DRMINC" -isystem "$VA" -isystem "$MESA/src" -isystem "$MESA/include" -isystem "$gen" -I"$DXG" -MMD -MF \$out.d -c \$in -o \$out
  depfile = \$out.d
rule partial
  command = ${CC:-cc} -nostdlib -r -o \$out \$in
build va_frontend.o: cc $src/driver.c
build media120.o: cc $src/media_gen.c
  extra = -DGFX_VERx10=120 -Wno-unused-function
build media200.o: cc $src/media_gen.c
  extra = -DGFX_VERx10=200 -Wno-unused-function
build media300.o: cc $src/media_gen.c
  extra = -DGFX_VERx10=300 -Wno-unused-function
build media350.o: cc $src/media_gen.c
  extra = -DGFX_VERx10=350 -Wno-unused-function
build va.o: partial va_frontend.o media120.o media200.o media300.o media350.o
build gbm.o: cc $src/gbm.c
build gfx.o: partial render.o compute.o cs120.o cs125.o cs200.o cs300.o cs350.o
build compute.o: cc $src/compute.c
build cs120.o: cc $src/compute_gen.c
  extra = -DGFX_VERx10=120
build cs125.o: cc $src/compute_gen.c
  extra = -DGFX_VERx10=125
build cs200.o: cc $src/compute_gen.c
  extra = -DGFX_VERx10=200
build cs300.o: cc $src/compute_gen.c
  extra = -DGFX_VERx10=300
build cs350.o: cc $src/compute_gen.c
  extra = -DGFX_VERx10=350
build render.o: cc $src/render.c
  extra = -Wno-unused-variable -Wno-unused-but-set-variable
build cl.o: cc $src/opencl.c
  extra = -Wno-unused-function
NINJA
ninja -f build.ninja
