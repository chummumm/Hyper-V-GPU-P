# Sources and licenses

- Mesa is based on commit [4e4fed8f5c6c4a53d42da4b853a93539303258c4](https://gitlab.freedesktop.org/mesa/mesa/-/commit/4e4fed8f5c6c4a53d42da4b853a93539303258c4). The patch series preserves the copyright notices and SPDX identifiers carried by upstream files. See [Mesa's licensing notes](https://docs.mesa3d.org/license.html).
- Original userspace code, shader sources and scripts are under the [MIT License](LICENSES/MIT.txt). The DXIL headers in the video patch correspond to the included HLSL. The optional ahead-of-time media program tool accepts user-supplied OpenCL sources. The originating program's license governs those sources and generated programs.
- The `dxgdrm` kernel module is GPL-2.0-only. The userspace ABI header includes the Linux syscall exception. See [GPL version 2](LICENSES/GPL-2.0-only.txt) and the [Linux syscall note](LICENSES/Linux-syscall-note.txt).
- The VA loader patch targets [libva 2.22.0](https://github.com/intel/libva/tree/2.22.0) under the applicable upstream file license. The DRM adapter identification example targets [libdrm 2.4.124](https://gitlab.freedesktop.org/mesa/drm/-/tags/libdrm-2.4.124).
- The `kernel/dxgkrnl` patches and kernel additions are GPL-2.0-only. The build script verifies the source files of the Microsoft guest kernel transport against [WSL2 Linux Kernel commit 3982a2100b5f763d875296f55a21df102a9c7dca](https://github.com/microsoft/WSL2-Linux-Kernel/commit/3982a2100b5f763d875296f55a21df102a9c7dca). DirectX-Headers is acquired separately through Mesa's pinned `v1.620.2` wrap or a compatible system package.

## Experimental native driver

- The `kernel/gpup` changes use the pinned Microsoft kernel source listed above. The kernel code is GPL-2.0-only. The UAPI header includes the Linux syscall exception.
- The native decoder uses Mesa's GFX125 command definitions and is based in part on the H.264 and HEVC implementations in `src/intel/vulkan/genX_cmd_video.c`. See [Mesa notices](native/gpup/MESA-NOTICES.txt).
- The 3D bring-up code uses [IGT GPU Tools 2.0](https://gitlab.freedesktop.org/drm/igt-gpu-tools/-/tree/v2.0) render state and shader code at build time. See [IGT notices](native/gpup/IGT-NOTICES.txt). The Xe2 header is copyright © 2024 Intel Corporation, MIT.
- The build uses headers from [compute-runtime](https://github.com/intel/compute-runtime/tree/26.44.40734.8) and [gmmlib](https://github.com/intel/gmmlib/tree/intel-gmmlib-22.10.2). The runtime requires the guest vendor's separate `libwsl_compute_helper.so`. No Windows driver or vendor runtime binaries are included.
- The experimental transfer probe builds against the [Khronos Vulkan headers](https://github.com/KhronosGroup/Vulkan-Headers) in Mesa and uses the [Vulkan loader ICD interface](https://github.com/KhronosGroup/Vulkan-Loader/blob/main/docs/LoaderDriverInterface.md). The system loader is supplied separately.
- The [Intel media-driver HEVC slice code](https://github.com/intel/media-driver/blob/intel-media-25.2.3/media_softlet/agnostic/common/codec/hal/dec/hevc/packet/decode_hevc_slice_packet.cpp) was consulted for reference. The native path does not load iHD.
