#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One VA producer, one persistent 3D reader. Retain each AVFrame until ACK."""
from share import Descriptor, U, check, c
from pathlib import Path
import hashlib
import os
import socket
import struct
import subprocess
import sys
import time

FRAME = struct.Struct('=6I')
COUNTS = struct.Struct('=5Q')
NV12 = 0x3231564e
P010 = 0x30313050

class Completion:
    """Import a consumer's GPU sync_file into a producer-owned DRM syncobj."""
    def __init__(self):
        self.drm = c.CDLL('libdrm.so.2')
        self.fd = os.open('/dev/dri/renderD128', os.O_RDWR)
        self.handle = U()
        check(self.drm.drmSyncobjCreate(self.fd, 0, c.byref(self.handle)) == 0, 'syncobj create')

    def wait(self, sock):
        msg, fds, flags, _ = socket.recv_fds(sock, 1, 1, socket.MSG_CMSG_CLOEXEC)
        check(msg == b'F' and len(fds) == 1, 'missing sync_file')
        try:
            check(self.drm.drmSyncobjImportSyncFile(self.fd, self.handle, fds[0]) == 0, 'import fence')
        finally:
            os.close(fds[0])
        deadline = c.c_int64(time.monotonic_ns() + 2_000_000_000)
        check(self.drm.drmSyncobjWait(self.fd, c.byref(self.handle), 1, deadline, 1, None) == 0, 'fence timeout')

    def close(self):
        check(self.drm.drmSyncobjDestroy(self.fd, self.handle) == 0, 'destroy syncobj')
        os.close(self.fd)

def reader(sock, fences=False):
    lib = c.CDLL('./accelp_drv_video.so')
    lib.gpup_3d_open.argtypes = [c.c_int, U]
    lib.gpup_3d_open.restype = c.c_void_p
    lib.gpup_3d_begin.argtypes = [c.c_void_p, c.c_int, U, U, U, U, U, c.c_bool]
    lib.gpup_3d_sync_file.argtypes = [c.c_void_p]
    lib.gpup_3d_finish.argtypes = [c.c_void_p]
    lib.gpup_3d_finish.restype = c.c_void_p
    lib.gpup_3d_counters.argtypes = [c.c_void_p, c.c_void_p]
    lib.gpup_3d_counters.restype = None
    lib.gpup_3d_close.argtypes = [c.c_void_p]
    dev = os.open('/dev/dri/renderD128', os.O_RDWR)
    context = lib.gpup_3d_open(dev, 32 << 20)
    os.close(dev)
    check(context, 'render open failed')
    check(lib.gpup_3d_sync_file(context) < 0, 'exported an idle queue')
    try:
        while True:
            header, fds, flags, _ = socket.recv_fds(sock, FRAME.size, 1, socket.MSG_CMSG_CLOEXEC)
            if not header:
                break
            check(len(fds) == 1 and len(header) == FRAME.size, 'invalid transfer')
            size, pitch, uv, width, height, fmt = FRAME.unpack(header)
            fd = fds[0]
            try:
                params = (context, fd, size, pitch, uv, width, height, fmt == P010)
                check(lib.gpup_3d_begin(*params) == 0, 'submit')
                # An in-flight batch cannot be overwritten by a second submission.
                check(lib.gpup_3d_begin(*params) < 0, 'accepted a busy queue')
            finally:
                os.close(fd)
            if fences:
                sync = lib.gpup_3d_sync_file(context)
                check(sync >= 0, 'sync_file export failed')
                try:
                    check(not os.get_inheritable(sync), 'missing CLOEXEC')
                    check(socket.send_fds(sock, [b'F'], [sync]) == 1, 'send fence')
                finally:
                    os.close(sync)
            dst = lib.gpup_3d_finish(context)
            check(dst, 'incomplete draw')
            digest = hashlib.sha256()
            row = width * (2 if fmt == P010 else 1)
            for offset, rows in [(0, height), (uv, height//2)]:
                if row == pitch:
                    digest.update(c.string_at(dst+offset, row*rows))
                else:
                    for j in range(rows):
                        digest.update(c.string_at(dst+offset+j*pitch, row))
            sock.sendall(digest.digest())
        counts = (c.c_uint64 * 5)()
        lib.gpup_3d_counters(context, counts)
        sock.sendall(COUNTS.pack(*counts))
    finally:
        check(lib.gpup_3d_close(context) == 0, 'close')

def produce(sock, video, ref):
    hashes = [bytes.fromhex(v.split(',')[-1].strip()) for v in Path(ref).read_text().splitlines()
              if v.startswith('0,')]
    check(hashes, 'no reference frames')
    c.CDLL('libavformat.so.61', mode=c.RTLD_GLOBAL)
    dec, va = c.CDLL('./decode.so'), c.CDLL('libva.so.2')
    display = c.c_void_p()
    check(dec.start(os.fsencode(video), c.byref(display)) == 0, 'decoder open')
    surface, width, height = U(), U(), U()
    completion = Completion()
    count, objects, held = 0, set(), None
    try:
        while True:
            # Decode N+1 before waiting for the 3D result for N.
            rc = dec.next_frame(c.byref(surface), c.byref(width), c.byref(height))
            if held is not None:
                check(rc != 1 or surface.value != held, 'reused a retained VA surface')
                completion.wait(sock)
                check(sock.recv(32) == hashes[count-1], ('pixel mismatch', video, count-1))
                dec.release_frame()
                held = None
            if rc == 0:
                break
            check(rc == 1 and count < len(hashes), ('next_frame', rc))
            check(va.vaSyncSurface(display, surface) == 0, 'sync')
            d = Descriptor()
            check(va.vaExportSurfaceHandle(display, surface, 0x40000000, 9, c.byref(d)) == 0, 'export')
            o, layer = d.objects[0], d.layers[0]
            try:
                check(d.fourcc in (NV12, P010) and d.nobjects == d.nlayers == 1 and
                      layer.format == d.fourcc and layer.planes == 2 and not layer.offset[0] and
                      not layer.objects[0] and not layer.objects[1] and layer.pitch[0] == layer.pitch[1] and
                      o.modifier == (1 << 56)+9 and width.value <= d.width and height.value <= d.height,
                      'plane descriptor')
                st = os.fstat(o.fd)
                objects.add((st.st_dev, st.st_ino))
                check(dec.hold_frame() == 0, 'retain')
                held = surface.value
                msg = FRAME.pack(o.size, layer.pitch[0], layer.offset[1], width.value, height.value, d.fourcc)
                check(socket.send_fds(sock, [msg], [o.fd]) == len(msg), 'send')
                count += 1
            finally:
                os.close(o.fd)
    finally:
        dec.release_frame()
        dec.end_decode()
        completion.close()
    check(count == len(hashes), 'missing frames')
    sock.shutdown(socket.SHUT_WR)
    imports, reuse, evictions, submitted, completed = COUNTS.unpack(sock.recv(COUNTS.size))
    check(count == submitted == completed == imports+reuse, 'submission counts')
    if len(objects) <= 8:
        check(imports == len(objects) and evictions == 0, 'avoidable import')
    print(f'{width.value}x{height.value} matched={count} imports={imports} hits={reuse} '
          f'evictions={evictions} batches={submitted} waits={completed} sync_files={count}', flush=True)

def main(video, ref):
    start = time.monotonic()
    sock, other = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    sock.settimeout(12)
    with subprocess.Popen([sys.executable, '-B', __file__, '--reader', str(other.fileno()), '--fences'],
                          pass_fds=(other.fileno(),)) as child:
        other.close()
        with sock:
            produce(sock, video, ref)
        check(child.wait(timeout=10) == 0, 'consumer failed')
    print('elapsed_ms', round(1000*(time.monotonic()-start)))

if __name__ == '__main__':
    if sys.argv[1] == '--reader':
        reader(socket.socket(fileno=int(sys.argv[2])), '--fences' in sys.argv[3:])
    else:
        main(*sys.argv[1:])
