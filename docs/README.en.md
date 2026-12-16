# Mesa Hyper-V GPU-P

GPU-P support for Linux guests on Hyper-V, tested primarily with Debian 13 x86-64 and the Intel Arrow Lake iGPU (PCI ID `8086:7D67`).

The project combines Mesa's Dozen (Vulkan) and Gallium D3D12 (OpenGL/VA-API) with a small GPL-licensed DRM module. The `dxgdrm` module exposes a render node and PRIME buffer allocation. GPU submission goes through the D3D12 userspace runtime and Microsoft `dxgkrnl` over GPU-P.

The Arrow Lake video changes include hardware codec fixes, P010 downscaling using the actual source and destination dimensions, and GPU subtitle blending for supported NV12 surfaces. The Wayland helpers let Chromium import supported VA-API decode surfaces into Mesa GL. This avoids a CPU readback and re-upload on the tested display path. Chromium's tested headless session uses Weston.

Start with the [build and setup guide](BUILD.zh-CN.md) and the [test coverage and limitations](VALIDATION.zh-CN.md). [NOTICE.md](../NOTICE.md) lists the upstream commit and the component licenses. This is a source release. The Microsoft and Intel runtime files are supplied by the hardware and virtualization environment. Application-specific OpenCL programs can be generated locally using the included tools and appropriate source code.
