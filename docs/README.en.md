# Mesa Hyper-V GPU-P

GPU-P support for Linux guests on Hyper-V, tested primarily with Debian 13 x86-64 and the Intel Arrow Lake iGPU (PCI ID `8086:7D67`).

The project combines Mesa's Dozen (Vulkan) and Gallium D3D12 (OpenGL/VA-API) with a small GPL-licensed DRM module. The `dxgdrm` module exposes a render node and PRIME buffer allocation. GPU submission goes through the D3D12 userspace runtime and Microsoft `dxgkrnl` over GPU-P.

The `unified` target links the Vulkan ICD, OpenGL driver and VA-API entry point into one Mesa library. The loader and API dispatch libraries retain their standard interfaces. The `video` target uses the same patched source tree to build without window-system dependencies for separate media runtimes. The two targets share the codec, scaling and synchronization changes. Run `tests/unified.py` with both initialization orders to check that all three APIs use one mapped backend.

The optional [dxgkrnl patch set](DXG.zh-CN.md) targets a pinned WSL2 kernel source tree and Debian 6.12 headers. It routes null-adapter feature queries over the global VMBus channel and keeps expected DXCore probe failures at debug level without changing their return codes. The transport and DRM provider remain separate modules.

The Arrow Lake video changes include hardware codec fixes, P010 downscaling using the actual source and destination dimensions, and GPU subtitle blending for supported NV12 surfaces. The Wayland helpers let Chromium import supported VA-API decode surfaces into Mesa GL. This avoids a CPU readback and re-upload on the tested display path. Chromium's tested headless session uses Weston.

Start with the [build and setup guide](BUILD.zh-CN.md) and the [test coverage and limitations](VALIDATION.zh-CN.md). [NOTICE.md](../NOTICE.md) lists the upstream commit and the component licenses. This is a source release. The Microsoft and Intel runtime files are supplied by the hardware and virtualization environment. Application-specific OpenCL programs can be generated locally using the included tools and appropriate source code.
