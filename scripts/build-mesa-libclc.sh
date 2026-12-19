#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Rusticl's static builtins. Keep Clang, LLVM and the translator on the same ABI.
set -euo pipefail
src=$(realpath -e "${1:?mesa-libclc checkout}")
out=$(realpath -m "${2:?new output directory}")
revision=7e18d1f0215c862f6d6aca5b31d6a2fd9e355066
if [[ $(git -C "$src" rev-parse HEAD) != "$revision" ]]; then
    echo "Expected mesa-libclc llvm_21 at $revision" >&2
    exit 1
fi
llvm=${LLVM_CONFIG:-llvm-config-21}
translator=$(command -v "${LLVM_SPIRV:-llvm-spirv-21}")
[[ $("$llvm" --version) == 21.* && $("$translator" --version) == *"LLVM version 21."* ]]
mkdir "$out"
mkdir "$out/src"
# Do not incorporate untracked headers or uncommitted patches.
git -C "$src" archive "$revision" | tar -x -C "$out/src"
cmake -G Ninja -S "$out/src" -B "$out/build" -DLLVM_DIR="$("$llvm" --cmakedir)" \
    -DLLVM_SPIRV="$translator" -DCMAKE_INSTALL_PREFIX="$out/prefix"
ninja -C "$out/build" install
(
    cd "$out/prefix/share/mesa-clc"
    for spv in spirv-mesa3d-.spv spirv64-mesa3d-.spv; do
        grep -aFq __clc_mesa_libclc_version "$spv" || { echo "Missing Mesa builtins in $spv" >&2; exit 1; }
        sha256sum "$spv"
    done >"$out/builtins.sha256"
)
install -m644 "$out/src/LICENSE.TXT" "$out/prefix/share/mesa-clc/LICENSE.TXT"
printf '%s\n' "$revision" >"$out/revision"
