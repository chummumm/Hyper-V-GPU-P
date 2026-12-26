#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check samples from the client's original GBM allocation, not a VA download."""
import ctypes as c
import hashlib
import mmap
import fcntl
import os
from pathlib import Path
import struct
import sys
from share import check,U

def main(video,ref,mode):
    modes=('tile4','linear','preexport','linear-mod')
    check(mode in modes,mode)
    linear=mode!='tile4'
    c.CDLL('libavformat.so.61',mode=c.RTLD_GLOBAL)
    d=c.CDLL('./prime-pool.so')
    hashes=[r.split(',')[-1].strip() for r in Path(ref).read_text().splitlines() if r.startswith('0,')]
    profiles=d.start_pool(os.fsencode(video),modes.index(mode))
    check(profiles==13,('profiles',profiles))
    sid,w,h,pitch,uv,size=(U() for i in range(6))
    lib=c.CDLL('./accelp_drv_video.so')
    lib.gpup_3d_open.restype=lib.gpup_3d_sample.restype=c.c_void_p
    gfx=None
    ten=video.endswith('.hevc')
    try:
        for k,sha in enumerate(hashes):
            rc=d.next_frame(c.byref(sid),c.byref(w),c.byref(h))
            check(rc==1,('decode',k,rc))
            fd=d.original(sid,c.byref(pitch),c.byref(uv),c.byref(size))
            check(fd>=0,('original',k))
            try:
                if linear:
                    buf=mmap.mmap(fd,size.value,access=mmap.ACCESS_READ)
                    fcntl.ioctl(fd,0x40086200,struct.pack('Q',1))
                else:
                    if not gfx:
                        render=os.open('/dev/dri/renderD128',os.O_RDWR)
                        gfx=c.c_void_p(lib.gpup_3d_open(render,size))
                        os.close(render)
                        check(gfx,'3D context')
                    ptr=lib.gpup_3d_sample(gfx,fd,size,pitch,uv,w,h,c.c_bool(ten))
                    check(ptr,'sample original')
                digest=hashlib.sha256()
                for start,lines in ((0,h.value),(uv.value,h.value//2)):
                    row=w.value*(1+ten)
                    for i in range(lines):
                        off=start+pitch.value*i
                        digest.update(buf[off:off+row] if linear else c.string_at(ptr+off,row))
                if linear:
                    fcntl.ioctl(fd,0x40086200,struct.pack('Q',5))
                    buf.close()
                check(digest.hexdigest()==sha,('pixels',k))
            finally:
                os.close(fd)
        check(hashes and d.next_frame(c.byref(sid),c.byref(w),c.byref(h))==0,'frame count')
    finally:
        if gfx:check(lib.gpup_3d_close(gfx)==0,'3D close')
        pool=d.end_pool()
    check(pool>0,('pool releases',pool))
    print('client GBM -> VA',mode,w.value,h.value,'bits',10 if ten else 8,'exact',len(hashes),
          'targets',pool,'profiles',profiles)
if __name__=='__main__':
    main(*sys.argv[1:])
