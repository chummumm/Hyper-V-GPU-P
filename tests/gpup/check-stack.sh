#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run as a render-group user, inside the Wayland session to be tested.
set -euo pipefail
: "${WAYLAND_DISPLAY:?run inside Wayland or through accelp-wayland}"
lib=${1:-/opt/accelp/lib}
manifest=${2:-$lib/accelp_icd.json}
[[ -f "$lib/accelp.so" && "$lib/accelp.so" -ef "$lib/accelp_drv_video.so" &&
   "$lib/accelp.so" -ef "$lib/accelp_gbm.so" &&
   "$lib/accelp.so" -ef "$lib/gbm/accelp_gbm.so" &&
   "$lib/accelp.so" -ef "$lib/libgallium-26.3.2.so" ]] || {
   echo 'Inconsistent GL, GBM and VA drivers' >&2
   exit 1
}
if [[ -n "${3:-}" ]]; then
   test "$lib/accelp.so" -ef "$3/accelp_drv_video.so"
fi
export LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
python3 -B - "$lib/accelp.so" "$manifest" <<'PY'
from pathlib import Path
import json, sys
driver, manifest = map(Path, sys.argv[1:])
library = json.loads(manifest.read_text())["ICD"]["library_path"]
if library == "libgallium-26.3.2.so":
    # An installed ICD can reuse the SONAME of the GL driver. Check
    # which file the loader actually mapped, including any system Mesa.
    import ctypes
    icd = ctypes.CDLL(library)
    icd.vk_icdGetInstanceProcAddr
    info = driver.stat()
    if not any(int(fields[4]) == info.st_ino and Path(fields[5]).is_absolute()
               and Path(fields[5]).exists() and driver.samefile(fields[5])
               for line in Path("/proc/self/maps").read_text().splitlines()
               if len(fields := line.split(None, 5)) == 6):
        sys.exit("Unexpected Vulkan library")
    path = driver.parent / library
else:
    path = manifest.parent / library
if not driver.samefile(path):
    sys.exit("Unexpected Vulkan ICD")
PY
export VK_DRIVER_FILES="$manifest" VK_LOADER_LAYERS_DISABLE='~implicit~'
info=$(timeout -k 3 20 vulkaninfo --summary)
grep -Eq 'Intel.*\(GPU-P [[:xdigit:]]{4}\)' <<<"$info"
grep -Fq 'Mesa 26.3.2' <<<"$info"
grep -Eq 'apiVersion[[:space:]]*=[[:space:]]*1\.[34]\.' <<<"$info"
# The kiosk shell rejects surfaces larger than its configured output.
for dim in 320x240 800x600 1280x720; do
  timeout -k 3 30 vkcube --wsi wayland --c 60 --width "${dim%x*}" --height "${dim#*x}"
  echo "Vulkan Wayland $dim completed"
done
