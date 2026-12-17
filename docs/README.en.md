# Hyper-V GPU-P

This experimental Linux guest driver targets a Hyper-V GPU partition on an Intel Arrow Lake-S iGPU (`8086:7D67`). Testing used a Windows 11 host and Debian 13 amd64 guests.

[Download](https://github.com/chummumm/Hyper-V-GPU-P/releases/latest) · [Installation and kernel source](NATIVE.zh-CN.md) · [Mesa build and application setup](IRIS.zh-CN.md) · [Validation matrix](VALIDATION.zh-CN.md)

- `gpup.ko` provides the DRM render node and handles Hyper-V transport, memory and synchronization.
- `gpup.so` combines Iris OpenGL, ANV Vulkan, GBM, VA-API and an experimental OpenCL implementation. Driver aliases are hard links. Preserve them when copying the package.
- Confirm the exact kernel release and signature policy before loading a module. The archive includes unsigned modules and matching kernel source. Use DKMS with the guest’s own signing setup for Secure Boot.
- Install the matching library tree under `/opt/gpup/lib`. Run `gpup-video info` with render-node access. The helper uses FFmpeg and vainfo from the guest. For an offscreen Wayland session, install Weston and run `gpup-wayland chromium` as an ordinary user.

Source builds after v0.1.0 use Intel ocloc and IGC for OpenCL C 1.2 programs, including HDR tone mapping. Set `GPUP_OCLOC` to the absolute executable path and `GPUP_OCLOC_LIBDIR` to the compiler library directories. The optional `GPUP_CL_CACHE_DIR` must be a private directory owned by the application user with mode 0700. See [setup and limits](NATIVE.zh-CN.md#opencl-与视频帧共享). Only use this ICD with trusted programs. It supports a subset of buffer operations and VA image sharing.

Hardware encode and decode cover selected H.264, HEVC, VP9 and AV1 profiles. Vulkan targets 1.1, with a single render queue and no conformance claim. WebGPU Core was tested on Wayland. Pure headless browser support varies by build. The package excludes proprietary host drivers and application files.

See [LICENSE](../LICENSE) and [NOTICE](../NOTICE.md).
