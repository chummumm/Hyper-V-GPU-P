#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run after build-gpup.sh, with the same toolchain and environment."""
import json
import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
build = Path(sys.argv[1]).resolve() / 'mesa/build'
cmds = json.loads((build / 'compile_commands.json').read_text())
entry = next(c for c in cmds if c['file'].endswith('/dev/intel_device_info.c'))
args = shlex.split(entry['command'])
args = args[:args.index('-MD')]
deps = ['intel/dev/libintel_dev.a', 'util/libmesa_util.a', 'util/libxmlconfig.a',
        'c11/impl/libmesa_util_c11.a', 'util/libmesa_util_simd.a', 'util/blake3/libblake3.a']
with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR']) as tmp:
    out = Path(tmp) / 'mesa-info'
    subprocess.run([*args, '-UNDEBUG', '-Wno-unused-function', '-I'+os.environ['DXG'],
                    '-I'+str(root / 'native/gpup'), '-I'+str(root / 'kernel/gpup'),
                    '-isystem', os.getenv('DRMINC', '/usr/include/libdrm'),
                    root / 'tests/gpup/mesa-info.c', '-Wl,--start-group',
                    *('src/'+lib for lib in deps), '-Wl,--end-group', '-lstdc++',
                    '-l:libdrm.so.2', '-lm', '-lz', '-lzstd', '-lexpat', '-ldl', '-pthread', '-o', out],
                   check=True, cwd=build)
    subprocess.run([out], check=True)
