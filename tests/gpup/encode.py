#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Encode NV12 from stdin or a native VA decoder. Write AVC Annex B to stdout."""
import ctypes as c
from contextlib import contextmanager
import os
import re
import sys
from share import Descriptor, U, check

NV12 = 0x3231564e
TILE4 = (1 << 56) + 9

@contextmanager
def source(video):
    if not video:
        yield None
        return
    c.CDLL('libavformat.so.61', mode=c.RTLD_GLOBAL)
    dec, va = c.CDLL('./decode.so'), c.CDLL('libva.so.2')
    display = c.c_void_p()
    check(dec.start(os.fsencode(video), c.byref(display)) == 0, 'decoder open')
    try:
        yield dec, va, display
    finally:
        dec.end_decode()

def transcode_frame(lib, encoder, src, w, h, out, first):
    dec, va, display = src
    surface, width, height = U(), U(), U()
    check(dec.next_frame(c.byref(surface), c.byref(width), c.byref(height)) == 1, 'short video')
    check((width.value, height.value) == (w, h), 'unexpected size')
    check(va.vaSyncSurface(display, surface) == 0, 'sync')
    d = Descriptor()
    check(va.vaExportSurfaceHandle(display, surface, 0x40000000, 9, c.byref(d)) == 0, 'export')
    obj, layer = d.objects[0], d.layers[0]
    try:
        check(d.nobjects == d.nlayers == 1 and d.fourcc == layer.format == NV12 and
              obj.modifier == TILE4 and layer.planes == 2 and layer.pitch[0] == layer.pitch[1] and
              not (layer.objects[0] or layer.objects[1] or layer.offset[0]) and
              d.width >= w and d.height >= h, 'unexpected descriptor')
        if first:
            check(lib.gpup_encode_prime(encoder, obj.fd, obj.size, layer.pitch[0]+1,
                                        layer.offset[1], out) < 0, 'invalid pitch accepted')
            check(lib.gpup_encode_prime(encoder, obj.fd, obj.size, layer.pitch[0],
                                        layer.offset[1]+1, out) < 0, 'invalid offset accepted')
        return lib.gpup_encode_prime(encoder, obj.fd, obj.size, layer.pitch[0], layer.offset[1], out)
    finally:
        os.close(obj.fd)

def encode(width, height, qp, gop, count, video=None):
    lib = c.CDLL('./accelp_drv_video.so')
    output = c.POINTER(c.c_void_p)
    lib.gpup_encode_open.argtypes = [c.c_int, U, U, U, U]
    lib.gpup_encode_open.restype = c.c_void_p
    lib.gpup_encode_framerate.argtypes = [c.c_void_p, U, U]
    lib.gpup_encode_nv12.argtypes = [c.c_void_p, c.c_char_p, U, output]
    lib.gpup_encode_prime.argtypes = [c.c_void_p, c.c_int, U, U, U, output]
    lib.gpup_encode_close.argtypes = [c.c_void_p]
    device = os.open('/dev/dri/renderD128', os.O_RDWR)
    try:
        encoder = lib.gpup_encode_open(device, width, height, qp, gop)
    finally:
        os.close(device)
    check(encoder, 'open')
    try:
        # samples.sh and verify-encode.sh use 24 progressive pictures/s.
        check(lib.gpup_encode_framerate(encoder, 24, 1) == 0, 'frame rate')
        with source(video) as src:
            for i in range(count):
                address = c.c_void_p()
                if src:
                    length = transcode_frame(lib, encoder, src, width, height, c.byref(address), i == 0)
                else:
                    size = width*height*3//2
                    data = sys.stdin.buffer.read(size)
                    check(len(data) == size, 'short frame')
                    length = lib.gpup_encode_nv12(encoder, data, size, c.byref(address))
                check(length > 4 and address.value, ('encode', i, length))
                unit = c.string_at(address, length)
                types = [v[0] & 31 for v in re.findall(rb'\x00\x00\x01(.)', unit, re.S)]
                check(types == ([1] if i % gop else [7, 8, 5]), ('unexpected NAL types', i, types))
                sys.stdout.buffer.write(unit)
    finally:
        check(lib.gpup_encode_close(encoder) == 0, 'close')

if __name__ == '__main__':
    encode(*map(int, sys.argv[1:6]), *sys.argv[6:])
