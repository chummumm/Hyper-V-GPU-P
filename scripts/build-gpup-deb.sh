#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build all GPU-P backends and one installable Debian package.
set -euo pipefail
if (( $# < 2 )); then
    echo "Usage: $0 DEPENDENCIES NEW_OUTPUT [meson setup options...]" >&2
    exit 2
fi
scripts=$(cd "$(dirname "$0")" && pwd)
inputs=$(realpath -e "$1")
out=$(realpath -m "$2")
shift 2
: "${WSL_SRC:?pinned WSL source}" "${MESA:?Mesa source}" "${DRM_SRC:?libdrm source}"
: "${MESA_LIBCLC_SRC:?mesa-libclc llvm_21 checkout}" "${VA_SRC:?libva source}" "${VA:?libva headers}"
for src in "$MESA" "$DRM_SRC" "$VA_SRC" "$WSL_SRC" "$MESA_LIBCLC_SRC"; do
    case "$out/" in "$(realpath -e "$src")/"*) echo "Choose an output outside source directories" >&2; exit 2;; esac
done
for path in licenses runtime-licenses compiler/usr runtime igc-license; do
    test -e "$inputs/$path" || { echo "Missing $inputs/$path" >&2; exit 1; }
done
module=$(sed -n 's/^PACKAGE_VERSION="\([0-9.]*\)"$/\1/p' "$scripts/../kernel/gpup/dkms.conf")
[[ $module =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
mkdir "$out"
stage="$out/stage"
mkdir -p "$stage/src" "$stage/bin"
for dir in runtime compiler; do ln -s "$inputs/$dir" "$stage/$dir"; done
cp -a "$inputs"/{licenses,runtime-licenses,igc-license} "$stage/"
"$scripts/prepare-gpup.sh" "$WSL_SRC" "$stage/src/accelp-$module"
export DXG="$stage/src/accelp-$module/include/uapi/misc"
export GPUP_CLC="$out/mesa-libclc"
"$scripts/build-mesa-libclc.sh" "$MESA_LIBCLC_SRC" "$GPUP_CLC"
install -d "$stage/licenses/mesa-libclc"
install -m644 "$GPUP_CLC"/{revision,builtins.sha256,src/LICENSE.TXT} "$stage/licenses/mesa-libclc/"
unset GPUP_RUSTICL_ONLY
"$scripts/build-gpup.sh" "$out/driver" "$@"
GPUP_RUSTICL_ONLY=1 "$scripts/build-gpup-iris.sh" "$out/driver/objects" "$out/rusticl" "$@"
"$scripts/build-gpup-compat.sh" "$out/compat"
cp -a "$out/driver/mesa/lib" "$stage/"
install -m755 "$out/driver/bin/accelp-probe" "$stage/bin/"
install -m644 "$out/rusticl/lib/libRusticlOpenCL.so.1" "$stage/"
install -d "$stage/musl"
install -m644 "$out/compat"/{libva.so.2,libdrm.so.2} "$stage/musl/"
"$scripts/package-gpup.sh" "$stage" "$out/packages"
(cd "$out/packages" && sha256sum hyperv-accelp_*.deb > SHA256SUMS)
