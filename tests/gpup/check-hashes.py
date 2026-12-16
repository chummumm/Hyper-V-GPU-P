#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare FFmpeg raw framehash output on stdin with a software reference."""
from itertools import zip_longest
from pathlib import Path
import sys

def hashes(lines):
    for line in lines:
        if line.startswith('0,'):
            digest = bytes.fromhex(line.split(',')[-1].strip())
            if len(digest) != 32:
                raise ValueError('expected SHA-256')
            yield digest

reference = Path(sys.argv[1])
count = 0
with reference.open() as ref:
    for count, (expected, actual) in enumerate(zip_longest(hashes(ref), hashes(sys.stdin)), 1):
        if expected != actual:
            sys.exit(f'{reference.name} mismatch or missing frame at {count}')
if count == 0:
    sys.exit('no video frames')
print(f'{reference.name} direct VA matched={count}')
