#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check identity, layout and pixels across Vulkan, GL and VA."""
import ctypes as c
import hashlib
import os
from pathlib import Path
import sys
from share import check, Descriptor, U

P = c.c_void_p
lib = c.CDLL('./image-share.so')
lib.read_plane.restype = None
lib.read_plane.argtypes = [c.c_int, c.c_uint64, U, U, U, U, U, P, P]
lib.start_images.restype = lib.finish_images.restype = None
lib.exchange_images.restype = lib.check_display.restype = None


def compare(video, reference):
    hashes = [s.split(',')[-1].strip() for s in Path(reference).read_text().splitlines() if s.startswith('0,')]
    check(len(hashes) > 0, 'missing reference')
    c.CDLL('libavformat.so.61', mode=c.RTLD_GLOBAL)
    dec, va = c.CDLL('./decode.so'), c.CDLL('libva.so.2')
    display, surface, w, h = P(), U(), U(), U()
    check(not dec.start(os.fsencode(video), c.byref(display)), 'decoder')
    seen = set()
    try:
        for i, expected in enumerate(hashes):
            check(dec.next_frame(c.byref(surface), c.byref(w), c.byref(h)) == 1, ('frame', i))
            check(not va.vaSyncSurface(display, surface), 'sync')
            d = Descriptor()
            check(not va.vaExportSurfaceHandle(display, surface, 0x40000000, 5, c.byref(d)), 'export')
            check(d.nobjects == 1 and d.nlayers == 2 and d.fourcc in (0x3231564e, 0x30313050), 'layout')
            o = d.objects[0]
            try:
                seen.add(os.fstat(o.fd).st_ino)
                check(w.value <= d.width and h.value <= d.height and not ((w.value | h.value) & 1), 'extent')
                gl, vk = hashlib.sha256(), hashlib.sha256()
                ten = d.fourcc == 0x30313050
                for idx in range(2):
                    layer = d.layers[idx]
                    check(layer.planes == 1 and layer.objects[0] == 0, 'plane')
                    size = ((w.value * h.value) >> idx) * (2 if ten else 1)
                    buf = (c.c_ubyte * size)()
                    out = (c.c_ubyte * size)()
                    check(layer.format == ((0x20363152, 0x32335247) if ten else (0x20203852, 0x38385247))[idx],
                          ('DRM fourcc', hex(layer.format)))
                    lib.read_plane(o.fd, o.modifier, layer.pitch[0], layer.offset[0],
                                   w.value >> idx, h.value >> idx, layer.format, buf, out)
                    gl.update(buf)
                    vk.update(out)
                check(gl.hexdigest() == expected and vk.hexdigest() == expected,
                      ('frame', i, 'GL match', gl.hexdigest() == expected, 'VK match', vk.hexdigest() == expected))
            finally:
                os.close(o.fd)
        check(not dec.next_frame(c.byref(surface), c.byref(w), c.byref(h)), 'extra frame')
    finally:
        dec.end_decode()
    print(f'VA -> EGL and Vulkan {w.value}x{h.value} {10 if ten else 8}-bit, '
          f'{len(hashes)} frame hashes each, {len(seen)} unique DMA-BUFs')


if __name__ == '__main__':
    lib.start_images()
    try:
        if len(sys.argv) == 1:
            lib.check_display()
            lib.exchange_images()
        else:
            compare(*sys.argv[1:])
    finally:
        lib.finish_images()
