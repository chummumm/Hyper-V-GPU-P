#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Force eviction, then reimport still-live objects with different contents."""
from contextlib import ExitStack
import os
import socket
import subprocess
import sys

import persistent
from persistent import FRAME, COUNTS, P010, check
from p010 import allocate, pattern

def main():
    with ExitStack() as stack:
        buffers = []
        for i in range(12):
            buf = allocate(128, 64 + 2*i)
            stack.callback(os.close, buf[0])
            buffers.append((buf, bytes.fromhex(pattern(*buf))))
        sock, other = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        sock.settimeout(12)
        with subprocess.Popen([sys.executable, '-B', persistent.__file__, '--reader', str(other.fileno())],
                              pass_fds=(other.fileno(),)) as child:
            other.close()
            with sock:
                for i in [*range(12), 11, 0, 11]:
                    (fd, *layout), expected = buffers[i]
                    msg = FRAME.pack(*layout, P010)
                    check(socket.send_fds(sock, [msg], [fd]) == len(msg), 'send')
                    check(sock.recv(32) == expected, ('wrong surface', i))
                sock.shutdown(socket.SHUT_WR)
                counts = COUNTS.unpack(sock.recv(COUNTS.size))
                check(counts == (13, 2, 5, 15, 15), counts)
            check(child.wait(timeout=10) == 0, 'consumer failed')
        print('cache eviction and reimport exact', *counts)

if __name__ == '__main__':
    main()
