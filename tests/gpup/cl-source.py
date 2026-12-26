#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run against a private gpup ICD with GPUP_OCLOC and its runtime configured."""
import ctypes as c
import os
from pathlib import Path
import tempfile

P, U, S = c.c_void_p, c.c_uint, c.c_size_t
ref = c.byref
cl = c.CDLL("libOpenCL.so.1")


def call(name, *args, expected=0):
    rc = getattr(cl, "cl"+name)(*args)
    if rc != expected:
        raise RuntimeError((name, rc, expected))


def create(name, *args, expected=0):
    fn = getattr(cl, "clCreate"+name)
    fn.restype = P
    rc = c.c_int()
    result = P(fn(*args, ref(rc)))
    if rc.value != expected or bool(result) != (expected == 0):
        raise RuntimeError((name, rc.value, expected))
    return result


def program(ctx, device, source, flags=None, failure=False):
    parts = (c.c_char_p * 2)(source[:7], source[7:])
    sizes = (S * 2)(7, len(source)-7)
    p = create("ProgramWithSource", ctx, 2, parts, sizes)
    rc = cl.clBuildProgram(p, 1, ref(device), flags, None, None)
    log = c.create_string_buffer(4096)
    call("GetProgramBuildInfo", p, device, 0x1183, S(len(log)), log, None)
    if failure:
        assert rc == -11 and log.value
        create("Kernel", p, b"missing", expected=-45)
        call("ReleaseProgram", p)
        return
    if rc:
        raise RuntimeError((rc, log.value[:300]))
    return p


def run():
    device, platform, enabled = P(), P(), U()
    call("GetPlatformIDs", 1, ref(platform), None)
    call("GetDeviceIDs", platform, S(4), 1, ref(device), None)
    call("GetDeviceInfo", device, 0x1028, S(4), ref(enabled), None)
    assert enabled.value
    ctx = create("Context", None, 1, ref(device), None, None)
    q = create("CommandQueueWithProperties", ctx, device, None)
    example = (c.c_char_p * 1)(b"__kernel void empty(void) {}")
    p = create("ProgramWithSource", ctx, 1, example, None)
    path = os.environ.pop("GPUP_OCLOC")
    try:
        call("GetDeviceInfo", device, 0x1028, S(4), ref(enabled), None)
        assert not enabled.value
        call("BuildProgram", p, 1, ref(device), None, None, None, expected=-3)
    finally:
        os.environ["GPUP_OCLOC"] = path
    call("BuildProgram", p, 1, ref(device), b"-I.", None, None, expected=-43)
    call("ReleaseProgram", p)
    n = 4096
    a = (c.c_float*n)(*(i % 37 for i in range(n)))
    b = (c.c_float*n)(*(100-i % 51 for i in range(n)))
    size = S(c.sizeof(a))
    x = create("Buffer", ctx, S(4 | 32), size, a)
    y = create("Buffer", ctx, S(4 | 32), size, b)
    out = create("Buffer", ctx, S(2), size, None)
    p = program(ctx, device, b"""
        __kernel void saxpy(__global const float *x, __global const float *y,
                            __global float *result, float factor, uint n) {
           size_t i = get_global_id(0);
           if (i < n) result[i] = x[i]*factor + y[i] + BIAS;
        }
        __kernel void grid(__global uint *out, uint base) {
           size_t x = get_global_id(0) - get_global_offset(0);
           size_t y = get_global_id(1) - get_global_offset(1);
           out[y*get_global_size(0)+x] = base + x + y*1000;
        }
        __kernel void cube(__global uint *out) {
           size_t x=get_global_id(0), y=get_global_id(1), z=get_global_id(2);
           out[(z*16+y)*16+x] = z*10000 + y*100 + x;
        }
        __kernel void sums(__global const float *x, __global uint *totals) {
           __local uint sum;
           if (!get_local_id(0)) sum = 0;
           barrier(CLK_LOCAL_MEM_FENCE);
           atomic_add(&sum, (uint)x[get_global_id(0)]);
           barrier(CLK_LOCAL_MEM_FENCE);
           if (!get_local_id(0)) atomic_add(totals + get_group_id(0), sum);
        }
    """, b"-DBIAS=7")
    create("Kernel", p, b"unknown", expected=-46)
    names = c.create_string_buffer(128)
    call("GetProgramInfo", p, 0x1168, S(len(names)), names, None)
    assert set(names.value.split(b";")) == {b"saxpy", b"grid", b"cube", b"sums"}
    for name, args, global_size, local, start, ctype, expected in (
        (b"saxpy", (x, y, out, c.c_float(1.5), U(n)), (n,), (256,), None,
         c.c_float, lambda i: a[i]*1.5+b[i]+7),
        (b"grid", (out, U(13)), (64, 64), (16, 16), (5, 2),
         U, lambda i: 13+i%64+(i//64)*1000),
        (b"cube", (out,), (16, 16, 16), (8, 4, 4), None,
         U, lambda i: (i//256)*10000+(i//16 % 16)*100+i%16),
    ):
        k = create("Kernel", p, name)
        call("BuildProgram", p, 1, ref(device), None, None, None, expected=-59)
        dims = len(local)
        vec = S*dims
        for i, arg in enumerate(args):
            call("SetKernelArg", k, i, S(c.sizeof(arg)), ref(arg))
        call("EnqueueNDRangeKernel", q, k, dims, None, vec(*global_size),
             vec(*([3]*dims)), 0, None, None, expected=-54)
        print("submit", name.decode(), flush=True)
        event = P()
        call("EnqueueNDRangeKernel", q, k, dims, vec(*start) if start else None,
             vec(*global_size), vec(*local), 0, None, ref(event))
        call("WaitForEvents", 1, ref(event))
        call("ReleaseEvent", event)
        host = (ctype*n)()
        call("EnqueueReadBuffer", q, out, 1, S(0), size, host, 0, None, None)
        for i in range(n):
            if host[i] != expected(i):
                raise RuntimeError((name, i, host[i], expected(i)))
        print(name.decode(), n, "values verified", flush=True)
        call("ReleaseKernel", k)
    k = create("Kernel", p, b"sums")
    totals = (U*16)()
    sums = create("Buffer", ctx, S(1 | 32), S(c.sizeof(totals)), totals)
    for i, arg in enumerate((x, sums)):
        call("SetKernelArg", k, i, S(c.sizeof(arg)), ref(arg))
    for _ in range(2):
        call("EnqueueNDRangeKernel", q, k, 1, None, ref(S(n)), ref(S(256)), 0, None, None)
    call("EnqueueReadBuffer", q, sums, 1, S(0), S(c.sizeof(totals)), totals, 0, None, None)
    for i in range(16):
        assert totals[i] == 2*sum(a[256*i:256*i+256]), (i, totals[i])
    print("barriers and local/global atomics verified", flush=True)
    call("ReleaseKernel", k)
    call("ReleaseMemObject", sums)
    call("ReleaseProgram", p)
    program(ctx, device, b"__kernel void broken( {", failure=True)
    for m in (x, y, out):
        call("ReleaseMemObject", m)
    call("ReleaseCommandQueue", q)
    call("ReleaseContext", ctx)
    print("compiler and error handling verified")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        os.environ["OCL_ICD_VENDORS"] = directory
        os.environ.pop("OCL_ICD_FILENAMES", None)
        driver = Path("accelp.so").resolve(strict=True)
        (Path(directory)/"accelp.icd").write_text(str(driver)+"\n")
        run()
