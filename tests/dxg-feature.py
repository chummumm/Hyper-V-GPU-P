#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the WDDM global statistics feature on a Linux x86-64 GPU-P guest."""
import fcntl
import os
import platform
import struct
import sys


def main():
    if sys.platform != "linux" or platform.machine() != "x86_64":
        sys.exit("This ioctl layout is for Linux x86-64.")
    # LX_ISFEATUREENABLED in include/uapi/misc/d3dkmthk.h
    packet = struct.Struct("<IIHH")
    request = (3 << 30) | (packet.size << 16) | (0x47 << 8) | 0x49
    # DXGK_FEATURE_QUERYSTATISTICS_EXTENSIONS, global (hAdapter == 0).
    data = bytearray(packet.pack(0, 0x10000000, 0, 0))
    fd = os.open("/dev/dxg", os.O_RDWR | os.O_CLOEXEC)
    try:
        rc = fcntl.ioctl(fd, request, data)
    finally:
        os.close(fd)
    if rc:
        sys.exit(f"Unexpected ioctl status {rc}")
    _, _, version, bits = packet.unpack(data)
    print(f"query=ok version={version} known={bool(bits & 2)} enabled={bool(bits & 1)}")


if __name__ == "__main__":
    try:
        main()
    except OSError as exc:
        sys.exit(f"DXG query failed ({exc.errno}) {exc.strerror}")
