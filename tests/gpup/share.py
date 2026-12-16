#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare VA -> PRIME -> 3D output with software NV12 SHA-256 frame hashes."""
import ctypes as c
import hashlib
import os
from pathlib import Path
import subprocess
import sys

U = c.c_uint32
class Object(c.Structure):
    _fields_ = [('fd', c.c_int), ('size', U), ('modifier', c.c_uint64)]
class Layer(c.Structure):
    _fields_ = [('format', U), ('planes', U), ('objects', U*4), ('offset', U*4), ('pitch', U*4)]
class Descriptor(c.Structure):
    _fields_ = [('fourcc', U), ('width', U), ('height', U), ('nobjects', U), ('objects', Object*4),
                ('nlayers', U), ('layers', Layer*4)]
def check(ok, detail):
    if not ok:
        raise RuntimeError(detail)

def render(fd, size, pitch, uv, w, h, fmt="nv12"):
    args = ['./render', '/dev/dri/renderD128', fmt, *map(str, (fd, size, pitch, uv, w, h))]
    p = subprocess.run(args, pass_fds=(fd,), capture_output=True, timeout=12)
    if p.returncode:
        raise RuntimeError((p.returncode, p.stderr[-240:]))
    check(len(p.stdout) == w*h*3//(1 if fmt == 'p010' else 2), 'rendered plane size')
    return hashlib.sha256(p.stdout).hexdigest()

def main(video, reference, mode='normal'):
    hashes = [v.split(',')[-1].strip() for v in Path(reference).read_text().splitlines()
              if v.startswith('0,')]
    check(bool(hashes), 'no reference frames')
    c.CDLL('libavformat.so.61', mode=c.RTLD_GLOBAL)
    dec = c.CDLL('./decode.so')
    va = c.CDLL('libva.so.2')
    display = c.c_void_p()
    check(dec.start(os.fsencode(video), c.byref(display)) == 0, 'start')
    surface, width, height = U(), U(), U()
    count, unique = 0, set()
    try:
        while True:
            rc = dec.next_frame(c.byref(surface), c.byref(width), c.byref(height))
            if rc == 0:
                break
            check(rc == 1 and count < len(hashes), ('next frame', rc))
            check(va.vaSyncSurface(display, surface) == 0, 'sync')
            d = Descriptor()
            separate = count % 2
            flags = 1 | (4 if separate else 8)
            rc = va.vaExportSurfaceHandle(display, surface, 0x40000000, flags, c.byref(d))
            check(rc == 0, ('export', rc))
            o, y, uv = d.objects[0], d.layers[0], d.layers[separate]
            try:
                check(d.nobjects == 1 and d.nlayers == 1+separate and d.fourcc == 0x3231564e,
                      'NV12 descriptor')
                check(o.modifier == (1 << 56) + 9 and not os.get_inheritable(o.fd), 'Tile4, CLOEXEC')
                check(y.planes == 2-separate and y.pitch[0] == uv.pitch[1-separate], 'plane layout')
                check(not y.objects[0] and not uv.objects[1-separate] and not y.offset[0], 'object index')
                check((y.format, uv.format) == ((0x20203852, 0x38385247) if separate else
                                               (0x3231564e, 0x3231564e)), 'plane formats')
                w, h = width.value, height.value
                check(w <= d.width and h <= d.height, 'visible region')
                unique.add(os.fstat(o.fd).st_ino)
                if mode == 'release':
                    dec.end_decode()
                    dec = None
                actual = render(o.fd, o.size, y.pitch[0], uv.offset[1-separate], w, h)
                check(actual == hashes[count], ('NV12 mismatch', count, actual, hashes[count]))
                count += 1
            finally:
                os.close(o.fd)
            if mode == 'release':
                break
    finally:
        if dec:
            dec.end_decode()
    check(count == (1 if mode == 'release' else len(hashes)), 'frame count')
    print(f'{w}x{h} mode={mode} matched={count} unique_dma_bufs={len(unique)}')
if __name__ == '__main__':
    main(*sys.argv[1:])
