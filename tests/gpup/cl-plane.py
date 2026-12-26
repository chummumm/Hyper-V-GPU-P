#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""VA -> OpenCL ICD -> 3D. Only the final test oracle downloads pixels."""
import ctypes as c
import fcntl
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile
from share import Descriptor, U, check

P, S, I = c.c_void_p, c.c_size_t, c.c_int
CL = c.CDLL("libOpenCL.so.1")
BUILTIN = b"gpup_plane_xor"
READ, WRITE, DMA_BUF = 4, 2, 0x2067
NV12, P010 = 0x3231564e, 0x30313050
DWORD = 0xffffffff

def cl(name, *args, expected=0):
    fn = getattr(CL, "cl"+name)
    rc = fn(*args)
    check(rc == expected, (name, rc, expected))

def create(name, *args, expected=0):
    fn = getattr(CL, "clCreate"+name)
    fn.restype = P
    err = I()
    handle = P(fn(*args, c.byref(err)))
    check(bool(handle) == (expected == 0) and err.value == expected, (name, err.value, expected))
    return handle

def bind(ctx, fd, size, flags, expected=0):
    owned = os.dup(fd)
    try:
        obj = create("BufferWithProperties", ctx, (S*3)(DMA_BUF, owned, 0), S(flags),
                     S(size), None, expected=expected)
        if not expected:
            owned = -1  # the ICD took ownership
        return obj
    finally:
        if owned >= 0:
            os.fstat(owned)  # unsuccessful imports must leave the fd open
            os.close(owned)

def allocate(size):
    dev = os.open("/dev/dri/renderD128", os.O_RDWR)
    try:
        create_gem = bytearray(struct.pack("QII", size, 0, 0))
        fcntl.ioctl(dev, 0xc0106440, create_gem)
        handle = struct.unpack("QII", create_gem)[2]
        export = bytearray(struct.pack("IIi", handle, os.O_CLOEXEC | os.O_RDWR, -1))
        fcntl.ioctl(dev, 0xc00c642d, export)
        return struct.unpack("IIi", export)[2]
    finally:
        os.close(dev)

def extension(platform, name):
    get = CL.clGetExtensionFunctionAddressForPlatform
    get.restype = P
    fn = get(platform, b"clEnqueue"+name+b"ExternalMemObjectsKHR")
    check(fn, ("missing external memory extension", name))
    return c.CFUNCTYPE(I, P, U, P, U, P, P)(fn)

class Compute:
    def __init__(self):
        platform, device, count = P(), P(), U()
        cl("GetPlatformIDs", 1, c.byref(platform), c.byref(count))
        check(count.value == 1, "isolated ICD")
        cl("GetDeviceIDs", platform, S(4), 1, c.byref(device), c.byref(count))
        buf = c.create_string_buffer(256)
        cl("GetDeviceInfo", device, 0x103f, S(len(buf)), buf, None)
        check(buf.value == BUILTIN, "unexpected built-in list")
        self.acquire = extension(platform, b"Acquire")
        self.release = extension(platform, b"Release")
        self.ctx = create("Context", None, 1, c.byref(device), None, None)
        self.queue = create("CommandQueueWithProperties", self.ctx, device, None)
        program = create("ProgramWithBuiltInKernels", self.ctx, 1, c.byref(device), BUILTIN)
        self.kernel = create("Kernel", program, BUILTIN)
        cl("ReleaseProgram", program)
        self.sources = {}
        self.dst = None

    def close(self):
        cl("Finish", self.queue)
        cl("ReleaseKernel", self.kernel)
        for m in self.sources.values():
            cl("ReleaseMemObject", m)
        if self.dst:
            cl("ReleaseMemObject", self.dst)
        cl("ReleaseCommandQueue", self.queue)
        cl("ReleaseContext", self.ctx)

    def process(self, fd, dstfd, size, offset, y_mask, uv_mask, negative):
        key = os.fstat(fd).st_ino
        if key not in self.sources:
            self.sources[key] = bind(self.ctx, fd, size, READ)
        src = self.sources[key]
        if not self.dst:
            self.dst = bind(self.ctx, dstfd, size, WRITE)
        pair = (P*2)(src, self.dst)
        def arg(i, v):
            cl("SetKernelArg", self.kernel, i, S(c.sizeof(v)), c.byref(v))
        def submit(expected=0, local=1024):
            cl("EnqueueNDRangeKernel", self.queue, self.kernel, 1, None, c.byref(S(size//4)),
               c.byref(S(local)), 0, None, None, expected=expected)
        for i, v in enumerate((src, self.dst, U(size//4), U(offset//4), U(y_mask), U(uv_mask))):
            arg(i, v)
        if negative:
            bind(self.ctx, fd, size, READ, expected=-59)
            bind(self.ctx, fd, size-4, READ, expected=-61)
            submit(-59)
            check(self.acquire(self.queue, 2, (P*2)(src, src), 0, None, None) == -30, "duplicate")
        check(self.acquire(self.queue, 2, pair, 0, None, None) == 0, "acquire")
        try:
            if negative:
                check(self.acquire(self.queue, 2, pair, 0, None, None) == -59, "acquire twice")
                submit(-54, 512)
                arg(2, U(size//4+1))
                submit(-50)
                arg(2, U(size//4))
                arg(1, src)
                submit(-59)
                arg(1, self.dst)
            submit()
        finally:
            check(self.release(self.queue, 2, pair, 0, None, None) == 0, "release")
        if negative:
            submit(-59)

class Encoder:
    """Feed the compute output to VDEnc without importing it into a CPU address space."""
    def __init__(self, lib, w, h):
        self.lib = lib
        lib.gpup_encode_open.restype = P
        lib.gpup_encode_prime.argtypes = [P, I, U, U, U, c.POINTER(P)]
        dev = os.open("/dev/dri/renderD128", os.O_RDWR)
        try:
            self.encoder = P(lib.gpup_encode_open(dev, w, h, 24, 24))
        finally:
            os.close(dev)
        check(self.encoder, "encoder open")
        check(lib.gpup_encode_framerate(self.encoder, 24, 1) == 0, "frame rate")

    def submit(self, fd, size, pitch, uv):
        ptr = P()
        n = self.lib.gpup_encode_prime(self.encoder, fd, size, pitch, uv, c.byref(ptr))
        check(n > 4 and ptr, "encode")
        sys.stdout.buffer.write(c.string_at(ptr, n))

    def close(self):
        check(self.lib.gpup_encode_close(self.encoder) == 0, "encoder close")

def check_driver():
    files = set()
    for line in Path("/proc/self/maps").read_text().splitlines():
        item = line.split(maxsplit=5)
        if len(item) < 6:
            continue
        name = Path(item[5]).name
        check(not name.startswith(("libd3d12", "libdxcore", "libwsl_compute_helper", "libvulkan_dzn",
                                   "libigdrcl", "libigc.", "libigdfcl.")), ("unexpected runtime", name))
        if name.startswith("accelp") and name.endswith(".so"):
            files.add((item[3], item[4]))
    check(len(files) == 1, ("driver count", len(files)))
    print("single accelp DSO, no legacy runtime", file=sys.stderr)

def run(video, ref, mode="normal"):
    check(mode in ("normal", "early", "encode"), "unknown mode")
    encode = mode == "encode"
    encoder = None
    refs = [bytes.fromhex(v.split(",")[-1].strip()) for v in Path(ref).read_text().splitlines()
            if v.startswith("0,")]
    check(refs, "no software reference")
    c.CDLL("libavformat.so.61", mode=c.RTLD_GLOBAL)
    dec, va = c.CDLL("./decode.so"), c.CDLL("libva.so.2")
    lib = c.CDLL("./accelp_drv_video.so")
    lib.gpup_3d_open.restype = lib.gpup_3d_sample.restype = P
    lib.gpup_3d_sample.argtypes = [P, I, U, U, U, U, U, c.c_bool]
    if not encode:
        dev = os.open("/dev/dri/renderD128", os.O_RDWR)
        gfx = P(lib.gpup_3d_open(dev, 32 << 20))
        os.close(dev)
        check(gfx, "3D open")
    display, surface, w, h = P(), U(), U(), U()
    check(dec.start(os.fsencode(video), c.byref(display)) == 0, "decoder open")
    queue = Compute()
    count, dst, size = 0, -1, None
    try:
        while True:
            rc = dec.next_frame(c.byref(surface), c.byref(w), c.byref(h))
            if rc == 0:
                break
            check(rc == 1 and count < len(refs), ("decode", rc))
            check(va.vaSyncSurface(display, surface) == 0, "producer completion")
            d = Descriptor()
            check(va.vaExportSurfaceHandle(display, surface, 0x40000000, 9, c.byref(d)) == 0, "export")
            o, layer = d.objects[0], d.layers[0]
            try:
                ten = d.fourcc == P010
                pitch, uv = layer.pitch[0], layer.offset[1]
                row = w.value * (2 if ten else 1)
                check(d.fourcc in (P010, NV12) and d.nobjects == d.nlayers == 1 and
                      layer.format == d.fourcc and layer.planes == 2 and not layer.offset[0] and
                      not layer.objects[0] and not layer.objects[1] and pitch == layer.pitch[1] and
                      o.modifier == (1 << 56)+9 and w.value <= d.width and h.value <= d.height and
                      row <= pitch and pitch % 128 == 0 and uv % 4096 == 0 and
                      uv >= pitch*h.value and uv + pitch*(h.value//2) <= o.size, "layout")
                if dst < 0:
                    size = o.size
                    dst = allocate(size)
                check(o.size == size, "unexpected size change")
                if mode == "early":
                    dec.end_decode()
                    dec = None
                def read(fd):
                    ptr = lib.gpup_3d_sample(gfx, fd, size, pitch, uv, w, h, ten)
                    check(ptr, "3D sample")
                    def plane(start, lines):
                        if row == pitch:
                            return c.string_at(ptr+start, lines*row)
                        return b"".join(c.string_at(ptr+start+i*pitch, row) for i in range(lines))
                    return plane(0, h.value), plane(uv, h.value//2)
                mask = 0xffc0ffc0 if ten else DWORD
                masks = [(mask, 0), (0, mask), (mask, mask)]
                y, chroma = masks[count%3]
                if encode:
                    check(not ten, "AVC test requires NV12")
                    if not encoder:
                        encoder = Encoder(lib, w, h)
                    y, chroma = DWORD, 0
                queue.process(o.fd, dst, size, uv, y, chroma, count == 0)
                if not count:
                    check_driver()
                if encoder:
                    encoder.submit(dst, size, pitch, uv)
                    count += 1
                    continue
                if mode == "early":
                    queue.close()
                filtered = read(dst)
                original = read(o.fd)
                check(hashlib.sha256(b"".join(original)).digest() == refs[count], ("source", count))
                for i, (before, after, flip) in enumerate(zip(original, filtered, (y, chroma))):
                    want = before
                    if flip:
                        want = (int.from_bytes(before, "little") ^
                                int.from_bytes((struct.pack("<I", flip)*((len(before)+3)//4))[:len(before)], "little")
                                ).to_bytes(len(before), "little")
                    check(want == after, ("plane", count, i))
                count += 1
            finally:
                os.close(o.fd)
            if mode == "early":
                break
    finally:
        if dst >= 0:
            os.close(dst)
        if dec:
            dec.end_decode()
            queue.close()
        if encoder:
            encoder.close()
        if not encode:
            check(lib.gpup_3d_close(gfx) == 0, "3D close")
    check(count == (1 if mode == "early" else len(refs)), "frame count")
    if encode:
        print(f"CL to VDEnc frames={count} src_imports={len(queue.sources)} dst_imports=1",
              file=sys.stderr)
        return
    print(f'{"P010" if ten else "NV12"} {w.value}x{h.value} {mode} exact={count} '
          f'src_imports={len(queue.sources)} dst_imports=1 negatives=9', flush=True)

if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=".") as icds:
        path = Path("accelp_drv_video.so").resolve(strict=True)
        (Path(icds)/"accelp.icd").write_text(str(path)+"\n")
        os.environ["OCL_ICD_VENDORS"] = str(Path(icds).resolve())
        run(*sys.argv[1:])
