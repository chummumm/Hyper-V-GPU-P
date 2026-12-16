#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check Dozen's optional X11 loading in an otherwise headless process."""

import argparse
import ctypes as c
import os
from pathlib import Path

from unified import InstanceInfo, I, P, U, function, require


def xcb_loaded():
    return "/libxcb.so." in Path("/proc/self/maps").read_text()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--missing", type=Path, metavar="BACKEND",
                        help="expect a required X11 library to be unavailable")
    args = parser.parse_args()
    # Debian ships an optional device selection layer with eager XCB imports.
    # Isolate the ICD test without changing the application environment.
    os.environ["NODEVICE_SELECT"] = "1"
    vk = c.CDLL("libvulkan.so.1")
    create = function(vk, "vkCreateInstance", I, P, P, P)
    destroy = function(vk, "vkDestroyInstance", None, P, P)
    devices = function(vk, "vkEnumeratePhysicalDevices", I, P, P, P)
    require(not xcb_loaded(), "start with a clean process without XCB")
    for step, x11 in enumerate((False, True, False)):
        info = InstanceInfo(1)
        if x11:
            names = (c.c_char_p * 3)(b"VK_KHR_surface", b"VK_KHR_xcb_surface",
                                     b"VK_KHR_xlib_surface")
            info.extension_count = len(names)
            info.extensions = c.cast(names, P)
        instance = P()
        rc = create(c.byref(info), None, c.byref(instance))
        if x11 and args.missing:
            # A loader with one ICD can translate the driver's extension error
            # into VK_ERROR_INCOMPATIBLE_DRIVER. Check the ICD independently.
            require(rc in (-7, -9), f"unexpected loader status {rc}")
            icd = c.CDLL(str(args.missing.resolve(strict=True)))
            get = function(icd, "vk_icdGetInstanceProcAddr", P, P, c.c_char_p)
            address = get(None, b"vkCreateInstance")
            require(address, "missing ICD vkCreateInstance")
            direct = c.CFUNCTYPE(I, P, P, P)(address)
            rc = direct(c.byref(info), None, c.byref(instance))
            require(rc == -7, f"expected VK_ERROR_EXTENSION_NOT_PRESENT, got {rc}")
            print("missing X11 dependency handled")
            continue
        require(rc == 0, f"vkCreateInstance failed with {rc}")
        try:
            count = U()
            require(devices(instance, c.byref(count), None) == 0 and count.value,
                    "no Vulkan device")
            if x11:
                require(xcb_loaded(), "XCB not loaded on explicit request")
            elif step == 0:
                require(not xcb_loaded(), "unexpected XCB in headless Vulkan")
            print("X11 extensions" if x11 else "headless", "OK")
        finally:
            destroy(instance, None)


if __name__ == "__main__":
    main()
