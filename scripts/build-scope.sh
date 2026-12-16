#!/usr/bin/env bash
set -euo pipefail
if (( $# != 2 )); then
    echo "Usage: $0 OUTPUT_DIR glibc|plex-compat" >&2
    exit 2
fi
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../compat/scope" && pwd)
out=$1
mode=$2
mkdir -p -- "$out"
sources=("$src/scope.c")
case "$mode" in
    glibc) ;;
    plex-compat) sources+=("$src/musl-locale.c") ;;
    *) echo "Unknown libc: $mode" >&2; exit 2 ;;
esac
# Record the name of the vendor runtime without packaging that runtime.
# The link-only library never belongs in the installed library search path.
printf 'void gpup_link_only(void) {}\n' |
    "${CC:-cc}" -shared -fPIC -x c - -Wl,-soname,libdxcore.so -o "$out/dxcore-link-only.so"
"${CC:-cc}" -std=c11 -O2 -fPIC -shared -Wall -Wextra \
    -Wl,-z,now,-z,relro,-z,defs,-soname,libgpup-scope.so \
    -o "$out/libgpup-scope.so" "${sources[@]}" \
    -Wl,--no-as-needed "$out/dxcore-link-only.so" -Wl,--as-needed
