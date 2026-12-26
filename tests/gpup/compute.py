#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise node 5 with fixed Xe-LPG compute work, with a fresh context each time."""
import ctypes as c
import os
from pathlib import Path

drv = c.CDLL(str(Path("accelp_drv_video.so").resolve(strict=True)))
vec = c.c_float * 64
square = drv.gpup_compute_square
square.argtypes, square.restype = [c.c_int, vec, vec], c.c_int
fd = os.open("/dev/dri/renderD128",os.O_RDWR)
try:
    for n in range(8):
        src = vec(*[(i - 29 + 71*n) * (-0.25 if i%2 else 0.125) for i in range(64)])
        dst = vec()
        if square(fd, src, dst):
            raise SystemExit("compute submission or guard failed")
        for i, (v, out) in enumerate(zip(src,dst)):
            if out != v*v:
                raise SystemExit(f"pass={n} item={i} got={out} wanted={v*v}")
    print("node=5 FP32 square 8 contexts 512 values exact, guards intact")
finally:
    os.close(fd)
