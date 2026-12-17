#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the fixed Xe-LPG kernels used by the built-in operations."""
from hashlib import sha256
import os
import re
from pathlib import Path
from struct import Struct, unpack_from
import subprocess
from tempfile import TemporaryDirectory

profile = Path(__file__).with_name('arl_backend.h').read_text()
target = re.search(r'^#define ARL_DEVICE_ID (0x[0-9a-fA-F]+)$', profile, re.M).group(1)

# ocloc 26.44.40734.8 + IGC 2.43.9+23453. The walker needs SIMD32,
# HW local IDs, 32 inline bytes (global offsets, padding, two A64 pointers)
# and 16 indirect bytes. Fail closed if the instructions change.
def prepare(stem, symbol, expected):
    with TemporaryDirectory(dir='.') as dest:
        subprocess.run([os.environ.get('OCLOC', 'ocloc'), 'compile',
                        '-file', str(Path(__file__).resolve().with_name(stem+'.cl')),
                        '-device', target, '-64', '-options',
                        '-cl-std=CL1.2 -cl-intel-greater-than-4GB-buffer-required',
                        '-output', stem, '-output_no_suffix', '-out_dir', dest], check=True)
        elf = (Path(dest) / (stem+'.bin')).read_bytes()
    if not elf.startswith(b'\x7fELF\x02\x01'):
        raise SystemExit('Expected little-endian ELF64 zebin')
    offset, = unpack_from('<Q', elf, 40)
    stride, count, names = unpack_from('<HHH', elf, 58)
    header = Struct('<IIQQQQIIQQ')
    sections = [header.unpack_from(elf, offset+i*stride) for i in range(count)]
    def body(s):
        return elf[s[4]:s[4]+s[5]]
    strings = body(sections[names])
    text, = [body(s) for s in sections if strings[s[0]:].split(b'\0', 1)[0] == b'.text.' + symbol]
    if sha256(text).hexdigest() != expected:
        raise SystemExit(f'Unrecognized {symbol} instructions. Verify ocloc and IGC versions.')
    # Skip the 192-byte software local ID prologue. The remaining relocation
    # __INTEL_PATCH_CROSS_THREAD_OFFSET_OFF_R0 is zero for this walker.
    Path(stem+'.inc').write_text(','.join(map(str, text[192:]))+'\n')

prepare('plane', b'gpup_plane_xor', '4e1681e08c7b4b972d91770220b42fb93b02c8ef9851f9d8aa88edc0103806b6')
prepare('tile', b'gpup_unpack_tile4', 'fd4d2a5315601535f91e6f15bc61f680b244cfb2f401696143d50397fa9b29f5')
