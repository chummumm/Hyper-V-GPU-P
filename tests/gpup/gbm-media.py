#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""VA -> libgbm -> native 3D. Require PRIME identity and verify actual pixels."""
import ctypes as c
import hashlib
import os
from pathlib import Path
import sys
from share import Descriptor, U, check

P, I, Q = c.c_void_p, c.c_int, c.c_uint64
NV12, P010, TILE = 0x3231564e, 0x30313050, (1<<56)+9
class Import(c.Structure):
    _fields_=[('w',U),('h',U),('fmt',U),('n',U),('fds',I*4),('stride',I*4),
              ('offset',I*4),('mod',Q)]

gbm=c.CDLL('libgbm.so.1')
def bind(name,result,*params):
    fn=getattr(gbm,'gbm_'+name)
    fn.restype=result
    fn.argtypes=params
    return fn
device=bind('create_device',P,I)
backend=bind('device_get_backend_name',c.c_char_p,P)
load=bind('bo_import',P,P,U,P,U)
release=bind('bo_destroy',None,P)
create=bind('bo_create',P,P,U,U,U,U)
getfd=bind('bo_get_fd_for_plane',I,P,I)
pitch=bind('bo_get_stride_for_plane',U,P,I)
offset=bind('bo_get_offset',U,P,I)
modifier=bind('bo_get_modifier',Q,P)
count=bind('bo_get_plane_count',I,P)
mapping=bind('bo_map',P,P,U,U,U,U,U,P,P)
unmap=bind('bo_unmap',None,P,P)

def buffers(g,fmt):
    check(not create(g,321,180,fmt,0),'odd width')
    check(not create(g,320,180,fmt,32),'protected')
    bo=create(g,320,180,fmt,16)
    check(bo and count(bo)==2 and modifier(bo)==0 and offset(bo,1)==pitch(bo,0)*192,'linear')
    pixel=2 if fmt==P010 else 1
    row,cookie=U(),P()
    p=mapping(bo,4,1,8,2,2,c.byref(row),c.byref(cookie))
    check(p and row.value>=320*pixel,'map')
    c.memset(p,0x73,8*pixel)
    unmap(bo,cookie)
    p=mapping(bo,0,0,320,180,1,c.byref(row),c.byref(cookie))
    check(p and c.string_at(p+row.value+4*pixel,8*pixel)==b'\x73'*(8*pixel),'map offset')
    unmap(bo,cookie)
    release(bo)

def main(video,ref):
    hashes=[s.split(',')[-1].strip() for s in Path(ref).read_text().splitlines() if s.startswith('0,')]
    c.CDLL('libavformat.so.61', mode=c.RTLD_GLOBAL)
    dec,va=c.CDLL('./decode.so'),c.CDLL('libva.so.2')
    lib=c.CDLL('./accelp_drv_video.so')
    lib.gpup_3d_open.restype=lib.gpup_3d_sample.restype=P
    lib.gpup_3d_sample.argtypes=[P,I,U,U,U,U,U,c.c_bool]
    fd=os.open('/dev/dri/renderD128',os.O_RDWR)
    g=device(fd)
    check(g and backend(g)==b'accelp','GBM driver')
    for fmt in (NV12,P010):buffers(g,fmt)
    display=P()
    check(dec.start(os.fsencode(video),c.byref(display))==0,'decoder')
    sid,w,h=U(),U(),U()
    gfx=None
    try:
        for i,ref in enumerate(hashes):
            check(dec.next_frame(c.byref(sid),c.byref(w),c.byref(h))==1,'next')
            d=Descriptor()
            check(va.vaExportSurfaceHandle(display,sid,0x40000000,9,c.byref(d))==0,'export')
            obj=d.objects[0]
            layer=d.layers[0]
            check(obj.modifier==TILE and d.fourcc in (NV12,P010),'format')
            data=Import(d.width,d.height,d.fourcc,1,(I*4)(obj.fd),(I*4)(*layer.pitch),
                        (I*4)(*layer.offset),TILE)
            a=load(g,0x5504,c.byref(data),0)
            data.n=2
            data.fds[1]=os.dup(obj.fd)
            b=load(g,0x5504,c.byref(data),0)
            check(a and b and count(a)==2 and modifier(b)==TILE,'two imports')
            check(not load(g,0x5504,c.byref(data),16),'tiled as linear')
            data.offset[1]-=1
            check(not load(g,0x5504,c.byref(data),0),'bad offset')
            data.offset[1]+=1
            check(not mapping(b,0,0,8,8,1,c.byref(U()),c.byref(P())),'tiled CPU map')
            release(a)
            os.close(data.fds[1])
            s=os.fstat(obj.fd)
            os.close(obj.fd)
            prime=getfd(b,i%2)
            check(prime>=0 and not os.get_inheritable(prime) and os.path.samestat(s,os.fstat(prime)),'identity')
            row,uv=pitch(b,0),offset(b,1)
            check(row==pitch(b,1)==layer.pitch[0] and uv==layer.offset[1],'layout')
            release(b)
            if not gfx:
                render=os.open('/dev/dri/renderD128',os.O_RDWR)
                gfx=P(lib.gpup_3d_open(render,U(obj.size)))
                os.close(render)
                check(gfx,'3D')
            ten=d.fourcc==P010
            image=lib.gpup_3d_sample(gfx,prime,obj.size,row,uv,w,h,ten)
            os.close(prime)
            check(image,'sample')
            digest=hashlib.sha256()
            for base,n in ((0,h.value),(uv,h.value//2)):
                for j in range(n):digest.update(c.string_at(image+base+j*row,w.value*(1+ten)))
            check(digest.hexdigest()==ref,('pixels',i))
        check(hashes and dec.next_frame(c.byref(sid),c.byref(w),c.byref(h))==0,'length')
        print('VA -> GBM -> 3D',w.value,h.value,'bits',10 if ten else 8,'exact',len(hashes),'same-dmabuf',len(hashes))
    finally:
        if gfx:check(lib.gpup_3d_close(gfx)==0,'close')
        dec.end_decode()
        bind('device_destroy',None,P)(g)
        os.close(fd)
if __name__=='__main__':
    main(*sys.argv[1:])
