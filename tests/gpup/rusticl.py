#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Require Rusticl's GPU ICD, compile OpenCL C, dispatch and validate every element."""
import ctypes as c
import os
import math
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


def svm_roundtrip(ctx, dev, queue, kernel):
    caps = c.c_uint64()
    call('GetDeviceInfo', dev, 0x1053, S(c.sizeof(caps)), ref(caps), None)
    if not caps.value & 1:
        raise RuntimeError('missing coarse buffer SVM')
    alloc = cl.clSVMAlloc
    alloc.restype = P
    alloc.argtypes = [P, c.c_uint64, S, U]
    counts = (64, 1024, 16448, 65600)
    for r in range(3):
        ptrs = []
        try:
            for count in counts:
                ptr = P(alloc(ctx, 1, count * 4, 0))
                if not ptr or ptr.value % 65536:
                    raise RuntimeError(('SVM allocation or alignment failed', count))
                ptrs.append(ptr)
            if len({p.value for p in ptrs}) != len(counts):
                raise RuntimeError('duplicate SVM address')
            for i, (ptr, count) in enumerate(zip(ptrs, counts)):
                call('EnqueueSVMMap', queue, 1, S(2), ptr, S(4*count), 0, None, None)
                host = (U * count).from_address(ptr.value)
                for j in range(count):
                    host[j] = j + 101*i + 9*r
                call('EnqueueSVMUnmap', queue, ptr, 0, None, None)
                call('SetKernelArgSVMPointer', kernel, 0, ptr)
                call('EnqueueNDRangeKernel', queue, kernel, 1, None, ref(S(count)), ref(S(64)), 0, None, None)
            for i in reversed(range(len(counts))):
                ptr, count = ptrs[i], counts[i]
                call('EnqueueSVMMap', queue, 1, S(1), ptr, S(4*count), 0, None, None)
                valid = all(v == j*8 + 707*i + 63*r
                            for j, v in enumerate((U * count).from_address(ptr.value)))
                call('EnqueueSVMUnmap', queue, ptr, 0, None, None)
                if not valid:
                    raise RuntimeError(('bad SVM result', r, count))
        finally:
            call('Finish', queue)
            for ptr in ptrs:
                cl.clSVMFree(ctx, ptr)
    print('Rusticl coarse SVM:', 3*sum(counts), 'exact results')


def check_builtins(ctx, queue, program):
    # Nonconstant inputs exercise the linked OpenCL library, not just the
    # integer path or constant folding in the front end.
    n = 8192
    host = (c.c_float * n)(*((i+1)/1024.0 for i in range(n)))
    kernel = new('Kernel', program, b'builtins')
    buf = new('Buffer', ctx, S(33), S(c.sizeof(host)), host)
    try:
        call('SetKernelArg', kernel, 0, S(c.sizeof(buf)), ref(buf))
        call('EnqueueNDRangeKernel', queue, kernel, 1, None, ref(S(n)), ref(S(64)), 0, None, None)
        call('EnqueueReadBuffer', queue, buf, 1, S(0), S(c.sizeof(host)), host, 0, None, None)
        worst = 0.0
        for i, value in enumerate(host):
            x = (i + 1) / 1024.0
            error = abs(value - (math.sqrt(x) + math.sin(x) + math.log2(x)))
            if not math.isfinite(error) or error > 1e-5:
                raise RuntimeError(('bad builtins', i, value))
            worst = max(worst, error)
        print(f'Rusticl builtins: {n} checked, max absolute error {worst:.3g}')
    finally:
        call('ReleaseMemObject', buf)
        call('ReleaseKernel', kernel)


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
    src = (c.c_char_p * 1)(b"""
        kernel void calc(global uint *v) {
            uint i = get_global_id(0);
            v[i] = v[i]*7u + i;
        }
        kernel void builtins(global float *v) {
            uint i = get_global_id(0);
            float x = v[i];
            v[i] = sqrt(x) + sin(x) + log2(x);
        }
    """)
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
    check_builtins(ctx, queue, program)
    svm_roundtrip(ctx, dev, queue, kernel)
    for kind, obj in [('Kernel', kernel), ('Program', program), ('CommandQueue', queue), ('Context', ctx)]:
        call('Release'+kind, obj)
    print('Rusticl GPU: 69696 exact results')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as d:
        driver = Path(sys.argv[1]).resolve(strict=True)
        (Path(d) / 'accelp.icd').write_text(str(driver) + '\n')
        os.environ['OCL_ICD_VENDORS'] = d
        run()
