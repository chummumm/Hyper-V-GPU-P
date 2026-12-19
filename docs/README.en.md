# Hyper-V GPU-P

This experimental Linux guest driver uses one Intel GPU partition per Hyper-V guest. The hardware baseline for v0.9.0 was an Arrow Lake-S iGPU (`8086:7D67`) on Windows 11 with Debian 13 amd64 guests.

The `0.10.0~xe1` source candidate pairs DKMS 0.5.0 with one unified library. It automatically selects among 106 PCI IDs from Xe-LP (including Alder Lake-N) through Xe3P. Run `gpup-probe --list` for the offline catalog or `gpup-probe --report /dev/dri/renderD128` for detected routes. The new paths have only been tested offline. [VVC Main 10](VVC.zh-CN.md) decode targets 29 Lunar Lake, Panther Lake and Nova Lake IDs, subject to an available decode engine and a VA-API capable VVC client. Wildcat Lake, Arrow Lake and Alder Lake-N do not expose VVC. No VVC encoder is advertised.

[Download](https://github.com/chummumm/Hyper-V-GPU-P/releases/latest) · [Installation and kernel source](NATIVE.zh-CN.md) · [Mesa build and application setup](IRIS.zh-CN.md) · [Validation matrix](VALIDATION.zh-CN.md)

- `gpup.ko` provides the DRM render node and handles Hyper-V transport, memory and synchronization.
- `gpup.so` combines Iris OpenGL, ANV Vulkan, GBM, VA-API and an experimental OpenCL implementation. Driver aliases are hard links. Preserve them when copying the package.
- Confirm the exact kernel release and signature policy before loading a module. The archive includes unsigned modules and matching kernel source. Use DKMS with the guest’s own signing setup for Secure Boot.
- Install the matching library tree under `/opt/gpup/lib`. Run `gpup-video info` with render-node access. The helper uses FFmpeg and vainfo from the guest. For an offscreen Wayland session, install Weston and run `gpup-wayland chromium` as an ordinary user.

Install the Debian package with matching kernel headers. Use `gpup-run` for per-process selection or `gpup-rusticl` with the optional Rusticl package. The optional compiler package supplies the media ICD. Only a subset of VA sharing is implemented. See the [deployment guide](PRODUCTION.zh-CN.md) and [ABI](UAPI.zh-CN.md).

[Monitoring](MONITORING.zh-CN.md) uses the stock htop 3.4.1 GPU columns and the procps top inspect menu. Per-client engine times come from WDDM process-node statistics on fdinfo reads. They may sum to more than 100% when engines overlap. The separate gpup-top command has been retired.

When installing the v0.9.0 release for `8086:7D67`, use DKMS 0.4.0. For all versions replace `gpup.so` and all its hard links together, including the optional Plex alias. Stage files and rename them into place. Existing processes keep their old mappings. Wait for the module to become idle before reloading it. Verify the loaded version in `/sys/module/gpup/version`. See the [backend guide in Chinese](BACKENDS.zh-CN.md).

GPU queues can wait for the exact producer fence of a private resident surface. Each processing context can have two jobs in flight. Old modules without the required capabilities fail initialization. On a rejected GPU wait with a healthy device, the driver uses CPU synchronization. Reading results, reusing storage and handling external images can still block.

One VA display can share a WDDM device and resident picture bindings across decode, video processing and encode. Contexts still have independent timelines. AVC and HEVC queue up to four decode jobs and two fixed-QP encode jobs. Rate feedback, HEVC 64-row padding, VP9 and AV1 retain a single pending job per encoder. External handoffs, dependent reads, memory reuse and shutdown retain synchronization. Repeated uploads of identical subtitle pixels on one surface preserve the texture cache. A seek still needs the required reference pictures. Fixed QP can produce large packets.

Use `GPUP_TRACE_PIPELINE=1` to count GPU waits and outstanding jobs. The `cpu` field counts blocking input handoffs only. These counters do not measure engine utilization. Use `GPUP_CPU_WAIT=1` to disable GPU waits, `GPUP_VPP_DEPTH=1` to limit processing to a single job, or `GPUP_SERIAL_VIDEO=1` for a synchronous control. Unset them after testing. See [comparisons](VALIDATION.zh-CN.md#gpu-wait) and the [hardware regression script](../tests/gpup/verify-pipeline.sh).

The driver combines crop, rotation, mirroring, scaling, NV12/P010 conversion, supported color transforms and an optional full-frame BGRA overlay within one VA processing picture. Each output plane is drawn once. Applications that submit separate pictures still incur separate submissions. A completed output can be read directly by the same context. Other contexts import the shared surface via PRIME. For HDR10 or HLG to SDR, request limited-range BT.709 output from explicitly tagged limited-range BT.2020 PQ or HLG P010. The driver also supports SDR bitmap overlays on HLG video.

Install Debian 13's full FFmpeg package for the following commands. Both use FFmpeg and ffprobe from `/usr/bin` or `GPUP_SDR_TOOLS`. The output is H.264 with the first audio stream copied. Omit the width to retain the source dimensions.

```bash
gpup-video sdr input-hlg.mkv output-sdr.mkv 1920
gpup-video dolby-sdr input-dv.mkv output-dv-sdr.mkv 1920
```

The second command uses Vulkan and libplacebo for single-layer Dolby Vision. It checks for parsed RPU metadata in the first 12 video packets. Profile 8.1 was tested. Profiles 5 and 8.4 remain unverified. Enhancement layers are unsupported. A final compute pass writes to a VA encoder surface on the GPU. The tested Plex Transcoder can process the compatible HDR10 base layer but lacks the libplacebo filter.

When upgrading from releases before v0.6.0, also check the launcher scripts and `gpup_icd.json`. If using a system ICD manifest, preserve the library name and set `api_version` to 1.2.0.

Version v0.1.1 and later use Intel ocloc and IGC for OpenCL C 1.2 programs, including HDR tone mapping. Set `GPUP_OCLOC` to the absolute executable path and `GPUP_OCLOC_LIBDIR` to the compiler library directories. The optional `GPUP_CL_CACHE_DIR` must be a private directory owned by the application user with mode 0700. See [setup and limits](NATIVE.zh-CN.md#opencl-与视频帧共享). Only use this ICD with trusted programs. It supports a subset of buffer operations and VA image sharing.

Hardware encode and decode cover selected H.264, HEVC, VP9 and AV1 profiles. Vulkan reports 1.3, with two logical queues on one render engine and no conformance claim. WebGPU Core was tested on Wayland. Pure headless browser support varies by build. The package excludes proprietary host drivers and application files.

See [LICENSE](../LICENSE) and [NOTICE](../NOTICE.md).
