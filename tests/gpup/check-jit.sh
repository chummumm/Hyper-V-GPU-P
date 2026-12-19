#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Compile the same workload for each AOT target through the media ICD.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "${1:?objects directory}"
OCLOC=$(command -v "${OCLOC:-ocloc}")
export OCLOC
: "${OCLOC:?provide the pinned compiler}"
export GPUP_OCLOC_LIBDIR=${GPUP_OCLOC_LIBDIR:-${LD_LIBRARY_PATH:-}}
unset GPUP_CL_CACHE_DIR
cat >jit.ninja <<NINJA
include build.ninja
build xe-jit.o: cc $root/tests/gpup/xe-jit.c
  extra = -Wno-unused-function
rule cl
  command = ./xe-jit "\$\$OCLOC" \$device
  description = JIT \$device
NINJA
mapfile -t ids < <(sed -n 's/^ *X([^,]*, *0x\([[:xdigit:]]\{4\}\), *[0-9]*).*/\1/p' "$root/native/gpup/intel_targets.h")
(( ${#ids[@]} > 0 ))
for id in "${ids[@]}"; do
    printf 'build test-cl-%s: cl\n  device = %s\n' "$id" "$id" >>jit.ninja
done
ninja -f jit.ninja xe-jit.o gfx.o
"${CC:-cc}" -pthread xe-jit.o gfx.o -lm -o xe-jit
ninja -f jit.ninja "${ids[@]/#/test-cl-}"
