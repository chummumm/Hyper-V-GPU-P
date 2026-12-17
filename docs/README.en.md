# Mesa Hyper-V GPU-P

GPU-P support for Linux guests on Hyper-V, tested primarily with Debian 13 x86-64 and the Intel Arrow Lake iGPU (PCI ID `8086:7D67`).

The [native build](IRIS.zh-CN.md) pins Mesa 26.3.2. One `gpup.ko` provides the render node. One `gpup.so` contains Iris, ANV, VA-API and a limited OpenCL media ICD. Run `scripts/build-gpup.sh NEW_OUTPUT` with the [native prerequisites](NATIVE.zh-CN.md). The graphics and video code consume the same Mesa source tree. The musl service uses compatible runtime libraries and a hard link to the system driver. No D3D12, DXCore, Intel WSL compute helper or application binary changes are required for this path.

The experimental Vulkan backend has rendered a textured cube to Wayland windows using the standard loader. It exposes a single render queue and has no conformance certification. Chromium uses GL compositing. The [opt-in Wayland tests](IRIS.zh-CN.md#chromium) exercised a non-fallback WebGPU Core adapter with the GPU sandbox enabled. Compute, rendering, canvas readback and hardware WebCodecs encoding of H.264, VP9 and AV1 passed. On both guests, unmodified Chrome for Testing 161 Beta also passed the [Headless GBM checks](IRIS.zh-CN.md#不启动显示服务器的-chromium) for hardware decode of H.264, HEVC, VP9 and AV1, hardware encode of H.264, VP9 and AV1, and compatibility WebGPU. WebGPU Core still required Wayland with GL compositing. The pure headless video results did not extend to the tested Chromium 156 and Chrome for Testing 159 builds.

For a dedicated guest with the native stack installed, see the [system Vulkan manifest](IRIS.zh-CN.md#系统-vulkan-清单). Referencing the installed library by its SONAME let Chromium's diagnostics enumerate the GPU without reopening a different path to the same file. Check the resolved file and update the versioned name when upgrading Mesa.

The [FFmpeg helper](../scripts/gpup-video) supports hardware H.264, HEVC, VP9 and AV1 encoding. Use the [round-trip test](../tests/gpup/media-roundtrip.sh) to verify hardware decoding against software output. See [tested profiles and limits](VALIDATION.zh-CN.md#编解码与应用边界) for HEVC Main 10, VP9, HDR and WebCodecs restrictions.

## Legacy D3D12 path

The default build combines Mesa's Dozen (Vulkan) and Gallium D3D12 (OpenGL/VA-API) with a small GPL-licensed DRM module. The `dxgdrm` module exposes a render node and PRIME buffer allocation. GPU submission goes through the D3D12 userspace runtime and Microsoft `dxgkrnl` over GPU-P.

The `unified` target links the Vulkan ICD, OpenGL driver and VA-API entry point into one Mesa library. The loader and API dispatch libraries retain their standard interfaces. On Linux, dynamic thread-local storage and lazy X11 imports let the tested glibc applications and musl-based media process load the same Mesa file. The media process still needs ABI-compatible dependencies. The optional `video` target builds a smaller VA-only library. Run `tests/unified.py` with both initialization orders to check that all three APIs use one mapped backend.

The optional [dxgkrnl patch set](DXG.zh-CN.md) targets a pinned WSL2 kernel source tree and Debian 6.12 headers. It routes null-adapter feature queries over the global VMBus channel and keeps expected DXCore probe failures at debug level without changing their return codes. The transport and DRM provider remain separate modules.

The Arrow Lake video changes include hardware codec fixes, P010 downscaling using the actual source and destination dimensions, and GPU subtitle blending for supported NV12 surfaces. The Wayland helpers let Chromium import supported VA-API decode surfaces into Mesa GL. This avoids a CPU readback and re-upload on the tested display path. Hardware video playback was verified in offscreen Weston via `gpup-wayland`. Plain Chromium `--headless` used software decoders or failed to play the HEVC sample.

The [plane upload test](../tests/va-planes.c) alternates VA image uploads with contiguous mappings on the same NV12 or P010 surface. It checks both planes after each write, including at widths that require row padding. See the [build and run instructions](BUILD.zh-CN.md#检查-nv12-和-p010-平面上传).

The [WebCodecs check](../tests/webcodecs.html) decodes hardware-requested H.264 and AV1 output and checks the colors of a moving pattern. Canvas input uses a staging upload. The GBM backend rejects linear NV12 scanout because the EGL path cannot write the two planes.

Start with the [build and setup guide](BUILD.zh-CN.md) and the [test coverage and limitations](VALIDATION.zh-CN.md). [NOTICE.md](../NOTICE.md) lists the upstream commit and the component licenses. This is a source release. The Microsoft and Intel runtime files are supplied by the hardware and virtualization environment. Application-specific OpenCL programs can be generated locally using the included tools and appropriate source code.
