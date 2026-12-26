#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Linear DRM storage via the ICD, with logical sizes distinct from GEM sizes."""
import ctypes as c
import os
from pathlib import Path
import runpy
import tempfile

api = runpy.run_path(str(Path(__file__).with_name('cl-plane.py')))
Compute, cl, create = (api[k] for k in ('Compute', 'cl', 'create'))
P, U, S = c.c_void_p, c.c_uint32, c.c_size_t
READ, WRITE, COPY = 4, 2, 32

def check(queue, count):
    size = 4*count+3
    raw = (c.c_ubyte*size)(*[i & 255 for i in range(size)])
    original = bytearray(raw)
    src = create('Buffer', queue.ctx, S(READ | COPY), S(size), raw)
    dst = create('BufferWithProperties', queue.ctx, None, S(WRITE), S(size), None)
    try:
        n = S()
        cl('GetMemObjectInfo', src, 0x1102, S(c.sizeof(n)), c.byref(n), None)
        assert n.value == size
        assert queue.release(queue.queue, 1, (P*1)(src), 0, None, None) == -59
        def io(op, obj, off, length, ptr, expected=0):
            cl('Enqueue'+op+'Buffer', queue.queue, obj, U(1), S(off), S(length),
               ptr, 0, None, None, expected=expected)
        raw[0] ^= 0xff
        patch = c.create_string_buffer(b'abc')
        original[3:6] = b'abc'
        io('Write', src, 3, 3, patch)
        io('Write', dst, size-3, 3, patch)
        io('Read', src, 0, size, raw)
        assert bytes(raw) == original
        io('Write', src, size-2, 3, patch, -30)
        io('Read', dst, -1, 3, patch, -30)
        io('Read', dst, 0, -1, patch, -30)
        def run(words, expected):
            for i, arg in enumerate((src, dst, U(words), U(count//2), U(0x03030303), U(0x55555555))):
                cl('SetKernelArg', queue.kernel, i, S(c.sizeof(arg)), c.byref(arg))
            cl('EnqueueNDRangeKernel', queue.queue, queue.kernel, 1, None,
               c.byref(S((count+1023)//1024*1024)), None, 0, None, None, expected=expected)
        run(count+1, -50)
        run(count, 0)
        io('Read', dst, 0, size, raw)
        expected = bytes(b ^ (3 if i < 4*(count//2) else 85)
                         for i, b in enumerate(original[:-3])) + b'abc'
        assert bytes(raw) == expected
        print('CL exact bytes=%d logical-bounds=ok' % size, flush=True)
    finally:
        cl('ReleaseMemObject', src)
        cl('ReleaseMemObject', dst)

with tempfile.TemporaryDirectory(dir='.') as vendors:
    (Path(vendors)/'accelp.icd').write_text(str(Path('accelp_drv_video.so').resolve(strict=True))+'\n')
    os.environ['OCL_ICD_VENDORS'] = str(Path(vendors).resolve())
    q = Compute()
    try:
        create('Buffer', q.ctx, S(READ | COPY), S(4), None, expected=-37)
        create('Buffer', q.ctx, S(0), S(0), None, expected=-61)
        for words in (1, 1023, 1024, 16383, 16384, 65549):
            check(q, words)
    finally:
        q.close()
