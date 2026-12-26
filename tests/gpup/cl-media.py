#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Test the read-only VA import subset through the system OpenCL ICD."""
import ctypes as c
import hashlib
import os
from pathlib import Path
import sys
import tempfile
from share import U, check
P, S, I = c.c_void_p, c.c_size_t, c.c_int
CL = c.CDLL('libOpenCL.so.1')
def cl(name, *args, expected=0):
    rc = getattr(CL, 'cl'+name)(*args)
    check(rc == expected, (name, rc, expected))
def create(name,*args):
    f = getattr(CL,'clCreate'+name)
    f.restype = P
    err = I()
    out = P(f(*args,c.byref(err)))
    check(out and err.value == 0, (name,err.value))
    return out
def function(p,name,result,*args):
    f = CL.clGetExtensionFunctionAddressForPlatform
    f.restype = P
    addr = f(p,('cl'+name+'INTEL').encode())
    check(addr,name)
    return c.CFUNCTYPE(result,*args)(addr)
def main(video,reference):
    c.CDLL('libavformat.so.61', mode=c.RTLD_GLOBAL)
    dec=c.CDLL('./decode.so')
    hashes=[s.split(',')[-1].strip() for s in Path(reference).read_text().splitlines() if s.startswith('0,')]
    display,p,dev=P(),P(),P()
    check(dec.start(os.fsencode(video),c.byref(display))==0,'decoder')
    cl('GetPlatformIDs',1,c.byref(p),None)
    devices=function(p,'GetDeviceIDsFromVA_APIMediaAdapter',I,P,U,P,U,U,P,P)
    share=function(p,'CreateFromVA_APIMediaSurface',P,P,S,P,U,P)
    acquire,release=[function(p,'Enqueue'+x+'VA_APIMediaSurfaces',I,P,U,P,U,P,P) for x in ('Acquire','Release')]
    check(devices(p,0x4094,None,0x4095,1,c.byref(dev),None)==-1098,'invalid display')
    check(devices(p,0x4094,display,0x4095,1,c.byref(dev),None)==0,'get device')
    props=(S*7)(0x1084,p.value,0x4097,display.value,0x1085,1,0)
    ctx=create('Context',props,1,c.byref(dev),None,None)
    q=create('CommandQueue',ctx,dev,S(0))
    sid,w,h=U(),U(),U()
    def image(i,code=0,access=4):
        err=I()
        m=P(share(ctx,access,c.byref(sid),i,c.byref(err)))
        check(bool(m)==(code==0) and err.value==code,('share',i,err.value,code))
        return m
    out=None
    start=None
    try:
        for k,ref in enumerate(hashes):
            check(dec.next_frame(c.byref(sid),c.byref(w),c.byref(h))==1,'next')
            objs=[image(i) for i in range(2)]
            image(0,-1099)
            image(2,-30)
            image(0,-30,2)
            pair=(P*2)(*objs)
            duplicate=(P*2)(objs[0],objs[0])
            check(acquire(q,2,duplicate,0,None,None)==-30,'duplicate')
            check(release(q,2,pair,0,None,None)==-1101,'atomic')
            check(acquire(q,2,pair,0,None,None)==0,'acquire')
            check(acquire(q,2,pair,0,None,None)==-1100,'reacquire')
            pitch=0
            for i,m in enumerate(objs):
                returned=P()
                cl('GetMemObjectInfo',m,0x4098,S(c.sizeof(P)),c.byref(returned),None)
                check(returned.value==c.addressof(sid),'surface pointer')
                size=S()
                cl('GetImageInfo',m,0x1111,S(8),c.byref(size),None)
                elem=size.value
                if not i:
                    check(elem in (1,2),'depth')
                    pitch=w.value*elem
                    total=pitch*h.value*3//2
                    if not out:out=create('Buffer',ctx,S(1),S(total+64),None)
                check(elem*(w.value>>i)==pitch,'row span')
                fmt=(U*2)()
                cl('GetImageInfo',m,0x1110,S(8),fmt,None)
                check(fmt[0]==(0x10b2 if i else 0x10b0) and fmt[1]==(0x10d2 if elem>>i==1 else 0x10d3),'format')
                def copy(x,y,width,height,dst,expected=0):
                    cl('EnqueueCopyImageToBuffer',q,m,out,(S*3)(x,y,0),(S*3)(width,height,1),S(dst),0,None,None,expected=expected)
                copy(0,0,4,1,total+64,-30)
                copy(0,0,1<<28,1,0,-30)
                copy(0,0,w.value>>i,h.value>>i,32+i*pitch*h.value)
            check(release(q,2,pair,0,None,None)==0,'release')
            copy(0,0,4,1,0,-1101)
            for obj in (objs if k%2 else reversed(objs)):cl('ReleaseMemObject',obj)
            data=c.create_string_buffer(total)
            cl('EnqueueReadBuffer',q,out,1,S(32),S(total),data,0,None,None)
            check(hashlib.sha256(data.raw).hexdigest()==ref,('pixels',k))
            fds=len(os.listdir('/proc/self/fd'))
            if start is None:start=fds
            check(fds<=start+32,'descriptor leak')
        check(hashes and dec.next_frame(c.byref(sid),c.byref(w),c.byref(h))==0,'length')
        print('VA -> CL Tile4',w.value,h.value,'bits',8 if pitch==w.value else 10,'exact',len(hashes),'planes',2*len(hashes))
    finally:
        if out:cl('ReleaseMemObject',out)
        cl('ReleaseCommandQueue',q)
        cl('ReleaseContext',ctx)
        dec.end_decode()
if __name__=='__main__':
    with tempfile.TemporaryDirectory(dir='.') as directory:
        (Path(directory)/'accelp.icd').write_text(str(Path(os.getenv('GPUP_TEST_ICD','accelp_drv_video.so')).resolve(strict=True))+'\n')
        os.environ['OCL_ICD_VENDORS']=str(Path(directory).resolve())
        main(*sys.argv[1:])
