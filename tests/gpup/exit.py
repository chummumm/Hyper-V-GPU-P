#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Transfer the only reference to a decoded frame, exit, then sample it twice."""
from share import c, Descriptor, U, check, render
import os
from pathlib import Path
import socket
import sys

def producer(sock, video):
    c.CDLL('libavformat.so.61', mode=c.RTLD_GLOBAL)
    dec, va = c.CDLL('./decode.so'), c.CDLL('libva.so.2')
    display = c.c_void_p()
    check(dec.start(os.fsencode(video), c.byref(display)) == 0, 'start')
    surface, w, h = U(), U(), U()
    check(dec.next_frame(c.byref(surface), c.byref(w), c.byref(h)) == 1, 'decode')
    check(va.vaSyncSurface(display, surface) == 0, 'sync')
    d = Descriptor()
    check(va.vaExportSurfaceHandle(display, surface, 0x40000000, 9, c.byref(d)) == 0, 'export')
    o, layer = d.objects[0], d.layers[0]
    fields = [o.size, layer.pitch[0], layer.offset[1], w.value, h.value, os.fstat(o.fd).st_ino]
    socket.send_fds(sock, [' '.join(map(str, fields)).encode()], [o.fd])
    # Deliberately bypass libavcodec/libva teardown, simulating an interrupted player.
    os._exit(0)

def main(video, reference):
    expected = next(v.split(',')[-1].strip() for v in Path(reference).read_text().splitlines()
                    if v.startswith('0,'))
    receiver, sender = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    pid = os.fork()
    if not pid:
        receiver.close()
        producer(sender, video)
    sender.close()
    data, fds, flags, addr = socket.recv_fds(receiver, 256, 1, socket.MSG_CMSG_CLOEXEC)
    receiver.close()
    check(os.waitpid(pid, 0)[1] == 0 and len(fds) == 1, 'producer failed')
    *layout, inode = map(int, data.split())
    try:
        check(os.fstat(fds[0]).st_ino == inode, 'dma-buf changed')
        for i in range(2):
            check(render(fds[0], *layout) == expected, ('pixel mismatch', i))
    finally:
        os.close(fds[0])
    print('producer exited, same dma-buf, two fresh consumers exact', *layout[-2:])

if __name__ == '__main__':
    main(*sys.argv[1:])
