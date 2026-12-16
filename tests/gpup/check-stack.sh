#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run as a render-group user, inside the Wayland session to be tested.
set -euo pipefail
: "${WAYLAND_DISPLAY:?run inside Wayland or through gpup-wayland}"
lib=${1:-/opt/gpup/lib}
manifest=${2:-$lib/gpup_icd.json}
[[ -f "$lib/gpup.so" && "$lib/gpup.so" -ef "$lib/gpup_drv_video.so" &&
   "$lib/gpup.so" -ef "$lib/libgallium-26.3.2.so" ]] || {
   echo 'Inconsistent GL and VA drivers' >&2
   exit 1
}
if [[ -n "${3:-}" ]]; then
   test "$lib/gpup.so" -ef "$3/gpup_drv_video.so"
fi
python3 -B - "$lib/gpup.so" "$manifest" <<'PY'
from pathlib import Path
import json, sys
driver, manifest = map(Path, sys.argv[1:])
path = manifest.parent / json.loads(manifest.read_text())["ICD"]["library_path"]
if not driver.samefile(path):
    sys.exit("Unexpected Vulkan ICD")
PY
export LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export VK_DRIVER_FILES="$manifest" VK_LOADER_LAYERS_DISABLE='~implicit~'
info=$(timeout -k 3 20 vulkaninfo --summary)
grep -Fq 'Intel Graphics (ARL GPU-P experimental)' <<<"$info"
grep -Fq 'Mesa 26.3.2' <<<"$info"
# The kiosk shell rejects surfaces larger than its configured output.
for dim in 320x240 800x600 1280x720; do
  timeout -k 3 30 vkcube --wsi wayland --c 60 --width "${dim%x*}" --height "${dim#*x}"
  echo "Vulkan Wayland $dim completed"
done
