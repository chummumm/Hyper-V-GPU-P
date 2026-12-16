#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""CPU-generated P010 test pattern for sharing. No HEVC decoder involved."""
from array import array
import fcntl
import hashlib
import mmap
import os
import struct
from share import check, render

def pattern(fd, size, pitch, uv, w, h):
    digest = hashlib.sha256()
    # 1024 distinct 10-bit codes in the high bits, changing rows and UV.
    lut = array('H', [((x*37 + (x & 1)*182) & 1023) << 6 for x in range(w+1024)]).tobytes()
    with mmap.mmap(fd, size, flags=mmap.MAP_SHARED) as pixels:
        fcntl.ioctl(fd, 0x40086200, struct.pack('Q', 2))  # DMA_BUF_SYNC_START|WRITE
        try:
            for y in range(h+h//2):
                j = (y*177 + (219 if y >= h else 0)) % 1024
                line = lut[j*2:(j+w)*2]
                digest.update(line)
                row = y if y < h else y-h
                base = (0 if y < h else uv) + (row//32)*pitch*32 + (row%32//8)*1024
                base += (row%8//4)*256 + (row%4)*16
                for x in range(0, w*2, 16):
                    at = base + x//128*4096 + x%128//64*512 + x%64//16*64
                    pixels[at:at+min(16, w*2-x)] = line[x:x+16]
        finally:
            fcntl.ioctl(fd, 0x40086200, struct.pack('Q', 6))  # DMA_BUF_SYNC_END|WRITE
    return digest.hexdigest()

def allocate(w, h):
    pitch = (w*2 + 127) & ~127
    uv = pitch * ((h+31) & ~31)
    size = (uv + pitch*((h//2+31) & ~31) + 65535) & ~65535
    device = os.open('/dev/dri/renderD128', os.O_RDWR)
    try:
        creation = bytearray(struct.pack('QII', size, 0, 0))
        fcntl.ioctl(device, 0xc0106440, creation)
        handle = struct.unpack('QII', creation)[2]
        prime = bytearray(struct.pack('IIi', handle, os.O_CLOEXEC | os.O_RDWR, -1))
        fcntl.ioctl(device, 0xc00c642d, prime)
        fd = struct.unpack('IIi', prime)[2]
    finally:
        os.close(device)
    return fd, size, pitch, uv, w, h

def main(w, h):
    fd, size, pitch, uv, w, h = allocate(w, h)
    try:
        expected = pattern(fd, size, pitch, uv, w, h)
        actual = render(fd, size, pitch, uv, w, h, 'p010')
        check(actual == expected, ('P010 mismatch', w, h, actual, expected))
        print('P010 Tile4 exact', w, h, 'pitch', pitch, 'bytes', w*h*3)
    finally:
        os.close(fd)

if __name__ == '__main__':
    for size in [(128, 64), (130, 66), (642, 358), (1280, 720), (1920, 1080), (3840, 2160)]:
        main(*size)
