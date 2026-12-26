#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise ordinary file lifetime and the limited 64-bit gpup request API."""
import errno
import fcntl
import os
from pathlib import Path
import struct
import sys

NODE = '/dev/dri/renderD128'
INFO = 0x80106441
SUBMIT = 0x40186442

def info(fd):
    data = bytearray(16)
    fcntl.ioctl(fd, INFO, data)
    abi, flags, ops = struct.unpack('IIQ', data)
    required = (1 << 19) - 2  # Includes op 18, CREATESYNCFILE.
    assert abi == 1 and flags & 1 and (ops & required) == required
    return ops

def expect_error(code, fd, cmd, data):
    try:
        fcntl.ioctl(fd, cmd, data)
    except OSError as e:
        assert e.errno == code, (e.errno, code)
    else:
        raise RuntimeError('expected rejected operation')

def main():
    f = os.open(NODE, os.O_RDWR)
    fd = os.dup(f)
    os.close(f)
    ops = info(fd)
    for i in range(32):
        second = os.open(NODE, os.O_RDWR)
        assert info(second) == ops
        os.close(second)
    # Unimplemented op. A borrowed DRM file cannot submit, even before
    # operation decoding. Independent clients exchange PRIME fds instead.
    request = struct.pack('IIIIQ', 1, 0, 0, 0, 1)
    if not os.fork():
        expect_error(errno.EACCES, fd, SUBMIT, request)
        os._exit(0)
    assert os.wait()[1] == 0
    expect_error(errno.EOPNOTSUPP, fd, SUBMIT, request)
    print('dup/close, 32 opens, inherited submission rejected, capability bits', ops.bit_count())
    if sys.argv[1:] == ['--test-idle-unbind']:
        dev = Path('/sys/class/drm/renderD128/device').resolve(strict=True)
        driver = (dev / 'driver').resolve(strict=True)
        assert driver == Path('/sys/bus/pci/drivers/accelp')
        assert Path('/sys/module/accelp/refcnt').read_text().strip() == '1'
        (driver / 'unbind').write_text(dev.name)
        try:
            expect_error(errno.ENODEV, fd, INFO, bytearray(16))
        finally:
            os.close(fd)
            (driver / 'bind').write_text(dev.name)
        print('old descriptor ENODEV on idle PCI driver unbind, rebound')
    else:
        os.close(fd)
if __name__ == '__main__':
    main()
