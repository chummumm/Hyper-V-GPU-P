# 统一原生驱动与 Mesa 26.3.2

历史实机结果来自 Debian 13 x86-64、Intel Arrow Lake-S `8086:7D67` 和本项目的 [gpup.ko](NATIVE.zh-CN.md)。源码候选版使用[分代设备表](BACKENDS.zh-CN.md)，下文实测结果不能外推到新设备。本次选择 [Mesa 26.3.2 稳定版](https://docs.mesa3d.org/relnotes/26.3.2.html)。固定的是这次构建的上游源码。升级时应一起更新补丁和加载库并复测。系统的 Mesa 软件包可以继续由发行版管理。

Iris 为 GPU-P 着色器指令在分配末尾保留额外的零页，并按映射粒度向上取整。上传器看到的可用长度保持不变。此修改针对着色器末尾的预取，不改变纹理或视频帧的有效尺寸。

## FFmpeg 与播放测试

Debian 13 的 FFmpeg 7.1.6 可以直接使用原生 VA 驱动。也可以在空目录中用 [精简构建脚本](../scripts/build-gpup-ffmpeg.sh) 指定解开的 FFmpeg 7.1.6 源码目录。需要 GCC 14、make、pkg-config 和 libva 开发文件。把生成的 ffmpeg 与 vainfo 放在 `/opt/gpup/video`，或通过 `GPUP_TOOLS` 指定目录。脚本仅构建工具，不自动安装。精简版只提供常规编解码功能。[两种 SDR 转换命令](NATIVE.zh-CN.md#gpu-缩放和-hdr10-转-sdr)使用完整的 FFmpeg 和 ffprobe。

在磁盘上的测试目录中执行 [回读测试](../tests/gpup/media-roundtrip.sh)，传入至少 24 帧的 1280×720 AVC 文件。可用 `FFMPEG` 指定硬件测试程序，用 `REF` 指定有相应软件解码器的 FFmpeg。两者默认使用系统 ffmpeg。程序会比较回读字节和预期长度。

```bash
gpup-video transcode vp9 input.mp4 output.mkv
gpup-video transcode hevc input10.mkv output10.mp4
gpup-video decode10 output10.mp4 frame-data.p010
```

## 一个文件如何提供多种 API

| 应用接口 | 入口与实现 |
| --- | --- |
| OpenGL、OpenGL ES | EGL 或 GLX 加载 Gallium，Iris 编译着色器并提交绘制 |
| Vulkan | Vulkan Loader 按 ICD 清单加载同一文件，ANV 编译 SPIR-V 并实现图形管线和交换链 |
| VA-API | libva 按驱动名加载同一文件，支持视频解码、处理和编码 |
| OpenCL | 可选的 OpenCL C 编译、缓冲区计算和 VA 表面共享，详情见[媒体共享](NATIVE.zh-CN.md#opencl-与视频帧共享) |

`gpup.so`、`gpup_drv_video.so`、`gpup_gbm.so`、`libgallium-26.3.2.so` 是同一个文件的硬链接。它们在同一文件系统中共享一个 inode。系统和媒体服务可以使用不同的加载库。各进程仍分别创建 GPU 上下文。合并不会自动把进程间传输变成零拷贝。

Iris 和 ANV 用同一个 WDDM 后端把 GEM 对象绑定到指定的 GPU 虚拟地址，提交到 GPU-P，等待宿主完成后再更新 DRM 同步对象。内核保留一个渲染节点和 `cardN`。

- 当前 ANV 在目标核显上报告 Vulkan 1.3，提供同一渲染引擎上的两条逻辑队列，使用独立上下文。仅验证了[部分 CTS 用例](../tests/gpup/cts.txt)。具体条件见 [Mesa 补丁](../mesa/iris/mesa-26.3.2.patch)。GPU-P 没有 ANV 需要的稀疏空页映射。驱动给命令缓冲区额外分配已映射的预取空间，向应用报告的可写长度保持不变。稀疏绑定、导入用户指针和性能查询不受支持。单次分配上限 256 MiB。
- 在 Wayland 下，Vulkan WSI 将线性 DMA-BUF 交给合成器。交换链可能包含 GPU 内部的复制。提交后同步等待限制了并行度。未验证 Vulkan 一致性、任意游戏、X11 呈现或完整桌面。
- 接口没有提供 i915 的 HWCONFIG 表。源码为 `7D67` 和 `46D1` 指定拓扑，其他型号保留 Mesa 平台默认值。125 及以上目标使用 192 KiB URB 预算，只有 `7D67` 有历史实测结果。768 KiB 离线占位值曾引发浏览器绘制超时。关闭 CCS 压缩和辅助页表。
- Iris 停用后台预编译、磁盘着色器缓存和线程化上下文。没有编译队列时忽略调整线程数的请求。文件描述符比较使用 Mesa 的 KCMP_FILE 路径，避免 Chromium 沙箱不接受的 F_DUPFD_QUERY。无需修改浏览器或关闭沙箱。

## 构建

先按[原生环境要求](NATIVE.zh-CN.md#构建)准备 IGT 2.0、IGC 的 iga64、ocloc、D3DKMT、libva 2.22 和 libdrm 头文件。另需 libdrm 2.4.124 源码、GCC 14 或兼容工具链、GNU binutils、chrpath、Meson、Ninja、patch、Python 3、Mesa 的 X11、Wayland、GLVND、LLVM、Clang、libclc 和 SPIR-V 构建依赖。以下命令在仓库根目录运行。使用没有空格的新输出目录。

```bash
# 从 https://archive.mesa3d.org/ 下载 mesa-26.3.2.tar.xz 后核对
echo 'a517285df253e605b5f5cb3ed600c2b2d44540e32ce46aa118d244bec89b103d  mesa-26.3.2.tar.xz' | sha256sum -c -
tar -xf mesa-26.3.2.tar.xz
export MESA="$PWD/mesa-26.3.2" DRM_SRC=/path/to/libdrm-2.4.124
export IGT=/path/to/igt-gpu-tools-2.0 DXG=/path/to/WSL2-Linux-Kernel/include/uapi/misc
export IGA64=/path/to/iga64 OCLOC=/path/to/ocloc
scripts/build-gpup.sh "$PWD/gpup-build"
```

统一入口用同一棵 Mesa 树生成媒体表和图形代码。只链接一次 GPU 驱动。设备报告工具在 `gpup-build/bin/gpup-probe`，驱动输出在 `gpup-build/lib/`。其中还有匹配的 EGL、GLX、GBM、DRI 和 libdrm 加载库。构建过程不替换系统文件。

## 部署与验证

1. 按[内核说明](NATIVE.zh-CN.md#构建)准备并签名 `gpup.ko`。确认该模块独占目标 GPU-P 设备，应用用户有渲染节点权限。
2. 用保留硬链接的复制方式将 `gpup-build/lib/.` 部署至受管理员控制的新目录 `/opt/gpup/lib/`。GBM 和 DRI 后端按这个前缀编译。部署时确保目录可遍历、库与清单可读，并仅允许管理员写入。更新时先暂存新文件，再原子替换各入口，避免截断正在映射的库。已有进程要在下次启动时才能使用新文件。
3. 使应用和合成器优先加载该目录中的配套库。在独立测试会话中可以按下例选择目录。常驻环境可使用单独的动态加载器配置和 Vulkan ICD 清单。常驻部署参见[系统 Vulkan 清单](#系统-vulkan-清单)。
4. 无桌面的虚拟机可把 [gpup-wayland](../compat/wayland/gpup-wayland) 安装到 PATH，从普通渲染组用户启动。已有 Wayland 桌面可直接运行应用。测试需要 `vulkan-tools`。窗口应小于或等于虚拟桌面。

```bash
export LD_LIBRARY_PATH="/opt/gpup/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LIBVA_DRIVERS_PATH=/opt/gpup/lib
export VK_DRIVER_FILES=/opt/gpup/lib/gpup_icd.json
gpup-wayland tests/gpup/check-stack.sh
gpup-wayland chromium
```

[检查脚本](../tests/gpup/check-stack.sh)验证硬链接、ICD 目标、核显名称、Vulkan 1.3 和 Mesa 版本，再用 vkcube 绘制多个分辨率。可依次传入库目录、ICD 路径和媒体库目录。[gpup-video](../scripts/gpup-video) 优先从 `/opt/gpup/video` 调用带有 VA-API 支持的 `ffmpeg` 和 `vainfo`，目录不存在时使用 `/usr/bin`。也可将 `GPUP_TOOLS` 指向它们所在的目录。

### 系统 Vulkan 清单

独立目录测试保留构建产物中的相对路径 `./gpup.so`。下述做法仅用于常驻的原生 GPU-P 客机。把 `/opt/gpup/lib` 加入受管理员控制的加载器配置并运行 `ldconfig`。先确认 `ldconfig -p` 中的 `libgallium-26.3.2.so` 唯一解析到该目录。若与系统库同名且无法保证解析一致，请保留独立目录方案。

Chromium 的 [Linux GPU 进程](https://github.com/chromium/chromium/blob/main/content/common/gpu_pre_sandbox_hook_linux.cc)限制了可访问的清单名称。测试使用 `/etc/vulkan/icd.d/intel_icd.x86_64.json`，内容如下。不要覆盖已有的 Intel 驱动清单，也不要为同一个驱动注册两份清单。

```json
{
  "file_format_version": "1.0.0",
  "ICD": {
    "library_path": "libgallium-26.3.2.so",
    "api_version": "1.3.0"
  }
}
```

库名取自 `gpup.so` 的 ELF SONAME，必须与本次构建一致。可用 `readelf -d /opt/gpup/lib/gpup.so` 核对。这个名称能让加载器复用 GL 已加载的库。实测在纯无头浏览器打开 `chrome://gpu` 时，写入 `gpup.so` 或其硬链接的绝对路径都曾报权限错误，改用库名后可枚举 Intel Vulkan 后端。该测试保留浏览器沙箱。网页能否获得 WebGPU Core 需要另行验证。

```bash
gpup-wayland tests/gpup/check-stack.sh /opt/gpup/lib /etc/vulkan/icd.d/intel_icd.x86_64.json
```

### Plex

自带转码器通过 `scale_vaapi` 显式请求有限范围 BT.709 时，驱动可将 HLG 或 PQ 转为 SDR。实测版本不含 `libplacebo`，处理 Dolby Vision Profile 8.1 时只使用兼容的 HDR10 基础层。它不会自动调用 `gpup-video`。正式点播的处理路径由服务器与客户端协商决定。

Plex 的 musl 服务与系统 glibc 使用同一个 GPU 驱动。按[媒体环境说明](NATIVE.zh-CN.md#应用如何找到驱动)准备服务专用的 libva 和 libdrm。把 `/opt/gpup/lib/gpup.so` 硬链接到服务库目录的 `gpup_drv_video.so`，仅在服务中优先搜索该目录，并启用 `GPUP_MEDIA_ICD=1`。媒体库文件仍按常规方式提供。没有驱动挂载、转码代理或对 Plex 文件的修改。

当前源码构建的版本使用 [Intel ocloc 编译 OpenCL 转色程序](NATIVE.zh-CN.md#opencl-与视频帧共享)。在服务的 systemd 配置中指定编译器和库路径。缓存需由服务账号独占，临时目录和缓存使用可写磁盘。以下示例假定服务已配置媒体驱动，且编译器按上述说明安装。

```ini
[Service]
CacheDirectory=gpup-ocloc
CacheDirectoryMode=0700
Environment="GPUP_OCLOC=/opt/gpup/compiler/usr/bin/ocloc-26.44.1"
Environment="GPUP_OCLOC_LIBDIR=/opt/gpup/compiler/usr/lib/x86_64-linux-gnu:/opt/gpup/compiler/usr/local/lib"
Environment="GPUP_CL_CACHE_DIR=/var/cache/gpup-ocloc"
```

实测服务还需要能在其加载器中运行的 Expat、libstdc++、libgcc_s、libbsd、libxcb、libXdmcp、libxshmfence 和 Wayland 客户端依赖。装载整个图形驱动时会解析这些依赖，即使本次只做视频处理。测试使用配套的 musl C++ 和 Expat 库、Debian 12 的 libbsd0、libxcb1、libxdmcp6、libxshmfence1，以及 Wayland 1.23.1 的客户端库。后者按 x86-64 的旧转换函数与文件接口编译，使用 `-D_GNU_SOURCE -include /path/to/mesa/iris/c23.h`。服务专用库应留在受控目录，保留原有应用库路径，按各自项目的更新策略维护。

用 `readelf -dW` 检查所有新依赖。实测旧 musl 加载器遇到含 DT_RELR 的库时，列出依赖可以成功，实际初始化仍可能崩溃。请在兼容的工具链上关闭打包相对重定位，并实际执行转码决策和播放测试。服务重启后同时检查初始化、完整硬件链路、画面及重启次数。

### Chromium

Debian 的 Chromium 启动器可以读取 [/etc/chromium.d/zz-intel-gpup](../compat/wayland/zz-gpup-iris)。将该片段安装为管理员所有、权限 0644 的文件即可。它只在原生驱动和 Wayland 会话中自动选择 OpenGL ES 和 WebGPU 兼容模式。显式指定图形后端或无头模式时不会追加这两个选项。

使用 `gpup-wayland chromium` 启动新会话即可。脚本在临时 Weston 配置的 `[core]` 段设置 `repaint-window=16`。在 Weston 14.0.2 的 60 Hz 虚拟输出上，这会让合成器更早准备下一帧，减少连续动画的等待时间。该值以毫秒计，刷新率保持不变。已运行的会话沿用原设置。比较动画流畅度时，应使用相同的启动脚本和显示后端。

#### 用原版 Chromium 试用 WebGPU Core 和视频硬编

以下说明适用于测试过的 Debian Chromium 156 和此版本驱动。启动参数只影响本次启动。保留现有配置，使用独立的浏览器进程。已有 Chromium 实例可能直接接收新窗口，忽略新进程的 GPU 参数。

- 只用硬编时，在 Wayland 会话中给客户端设置 `GBM_BACKENDS_PATH=/opt/gpup/lib` 并启用 `--enable-features=AcceleratedVideoEncoder`。媒体分配器使用同一个驱动文件的 `gpup_gbm.so` 入口。配套 GBM 的默认目录也有 `gbm/gpup_gbm.so` 相对链接，此时可省略搜索路径变量。需要窗口表面的合成器单独选择 `GBM_BACKEND=dri`。脚本只为 Weston 设置它，使用不带面板和锁屏的桌面外壳，避免连续销毁窗口时触发 kiosk-shell 崩溃。
- 同时使用 WebGPU Core 时，先按[系统 Vulkan 清单](#系统-vulkan-清单)完成配置和校验。
- 下面的命令假设已经安装以上驱动、配套加载库和 Intel ICD 清单。使用普通用户启动。无需改浏览器文件或关闭沙箱。

```bash
gpup-wayland env GBM_BACKENDS_PATH=/opt/gpup/lib \
  VK_DRIVER_FILES=/etc/vulkan/icd.d/intel_icd.x86_64.json \
  chromium --use-webgpu-adapter=vulkan \
  --enable-features=ForceEnableWebGpuInterop,AcceleratedVideoEncoder
```

合成仍走 GL。WebGPU 通过 Vulkan 调用 ANV，复用 Iris 持有的渲染设备描述符。两个后端分开分配 GPU 虚拟地址。ANV 在此构建中不启动磁盘缓存工作线程。不要再强制启用 Vulkan 合成，早期对照出现过 GPU 进程退出。

在 localhost 打开[图形页](../tests/gpup/iris.html)，检查 `core`、`webgpu`、`webgpuDraw`、非回退 Intel 适配器和 `canvasPixel=[0,255,0,255]`。再打开 [WebCodecs 页](../tests/webcodecs.html)，用 Chromium 的媒体事件确认 `VaapiVideoEncodeAccelerator`。还应检查每帧颜色和标记，单看浏览器显示的加速开关不足以判断编码是否成功。

- WebGPU Core 计算、离屏绘图和画布像素回读通过。未做完整一致性测试。测试配置中 Wayland 会记录 Vulkan 窗口实现不兼容的提示，GL 合成和上述 WebGPU 检查仍通过。
- H.264 High 与 AV1 Main 8 位在 720p、1080p 均通过 64 帧测试，720p 另测 145 帧。独立软件解码的 546 帧颜色和移动标记均正确。H.264 支持帧级码率反馈和可选填充，最长 120 帧自动刷新。AV1 的单 tile 合并帧头路径使用整帧量化值，不保留逐区域质量差异。线性 NV12 的 DMA-BUF 可以直接供编码器读取。画布转 NV12 仍可能产生转换或复制。
#### VP9 硬件编码

原生 VA 驱动通过 Xe-LPM+ VDEnc 和 HCP 生成 VP9 Profile 0 码流。它与 HEVC 共用输入导入、重建图像和缩小参考图的布局，以及命令提交和等待逻辑。上层应用直接使用标准 VA 接口，无需改浏览器文件。WebCodecs 画布仍需要上传，已导入的兼容 NV12 表面可直接作为编码输入。

- 仅支持 8 位 NV12、单 tile、向前预测和一个历史参考帧。驱动生成帧头，固定概率表，关闭跨帧概率更新和环路滤波。只有前一帧刷新过的参考槽可作为 LAST。多层编码、独立的第二参考帧、分段、无损模式及 10 位 VP9 编码不在支持范围。Profile 2 仍只解码。
- VA 编码入口为 `VAEntrypointEncSliceLP`。支持 CQP 和按帧反馈的 CBR。CBR 会调节量化值，不向 VP9 帧追加填充数据，低复杂度场景可能低于目标码率。Chromium 的[低功耗入口筛选](https://chromium.googlesource.com/chromium/src/+/main/media/gpu/vaapi/vaapi_wrapper.cc)检查 CBR，[VP9 编码调用](https://chromium.googlesource.com/chromium/src/+/main/media/gpu/vaapi/vaapi_video_encode_accelerator.cc)使用 CQP，由浏览器选择量化值。
- 驱动范围 256×128 至 1920×1088，宽为 16 的倍数，高为 8 的倍数。两端尺寸各经 libva 直接编码并独立解码 16 帧。Chromium 156 测过 640×360、1280×720 和 1920×1080。256×128 的 WebCodecs 探测返回不支持。
- [WebCodecs 页](../tests/webcodecs.html)中 VP9 硬编接硬解 64 帧，另一路硬编接软件解码 180 帧，逐帧检查颜色和标记。配合媒体事件和驱动完成计数判断硬件调用。此次单客机验证中后一路只有 1 个关键帧，另外 179 帧为预测帧。

测试构建另需 FFmpeg 7 的 libavformat、libavcodec 和 libavutil 开发文件，以及 libva、libva-drm 和 GBM 库。执行 `tests/gpup/build-tests.sh "$PWD/gpup-build/objects"` 构建测试后，`vp9-pack` 只离线检查命令边界、概率表输入、前帧运动信息开关和码率反馈。下面的 [vp9-encode](../tests/gpup/vp9-encode.c) 需要实机，输入为可回绕的 640×384 NV12 文件，参数为目标 bit/s，0 表示固定量化。请在空的测试目录运行，避免覆盖同名输出。

```bash
ffmpeg -v error -f lavfi -i testsrc2=size=640x384:rate=30 -frames:v 12 -pix_fmt nv12 -f rawvideo input.nv12
for rate in 0 800000 2000000; do
  LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH=/opt/gpup/lib \
    ./vp9-encode "$rate" <input.nv12 >"vp9-$rate.ivf"
  ffmpeg -v error -xerror -i "vp9-$rate.ivf" -f null -
done
```

#### 不启动显示服务器的 Chromium

纯无头运行时，浏览器需要编入 Headless GBM，并且实际打开客机的 DRM 渲染节点。驱动负责处理浏览器传进来的图像。两个条件都要满足。

| 实测浏览器 | 纯无头视频结果 |
| --- | --- |
| Debian Chromium 156 和 Chrome for Testing 159.0.8154.107 | H.264、VP9、AV1 使用软件解码，HEVC 样片未播出 |
| Chrome for Testing 161.0.8219.4 Beta | H.264、HEVC、VP9、AV1 硬解，H.264、VP9、AV1 硬编 |
| Chromium 162.0.8222.0 快照 | VP9、AV1 硬解和硬编。该构建未提供本次 MP4 样片所需的编解码支持 |

以下示例对应上表中的 161 测试版。假定已安装本项目同一份驱动的 GL、GBM、VA 入口与配套依赖，测试用户能访问渲染节点，已在仓库根目录提供本机 HTTP 服务。`CHROME` 指向解包后的浏览器可执行文件。使用单独的浏览器进程，保留沙箱。节点号按本机实际情况填写。

```bash
lib=/opt/gpup/lib
env LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  LIBVA_DRIVERS_PATH="$lib" GBM_BACKENDS_PATH="$lib" \
  "$CHROME" --headless --enable-gpu --use-angle=gl-egl \
  --render-node-override=/dev/dri/renderD128 \
  --enable-features=AcceleratedVideoEncoder \
  --use-webgpu-adapter=opengles --force-webgpu-compat \
  http://127.0.0.1:8000/tests/webcodecs.html
```

- 只做播放时可省略最后三项功能参数，保留 `--render-node-override`。161 在缺少节点参数时回退到软件解码。可对照 Chromium 的 [Headless GBM 初始化](https://github.com/chromium/chromium/blob/main/ui/ozone/platform/headless/headless_surface_factory.cc)。
- 通过 [WebCodecs 页面](../tests/webcodecs.html)检查编码后的颜色和移动标记。再核对媒体事件中的 `VaapiVideoEncodeAccelerator`、`VaapiVideoDecoder` 和驱动完成计数。浏览器功能列表里显示 enabled 不能证明某段视频使用了硬件。
- 将 URL 换成 `/tests/gpup/iris.html` 可测 WebGL 2 和兼容级 WebGPU。使用 GL 合成的纯无头测试得到 Intel 适配器，`core=false`。需要 WebGPU Core 时仍使用上面的离屏 Wayland 命令。Chromium 在 [GPU 初始化](https://github.com/chromium/chromium/blob/main/gpu/ipc/service/gpu_init.cc)时检查 Ozone 的 Vulkan 互操作能力，[WebGPU 后端选择](https://github.com/chromium/chromium/blob/main/gpu/command_buffer/service/webgpu_decoder_impl.cc)还会检查实际上下文。

浏览器可能先用视频处理单元试写一张画面，再将同一张画面交给解码器。驱动在两者之间保留已导出的 PRIME 存储，重新绑定 GPU 地址。硬解完成计数中的 `downloads=0` 表示驱动没有下载解码画面到 CPU。线性输出仍可能需要 GPU 转排，画布验证也会主动读回像素，不能据此推断全链路零拷贝。
