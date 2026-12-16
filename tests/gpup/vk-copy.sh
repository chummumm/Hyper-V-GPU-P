#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run from the private build directory, never install a global ICD manifest.
set -euo pipefail
test -r ./gpup_drv_video.so
manifest=$(mktemp "$PWD/vk-probe-XXXXXX.json")
trap 'unlink "$manifest"' EXIT
python3 -B - "$manifest" <<'PY'
import json, sys
from pathlib import Path
icd = {'library_path': str(Path('gpup_drv_video.so').resolve(strict=True)), 'api_version': '1.0.0'}
Path(sys.argv[1]).write_text(json.dumps({'file_format_version': '1.0.0', 'ICD': icd}))
PY
VK_DRIVER_FILES="$manifest" VK_LOADER_LAYERS_DISABLE='~implicit~' timeout -k 3 18 ./vk-copy
