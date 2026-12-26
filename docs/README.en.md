# Hyper-V Accel-P

The development branch uses one guest module, `accelp.ko` 0.7.0, for an Intel GPU partition and an optional NPU partition. The tested combination is an Arrow Lake-S iGPU (`8086:7D67`) and Intel AI Boost (`8086:AD1D`) on Debian 13 amd64. NPU access requires a trusted privileged client, Intel Level Zero and OpenVINO. The [shared I/O test](../tests/npu/shared_io.py) reuses the request’s mapped buffers. It checks application-side sharing only. See the [NPU guide](NPU.zh-CN.md).

The new tools use the `accelp-` prefix. Upgrade the guest module and libraries together. The DRM name and VA driver name are now `accelp`. Run `accelpctl status` to list nodes and counters. For the GPU-only v0.12.0 package, follow the [versioned instructions](https://github.com/chummumm/Hyper-V-Accel-P/blob/v0.12.0/docs/README.en.md).

Release `v0.12.0` pairs DKMS 0.6.0 with one unified library. It automatically selects among 106 PCI IDs from Xe-LP (including Alder Lake-N) through Xe3P. Run `accelp-probe --list` for the offline catalog or `accelp-probe --report /dev/dri/renderD128` for detected routes. Other PCI IDs have only been tested offline. [VVC Main 10](VVC.zh-CN.md) decode targets 29 Lunar Lake, Panther Lake and Nova Lake IDs, subject to an available decode engine and a VA-API capable VVC client. Wildcat Lake, Arrow Lake and Alder Lake-N do not expose VVC. No VVC encoder is advertised.

The package bundles LLVM 21 and a Rusticl build with pinned Mesa libclc builtins. The media OpenCL path continues to use the bundled Intel compiler. See the [build instructions](PRODUCTION.zh-CN.md#构建与打包) for source revisions and prerequisites.

[Download](https://github.com/chummumm/Hyper-V-Accel-P/releases/latest) · [Installation and kernel source](NATIVE.zh-CN.md) · [Mesa build and application setup](IRIS.zh-CN.md) · [Validation matrix](VALIDATION.zh-CN.md)

- `accelp.ko` provides DRM render and accel nodes and handles Hyper-V transport, memory and synchronization.
- `accelp.so` combines Iris OpenGL, ANV Vulkan, GBM, VA-API and an experimental OpenCL implementation. Driver aliases are hard links. Preserve them when copying the package.
- The same Debian package installs Rusticl and its private LLVM runtime, the Intel media compiler, musl service libraries and all project launchers. APT supplies standard dependencies, including FFmpeg, Weston and monitoring tools.

Build the development package using the [packaging guide](PRODUCTION.zh-CN.md#构建与打包). Verify kernel headers and module signing before switching. Wait until all devices are idle and unload the previous driver before loading `accelp`. The new package `hyperv-accelp` replaces `hyperv-gpup`, registers DKMS project `accelp` and installs under `/opt/accelp`. Review the simulated APT transaction before migration. Intel NPU user space is installed separately.

Use `accelp-run` for the graphics and media environment or `accelp-rusticl` for general OpenCL workloads. Run `accelp-video info` to check video support. For an offscreen Wayland session use `accelp-wayland chromium` as an ordinary user with access to the render node. The package registers the Vulkan manifest and VA driver name. On the dedicated guest, `/etc/ld.so.conf.d/00-accelp.conf` prioritizes the matching graphics libraries in `/opt/accelp/lib` without replacing distro files. It leaves service settings and browser files untouched.

[Monitoring](MONITORING.zh-CN.md) uses the stock htop 3.4.1 GPU columns and the procps top inspect menu. Per-client engine times come from WDDM process-node statistics on fdinfo reads. They may sum to more than 100% when engines overlap. The separate gpup-top command has been retired.

GPU queues can wait for the exact producer fence of a private resident surface. Each processing context can have two jobs in flight. Old modules without the required capabilities fail initialization. On a rejected GPU wait with a healthy device, the driver uses CPU synchronization. Reading results, reusing storage and handling external images can still block.

One VA display can share a WDDM device and resident picture bindings across decode, video processing and encode. Contexts still have independent timelines. AVC and HEVC queue up to four decode jobs and two fixed-QP encode jobs. Rate feedback, HEVC 64-row padding, VP9 and AV1 retain a single pending job per encoder. External handoffs, dependent reads, memory reuse and shutdown retain synchronization. Repeated uploads of identical subtitle pixels on one surface preserve the texture cache. A seek still needs the required reference pictures. Fixed QP can produce large packets.

Use `GPUP_TRACE_PIPELINE=1` to count GPU waits and outstanding jobs. The `cpu` field counts blocking input handoffs only. These counters do not measure engine utilization. Use `GPUP_CPU_WAIT=1` to disable GPU waits, `GPUP_VPP_DEPTH=1` to limit processing to a single job, or `GPUP_SERIAL_VIDEO=1` for a synchronous control. Unset them after testing. See [comparisons](VALIDATION.zh-CN.md#gpu-wait) and the [hardware regression script](../tests/gpup/verify-pipeline.sh).

The driver combines crop, rotation, mirroring, scaling, NV12/P010 conversion, supported color transforms and an optional full-frame BGRA overlay within one VA processing picture. Each output plane is drawn once. Applications that submit separate pictures still incur separate submissions. A completed output can be read directly by the same context. Other contexts import the shared surface via PRIME. For HDR10 or HLG to SDR, request limited-range BT.709 output from explicitly tagged limited-range BT.2020 PQ or HLG P010. The driver also supports SDR bitmap overlays on HLG video.

These commands use Debian's full FFmpeg package. Both use FFmpeg and ffprobe from `/usr/bin` or `GPUP_SDR_TOOLS`. The output is H.264 with the first audio stream copied. Omit the width to retain the source dimensions.

```bash
accelp-video sdr input-hlg.mkv output-sdr.mkv 1920
accelp-video dolby-sdr input-dv.mkv output-dv-sdr.mkv 1920
```

The second command uses Vulkan and libplacebo for single-layer Dolby Vision. It checks for parsed RPU metadata in the first 12 video packets. Profile 8.1 was tested. Profiles 5 and 8.4 remain unverified. Enhancement layers are unsupported. A final compute pass writes to a VA encoder surface on the GPU. The tested Plex Transcoder can process the compatible HDR10 base layer but lacks the libplacebo filter.

The media OpenCL implementation uses the bundled Intel ocloc and IGC. `accelp-run` sets `GPUP_OCLOC` and `GPUP_OCLOC_LIBDIR`. The optional `GPUP_CL_CACHE_DIR` must be a private directory owned by the application user with mode 0700. See [setup and limits](NATIVE.zh-CN.md#opencl-与视频帧共享). Only use this ICD with trusted programs. It supports a subset of buffer operations and VA image sharing.

Hardware encode and decode cover selected H.264, HEVC, VP9 and AV1 profiles. On the test iGPU Vulkan reports 1.4 with DKMS 0.6.0, the page-list transport and sufficient memory quotas. Each Vulkan device gets an independent DRM client on the same authorized render node, including when multiple WebGPU devices share a browser process. The legacy EXT path and the KHR and core interfaces support LOW where the WDDM context priority can be set and read back. MSAA images can use Tile64. Two logical families share a render engine. The 183 selected CTS cases passed. Full conformance has not been certified. WebGPU Core was tested on Wayland. Pure headless browser support varies by build. The package excludes proprietary host drivers and application files.

See [LICENSE](../LICENSE) and [NOTICE](../NOTICE.md).
