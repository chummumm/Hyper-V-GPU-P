#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Require Rusticl's GPU ICD, compile OpenCL C, dispatch and validate every element."""
import ctypes as c
import os
from pathlib import Path
import sys
import tempfile

P, U, S = c.c_void_p, c.c_uint, c.c_size_t
ref = c.byref
cl = c.CDLL("libOpenCL.so.1")


def call(name, *args):
    rc = getattr(cl, 'cl' + name)(*args)
    if rc:
        raise RuntimeError((name, rc))


def new(name, *args):
    create = getattr(cl, 'clCreate' + name)
    create.restype = P
    rc = c.c_int()
    result = P(create(*args, ref(rc)))
    if not result or rc.value:
        raise RuntimeError((name, rc.value))
    return result


def run():
    plat, dev = P(), P()
    call('GetPlatformIDs', 1, ref(plat), None)
    text = c.create_string_buffer(2048)
    call('GetPlatformInfo', plat, 0x902, S(len(text)), text, None)
    if b'rusticl' not in text.value.lower():
        raise RuntimeError('Rusticl was not selected')
    call('GetDeviceIDs', plat, S(4), 1, ref(dev), None)
    call('GetDeviceInfo', dev, 0x102b, S(len(text)), text, None)
    name = text.value.decode()
    call('GetDeviceInfo', dev, 0x102f, S(len(text)), text, None)
    print(name, text.value.decode(), flush=True)
    ctx = new('Context', None, 1, ref(dev), None, None)
    queue = new('CommandQueueWithProperties', ctx, dev, None)
    src = (c.c_char_p * 1)(b'kernel void calc(global uint *v) { uint i = get_global_id(0); v[i] = v[i]*7u + i; }')
    program = new('ProgramWithSource', ctx, 1, src, None)
    try:
        call('BuildProgram', program, 1, ref(dev), b'-cl-std=CL1.2', None, None)
    except RuntimeError:
        call('GetProgramBuildInfo', program, dev, 0x1183, S(len(text)), text, None)
        print(text.value[:256])
        raise
    kernel = new('Kernel', program, b'calc')
    for count in (64, 4096, 65536):
        host = (U * count)(*range(count))
        buf = new('Buffer', ctx, S(33), S(c.sizeof(host)), host)
        call('SetKernelArg', kernel, 0, S(c.sizeof(buf)), ref(buf))
        call('EnqueueNDRangeKernel', queue, kernel, 1, None, ref(S(count)), ref(S(64)), 0, None, None)
        call('EnqueueReadBuffer', queue, buf, 1, S(0), S(c.sizeof(host)), host, 0, None, None)
        call('ReleaseMemObject', buf)
        if any(v != i * 8 for i, v in enumerate(host)):
            raise RuntimeError(('bad GPU result', count))
    for kind, obj in [('Kernel', kernel), ('Program', program), ('CommandQueue', queue), ('Context', ctx)]:
        call('Release'+kind, obj)
    print('Rusticl GPU: 69696 exact results')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as d:
        driver = Path(sys.argv[1]).resolve(strict=True)
        (Path(d) / 'gpup.icd').write_text(str(driver) + '\n')
        os.environ['OCL_ICD_VENDORS'] = d
        run()
