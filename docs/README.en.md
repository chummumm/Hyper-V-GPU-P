# Hyper-V GPU-P

This experimental Linux guest driver targets a Hyper-V GPU partition on an Intel Arrow Lake-S iGPU (`8086:7D67`). Testing used a Windows 11 host and Debian 13 amd64 guests.

[Download](https://github.com/chummumm/Hyper-V-GPU-P/releases/latest) · [Installation and kernel source](NATIVE.zh-CN.md) · [Mesa build and application setup](IRIS.zh-CN.md) · [Validation matrix](VALIDATION.zh-CN.md)

- `gpup.ko` provides the DRM render node and handles Hyper-V transport, memory and synchronization.
- `gpup.so` combines Iris OpenGL, ANV Vulkan, GBM, VA-API and an experimental OpenCL implementation. Driver aliases are hard links. Preserve them when copying the package.
- Confirm the exact kernel release and signature policy before loading a module. The archive includes unsigned modules and matching kernel source. Use DKMS with the guest’s own signing setup for Secure Boot.
- Install the matching library tree under `/opt/gpup/lib`. Run `gpup-video info` with render-node access. The helper uses FFmpeg and vainfo from the guest. For an offscreen Wayland session, install Weston and run `gpup-wayland chromium` as an ordinary user.

Version v0.6.0 supports the single-adapter Intel `8086:7D67` configuration. When upgrading from v0.5.0, replace `gpup.so` and its hard links together, including the Plex alias if present. Keep the module, helpers and ICD manifests. See the [backend guide in Chinese](BACKENDS.zh-CN.md).

One VA display can share a WDDM device and resident picture bindings across decode, video processing and encode. Contexts still have independent timelines. AVC and HEVC queue up to four decode jobs and two fixed-QP encode jobs. Rate feedback, HEVC 64-row padding, VP9 and AV1 retain a single pending job per encoder. External handoffs, dependent reads, memory reuse and shutdown retain synchronization. Repeated uploads of identical subtitle pixels on one surface preserve the texture cache. A seek still needs the required reference pictures. Fixed QP can produce large packets.

Use `GPUP_TRACE_PIPELINE=1` for counts of outstanding fences sampled at submission. These counters cannot measure engine utilization. Set `GPUP_SERIAL_VIDEO=1` for a synchronous control, then unset it. See [comparisons](VALIDATION.zh-CN.md#v060-多帧队列与显存复用) and the [hardware regression script](../tests/gpup/verify-pipeline.sh).

The driver combines crop, rotation, mirroring, scaling, NV12/P010 conversion, supported color transforms and an optional full-frame BGRA overlay within one VA processing picture. Each output plane is drawn once. Applications that submit separate pictures still incur separate submissions. A completed output can be read directly by the same context. Other contexts import the shared surface via PRIME. For HDR10 or HLG to SDR, request limited-range BT.709 output from explicitly tagged limited-range BT.2020 PQ or HLG P010. The driver also supports SDR bitmap overlays on HLG video.

Install Debian 13's full FFmpeg package for the following commands. Both use FFmpeg and ffprobe from `/usr/bin` or `GPUP_SDR_TOOLS`. The output is H.264 with the first audio stream copied. Omit the width to retain the source dimensions.

```bash
gpup-video sdr input-hlg.mkv output-sdr.mkv 1920
gpup-video dolby-sdr input-dv.mkv output-dv-sdr.mkv 1920
```

The second command uses Vulkan and libplacebo for single-layer Dolby Vision. It checks for parsed RPU metadata in the first 12 video packets. Profile 8.1 was tested. Profiles 5 and 8.4 remain unverified. Enhancement layers are unsupported. A final compute pass writes to a VA encoder surface on the GPU. The tested Plex Transcoder can process the compatible HDR10 base layer but lacks the libplacebo filter.

Upgrades from v0.1.1 or v0.2.0 keep DKMS 0.1.0 and Mesa 26.3.2. Update gpup-video and gpup_icd.json. If using a system ICD manifest, preserve the library name and set api_version to 1.2.0. Replace all hard-linked driver aliases together, including the optional service alias. Avoid writing into a mapped library. New processes pick up the replacement.

Version v0.1.1 and later use Intel ocloc and IGC for OpenCL C 1.2 programs, including HDR tone mapping. Set `GPUP_OCLOC` to the absolute executable path and `GPUP_OCLOC_LIBDIR` to the compiler library directories. The optional `GPUP_CL_CACHE_DIR` must be a private directory owned by the application user with mode 0700. See [setup and limits](NATIVE.zh-CN.md#opencl-与视频帧共享). Only use this ICD with trusted programs. It supports a subset of buffer operations and VA image sharing.

Hardware encode and decode cover selected H.264, HEVC, VP9 and AV1 profiles. Vulkan targets 1.2, with a single render queue and no conformance claim. WebGPU Core was tested on Wayland. Pure headless browser support varies by build. The package excludes proprietary host drivers and application files.

See [LICENSE](../LICENSE) and [NOTICE](../NOTICE.md).
