#!/usr/bin/env bash
set -euo pipefail
if (( $# != 3 )); then
    echo "Usage: $0 MESA_SOURCE DIRECTX_HEADERS_SOURCE OUTPUT_DIR" >&2
    exit 2
fi
source_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../compat/wayland" && pwd)
mesa=$1
dx=$2/include
out=$3
mkdir -p -- "$out"
read -r -a pkg_inc <<< "$(pkg-config --cflags libdrm libva)"
cc_opts=(-std=gnu11 -Wall -O2 -fPIC "${pkg_inc[@]}" "-I$mesa/src/gbm/main" "-I$source_dir/../../kernel/dxgdrm")
"${CC:-cc}" "${cc_opts[@]}" -c "$source_dir/link.c" -o "$out/link.o"
"${CXX:-c++}" -std=c++17 -O2 -fPIC -shared -Wall -isystem "$dx" -isystem "$dx/wsl/stubs" \
    -Wl,-z,defs,-soname,libgpup-link.so.1 -o "$out/libgpup-link.so.1" "$out/link.o" "$source_dir/sync.cpp" -lpthread
"${CC:-cc}" "${cc_opts[@]}" -Wl,-z,defs,-z,now -shared \
    "$source_dir/gbm.c" -o "$out/gpup_gbm.so" -ldl -lpthread
