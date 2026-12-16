#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check live Vulkan, GLES and VA-API entry points in one Linux process."""

import argparse
import ctypes as c
from contextlib import ExitStack
import os
from pathlib import Path

P, I, U = c.c_void_p, c.c_int, c.c_uint32


def function(lib, name, restype, *argtypes):
    fn = getattr(lib, name)
    fn.restype = restype
    fn.argtypes = argtypes
    return fn


def require(ok, text):
    if not ok:
        raise RuntimeError(text)


class InstanceInfo(c.Structure):
    _fields_ = [
        ("sType", U), ("pNext", P), ("flags", U), ("application", P),
        ("layer_count", U), ("layers", P), ("extension_count", U), ("extensions", P),
    ]


def vulkan(stack):
    vk = c.CDLL("libvulkan.so.1")
    instance = P()
    create = function(vk, "vkCreateInstance", I, P, P, P)
    require(create(c.byref(InstanceInfo(1)), None, c.byref(instance)) == 0, "vkCreateInstance")
    stack.callback(function(vk, "vkDestroyInstance", None, P, P), instance, None)
    devices = function(vk, "vkEnumeratePhysicalDevices", I, P, P, P)
    count = U()
    require(devices(instance, c.byref(count), None) == 0 and count.value, "no Vulkan device")
    handles = (P * count.value)()
    require(devices(instance, c.byref(count), handles) == 0, "Vulkan enumeration")
    properties = function(vk, "vkGetPhysicalDeviceProperties", None, P, P)
    for handle in handles:
        # VkPhysicalDeviceProperties starts with five uint32 fields and deviceName[256].
        buf = (c.c_uint64 * 512)()
        properties(handle, buf)
        name = c.string_at(c.addressof(buf) + 20, 256).split(b"\0", 1)[0]
        if b"Direct3D12" in name:
            print("Vulkan", name.decode(errors="replace"))
            return
    raise RuntimeError("no Dozen physical device")


def gles(stack):
    egl = c.CDLL("libEGL.so.1")
    display = function(egl, "eglGetPlatformDisplay", P, U, P, P)(0x31DD, None, None)
    init = function(egl, "eglInitialize", U, P, P, P)
    require(display and init(display, None, None), "surfaceless EGL")
    stack.callback(function(egl, "eglTerminate", U, P), display)
    config, count = P(), I()
    # EGL_SURFACE_TYPE=PBUFFER_BIT, EGL_RENDERABLE_TYPE=OPENGL_ES2_BIT
    attrs = (I * 5)(0x3033, 1, 0x3040, 4, 0x3038)
    choose = function(egl, "eglChooseConfig", U, P, P, P, I, P)
    require(choose(display, attrs, c.byref(config), 1, c.byref(count)) and count.value, "EGL config")
    create = function(egl, "eglCreateContext", P, P, P, P, P)
    ctx = create(display, config, None, (I * 3)(0x3098, 2, 0x3038))
    require(ctx, "eglCreateContext")
    stack.callback(function(egl, "eglDestroyContext", U, P, P), display, ctx)
    use = function(egl, "eglMakeCurrent", U, P, P, P, P)
    require(use(display, None, None, ctx), "eglMakeCurrent")
    stack.callback(use, display, None, None, None)
    name = function(c.CDLL("libGLESv2.so.2"), "glGetString", c.c_char_p, U)(0x1F01)
    require(name and b"D3D12" in name, "unexpected OpenGL ES renderer")
    print("GLES", name.decode(errors="replace"))


def video(stack, render):
    fd = os.open(render, os.O_RDWR | os.O_CLOEXEC)
    stack.callback(os.close, fd)
    va = c.CDLL("libva.so.2")
    drm = c.CDLL("libva-drm.so.2")
    display = function(drm, "vaGetDisplayDRM", P, I)(fd)
    init = function(va, "vaInitialize", I, P, P, P)
    require(display and init(display, c.byref(I()), c.byref(I())) == 0, "vaInitialize")
    stack.callback(function(va, "vaTerminate", I, P), display)
    name = function(va, "vaQueryVendorString", c.c_char_p, P)(display)
    require(name and b"D3D12" in name, "unexpected VA driver")
    print("VA-API", name.decode(errors="replace"))


def check_mapping(backend):
    target = backend.stat()
    found = set()
    for line in Path("/proc/self/maps").read_text().splitlines():
        fields = line.split(None, 5)
        if len(fields) != 6 or "x" not in fields[1]:
            continue
        name = Path(fields[5]).name
        if name.startswith(("libgallium", "libvulkan_dzn")) or name.endswith("_drv_video.so"):
            major, minor = (int(x, 16) for x in fields[3].split(":"))
            found.add((os.makedev(major, minor), int(fields[4])))
    require(found == {(target.st_dev, target.st_ino)}, "expected only the specified Mesa backend")
    print("one mapped Mesa backend")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backend", type=Path)
    parser.add_argument("render", type=Path)
    parser.add_argument("--gl-first", action="store_true")
    args = parser.parse_args()
    with ExitStack() as stack:
        if not args.gl_first:
            vulkan(stack)
        gles(stack)
        video(stack, args.render)
        if args.gl_first:
            vulkan(stack)
        check_mapping(args.backend)


if __name__ == "__main__":
    main()
