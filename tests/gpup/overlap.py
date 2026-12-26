#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare serial and overlapping read-only render + AVC work on one frozen frame."""
import ctypes as c
from contextlib import ExitStack
import hashlib
import os
import statistics
import time
from encode import source, Descriptor, U, check, NV12, TILE4

ptr = c.c_void_p
lib = c.CDLL('./accelp_drv_video.so')
def bind(name, result, *args):
    func = getattr(lib, 'gpup_' + name)
    func.argtypes, func.restype = list(args), result
    return func

open_render = bind('3d_open', ptr, c.c_int, U)
begin = bind('3d_begin', c.c_int, ptr, c.c_int, U, U, U, U, U, c.c_bool)
finish = bind('3d_finish', ptr, ptr)
close_render = bind('3d_close', c.c_int, ptr)
open_encode = bind('encode_open', ptr, c.c_int, U, U, U, U)
encode = bind('encode_prime', c.c_int, ptr, c.c_int, U, U, U, c.POINTER(ptr))
close_encode = bind('encode_close', c.c_int, ptr)
n = 96

def session(open_fn, *args):
    d = os.open('/dev/dri/renderD128', os.O_RDWR)
    try:
        obj = open_fn(d, *args)
        check(obj, 'context')
        return obj
    finally:
        os.close(d)

with ExitStack() as stack:
    dec, va, display = stack.enter_context(source('long.264'))
    surface, w, h = U(), U(), U()
    check(dec.next_frame(c.byref(surface), c.byref(w), c.byref(h)) == 1, 'decode')
    check((w.value,h.value) == (1280,720) and not va.vaSyncSurface(display,surface), 'input')
    desc = Descriptor()
    check(not va.vaExportSurfaceHandle(display,surface,0x40000000,9,c.byref(desc)), 'export')
    o, layer = desc.objects[0], desc.layers[0]
    stack.callback(os.close,o.fd)
    check(desc.nobjects == desc.nlayers == 1 and desc.fourcc == NV12 and
          o.modifier == TILE4 and layer.planes == 2, 'descriptor')
    frame = o.fd, o.size, layer.pitch[0], layer.offset[1]
    render = session(open_render, o.size)
    stack.callback(close_render, render)
    expected = None
    results = [[] for _ in range(2)]
    for mode in [0,1,1,0,0,1,1,0]:
        enc = session(open_encode, w, h, 24, 24)
        bits, image = ptr(), None
        digest = hashlib.sha256()
        try:
            # Warm both bindings before timing the same work on each pass.
            for i in range(n+1):
                if i == 1:
                    start = time.monotonic()
                check(begin(render,*frame,w,h,False) == 0, 'submit render')
                if not mode:
                    image = finish(render)
                size = encode(enc,*frame,c.byref(bits))
                if mode:
                    image = finish(render)
                check(size > 0 and image, 'completion')
                digest.update(c.string_at(bits,size))
            results[mode].append(time.monotonic()-start)
            signature = digest.hexdigest(), hashlib.sha256(c.string_at(image,o.size)).hexdigest()
            if expected is None:
                expected = signature
            check(signature == expected, 'result mismatch')
        finally:
            check(close_encode(enc) == 0, 'close')
    for mode, times in enumerate(results):
        print('overlap',mode,'frames',n,'wall_ms',[round(t*1000,2) for t in times],
              'pairs/s',round(n/statistics.median(times),2))
    print('outputs match',expected)
