#!/usr/bin/env bash
set -euo pipefail
if (( $# != 4 )); then
    echo "Usage: $0 MESA_VIDEO_SOURCE OUTPUT_DIR DXC DXV" >&2
    exit 2
fi
shader_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../mesa" && pwd)
dest=$1/src/gallium/drivers/d3d12
build=$2
test -f "$dest/video_compute.inc"
mkdir -p -- "$build"

for shader in half overlay reduction; do
    "$3" -T cs_6_0 -E main -O3 -Ges -WX -Fo "$build/$shader.dxil" "$shader_dir/$shader.hlsl"
    "$4" "$build/$shader.dxil"
    python3 - "$build/$shader.dxil" "$dest/${shader}_dxil.h" "$shader" <<'PY'
from pathlib import Path
import sys

binary, header, name = sys.argv[1:]
data = Path(binary).read_bytes()
Path(header).write_text(
    f"static const unsigned char {name}_dxil[]={{" + ",".join(map(str, data)) + "};\n"
)
PY
done
