# 统一原生驱动与 Mesa 26.3.2

历史实机结果来自 Debian 13 x86-64、Intel Arrow Lake-S `8086:7D67` 和本项目的 [gpup.ko](NATIVE.zh-CN.md)。v0.12.0 使用[分代设备表](BACKENDS.zh-CN.md)，下文实测结果不能外推到新设备。本次选择 [Mesa 26.3.2 稳定版](https://docs.mesa3d.org/relnotes/26.3.2.html)。固定的是这次构建的上游源码。升级时应一起更新补丁和加载库并复测。系统的 Mesa 软件包可以继续由发行版管理。

Iris 为 GPU-P 着色器指令在分配末尾保留额外的零页，并按映射粒度向上取整。上传器看到的可用长度保持不变。此修改针对着色器末尾的预取，不改变纹理或视频帧的有效尺寸。

## FFmpeg 与播放测试

[完整安装包](PRODUCTION.zh-CN.md#安装-debian-包)通过 APT 安装 Debian 的 FFmpeg 与 vainfo。`accelp-video` 使用 `/usr/bin`，旧的 `/opt/accelp/video` 不会遮蔽系统工具。需要其他客户端时，可通过 `GPUP_TOOLS` 指定目录。例如 [H.266](VVC.zh-CN.md) 需要含 VVC VA-API 支持的 FFmpeg。[精简构建脚本](../scripts/build-gpup-ffmpeg.sh)用于验证这类客户端。[两种 SDR 转换命令](NATIVE.zh-CN.md#gpu-缩放和-hdr10-转-sdr)需要完整 FFmpeg 和 ffprobe。

在磁盘上的测试目录中执行 [回读测试](../tests/gpup/media-roundtrip.sh)，传入至少 24 帧的 1280×720 AVC 文件。可用 `FFMPEG` 指定硬件测试程序，用 `REF` 指定有相应软件解码器的 FFmpeg。两者默认使用系统 ffmpeg。程序会比较回读字节和预期长度。

```bash
accelp-video transcode vp9 input.mp4 output.mkv
accelp-video transcode hevc input10.mkv output10.mp4
accelp-video decode10 output10.mp4 frame-data.p010
```

## 一个文件如何提供多种 API

| 应用接口 | 入口与实现 |
| --- | --- |
| OpenGL、OpenGL ES | EGL 或 GLX 加载 Gallium，Iris 编译着色器并提交绘制 |
| Vulkan | Vulkan Loader 按 ICD 清单加载同一文件，ANV 编译 SPIR-V 并实现图形管线和交换链 |
| VA-API | libva 按驱动名加载同一文件，支持视频解码、处理和编码 |
| OpenCL | OpenCL C 编译、缓冲区计算和 VA 表面共享，详情见[媒体共享](NATIVE.zh-CN.md#opencl-与视频帧共享) |

`accelp.so`、`accelp_drv_video.so`、`accelp_gbm.so`、`libgallium-26.3.2.so` 是同一个文件的硬链接。它们在同一文件系统中共享一个 inode。系统和媒体服务可以使用不同的加载库。各进程仍分别创建 GPU 上下文。合并不会自动把进程间传输变成零拷贝。

## 图形能力及限制

Iris 和 ANV 用同一个 WDDM 后端把 GEM 对象绑定到指定的 GPU 虚拟地址。每个 Vulkan 逻辑设备都有独立的地址空间、资源和失效状态。`dup` 只复制文件描述符，多个地址分配器共用同一文件时可能覆盖彼此的映射。DKMS 0.6.0 可以通过原有渲染连接[创建独立客户端](UAPI.zh-CN.md)，ANV 和 GBM 不再要求应用按路径重新打开设备。该操作再次检查调用者的读写权限。旧模块仍需按路径打开，沙箱只提供一个已打开文件时，旧模块只能支持一个使用该文件的 ANV 设备。

- **版本协商**　ANV 在 `7D67` 和 DKMS 0.6.0 上实测 Vulkan 1.4。初始化会核对 [1.4 的核心能力和限额](../mesa/iris/core14.patch)。支持分块页列表、单文件和全局配额均至少 1 GiB 时，图形单对象上限可达 1 GiB。旧模块按 256 MiB 处理，报告其实际支持的较低 API 版本。`conformanceVersion` 保持为零。这里只验证了 [CTS 子集](../tests/gpup/cts.txt)。
- **调度**　通用队列族有两条队列，计算和传输专用的队列族另有一条。各自使用独立 WDDM 上下文，共用同一个渲染引擎。旧版 `VK_EXT_global_priority`、KHR 和核心接口使用同一路径。实测支持 LOW 和 MEDIUM。LOW 会下调对应上下文一级并读回。没有降级能力时只报告 MEDIUM，未启用优先级查询的旧应用请求 LOW 时按提示处理。显式启用查询后不能请求列表外的级别。驱动不申请 HIGH 或 REALTIME。
- **图像布局**　内部最优平铺图像沿用硬件布局选择，4× MSAA 在 509×277、720p、1080p 和 4K 的命令中均实测使用 Tile64。当前共享堆缺少辅助页表和压缩元数据，因此不对外提供依赖这些数据的 modifier。`VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT` 配合 `OPTIMAL` 交换时只接受[指定格式](../mesa/iris/gpup_external.h)的二维单层、单 mip、单采样图像，线性行距按 256 字节对齐，仅支持采样与传输。其他布局要按实际 modifier、平面偏移和行距显式协商。只接受同一 GPU-P 设备的原生对象。
- **GBM**　媒体缓冲区可以直接创建。首次需要 EGL 显示或窗口表面时，再创建设备关联的 DRI 后端，使用独立的句柄空间。GBM 像素图通过 DMA-BUF 导入，避免按 DRI 内部结构解释另一种对象。`NV12` 和 `P010` 视频平面在所测路径中可以由 EGL 与 Vulkan 直接读取。
- **地址限制**　GPU-P 未提供 ANV 需要的稀疏空页映射。驱动为命令预取保留映射空间，应用可写长度保持不变。稀疏绑定、用户指针导入和性能查询不受支持。
- 在 Wayland 下，Vulkan WSI 将线性 DMA-BUF 交给合成器。交换链可能包含 GPU 内部的复制。提交后同步等待限制了并行度。未验证 Vulkan 一致性、任意游戏、X11 呈现或完整桌面。
- 接口没有提供 i915 的 HWCONFIG 表。源码为 `7D67` 和 `46D1` 指定拓扑，其他型号保留 Mesa 平台默认值。125 及以上目标使用 192 KiB URB 预算，只有 `7D67` 有历史实测结果。768 KiB 离线占位值曾引发浏览器绘制超时。关闭 CCS 压缩和辅助页表。
- Iris 停用后台预编译、磁盘着色器缓存和线程化上下文。没有编译队列时忽略调整线程数的请求。文件描述符比较使用 Mesa 的 KCMP_FILE 路径，避免 Chromium 沙箱不接受的 F_DUPFD_QUERY。无需修改浏览器或关闭沙箱。

## 构建

要编译所有后端和安装包，使用[完整构建命令](PRODUCTION.zh-CN.md#构建与打包)。下面的命令仅用于单独开发统一驱动。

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

统一入口用同一棵 Mesa 树生成媒体表和图形代码。只链接一次 GPU 驱动。设备报告工具在 `gpup-build/bin/accelp-probe`，驱动输出在 `gpup-build/lib/`。其中还有匹配的 EGL、GLX、GBM、DRI 和 libdrm 加载库。构建过程不替换系统文件。

## 部署与验证

Debian 包已安装 `accelp-wayland`、`accelp-run`、`accelp-video` 和 `accelp-rusticl`。按[内核说明](NATIVE.zh-CN.md#安装发行包)加载 `accelp.ko`，确认应用用户对渲染节点有读写权限。无桌面时，以普通用户运行以下命令。窗口应小于或等于虚拟桌面。

```bash
accelp-wayland tests/gpup/check-stack.sh /opt/accelp/lib /etc/vulkan/icd.d/intel_icd.x86_64.json /opt/accelp/musl
accelp-wayland chromium
```

[检查脚本](../tests/gpup/check-stack.sh)验证各个驱动名称对应同一个文件，核对 ICD 目标、核显名称、Vulkan 1.3 或 1.4 和 Mesa 版本，再用 vkcube 绘制三个分辨率。验证单独的构建目录时，保留 `gpup-build/lib/` 下的硬链接，通过 `ACCELP_PREFIX` 指定含 `lib/` 的目录。切勿直接覆写进程正在映射的库。

### 系统 Vulkan 清单

安装包将 `intel_icd.x86_64.json` 注册在 `/etc/vulkan/icd.d`，并通过 `/etc/ld.so.conf.d/00-accelp.conf` 将 `/opt/accelp/lib` 加入系统搜索路径。客机上新启动的进程优先使用这套配套的 EGL、GLX、GBM、libdrm 和 Gallium。此设置面向单 GPU-P 客机，保留 Debian 的 Mesa 文件。编译器、Rusticl 的 LLVM 和 musl 库仅在对应进程中加载。系统 VA-API 的 `accelp_drv_video.so` 链接指向同一驱动。安装器会检查已有入口，发现其他驱动占用这些名称时停止。

Chromium 的 [Linux GPU 进程](https://github.com/chromium/chromium/blob/main/content/common/gpu_pre_sandbox_hook_linux.cc)限制了可以打开的清单位置。实测相同的清单放到临时目录后，WebGL 仍能绘图，WebGPU 无法获取适配器。安装包用[标准位置和驱动库名](../packaging/intel_icd.x86_64.json)，使加载器能够复用 GL 已映射的库。保留浏览器沙箱，使用 `accelp-wayland` 或 `accelp-run accelp-wayland` 均已验证。自定义前缀内的 `accelp_icd.json` 使用相对路径，适合独立测试 Vulkan 程序。

### Plex

自带转码器通过 `scale_vaapi` 显式请求有限范围 BT.709 时，驱动可将 HLG 或 PQ 转为 SDR。实测版本不含 `libplacebo`，处理 Dolby Vision Profile 8.1 时只使用兼容的 HDR10 基础层。它不会自动调用 `accelp-video`。正式点播的处理路径由服务器与客户端协商决定。

Plex 的 musl 服务与系统 glibc 使用同一个 GPU 驱动。包内 `/opt/accelp/musl` 已包含[服务专用的 libva 和 libdrm](NATIVE.zh-CN.md#应用如何找到驱动)，其中的 `accelp_drv_video.so` 与主驱动是同一文件。仅在该服务中优先搜索此目录并启用 `GPUP_MEDIA_ICD=1`，保留 Plex 其余运行库和媒体目录。驱动安装包不修改 Plex 的应用文件或服务设置。

服务可使用随包安装的 [Intel ocloc 编译 OpenCL 转色程序](NATIVE.zh-CN.md#opencl-与视频帧共享)。以下 systemd 示例假定服务已配置媒体驱动。缓存需由服务账号独占，临时目录和缓存使用可写磁盘。

```ini
[Service]
CacheDirectory=gpup-ocloc
CacheDirectoryMode=0700
Environment="GPUP_OCLOC=/opt/accelp/compiler/usr/bin/ocloc-26.44.1"
Environment="GPUP_OCLOC_LIBDIR=/opt/accelp/compiler/usr/lib/x86_64-linux-gnu:/opt/accelp/compiler/usr/local/lib"
Environment="GPUP_CL_CACHE_DIR=/var/cache/gpup-ocloc"
```

实测服务还需要能在其加载器中运行的 Expat、libstdc++、libgcc_s、libbsd、libxcb、libXdmcp、libxshmfence 和 Wayland 客户端依赖。装载整个图形驱动时会解析这些依赖，即使本次只做视频处理。测试使用配套的 musl C++ 和 Expat 库、Debian 12 的 libbsd0、libxcb1、libxdmcp6、libxshmfence1，以及 Wayland 1.23.1 的客户端库。后者按 x86-64 的旧转换函数与文件接口编译，使用 `-D_GNU_SOURCE -include /path/to/mesa/iris/c23.h`。服务专用库应留在受控目录，保留原有应用库路径，按各自项目的更新策略维护。

用 `readelf -dW` 检查所有新依赖。实测旧 musl 加载器遇到含 DT_RELR 的库时，列出依赖可以成功，实际初始化仍可能崩溃。请在兼容的工具链上关闭打包相对重定位，并实际执行转码决策和播放测试。服务重启后同时检查初始化、完整硬件链路、画面及重启次数。

### Chromium

Debian 的 Chromium 启动器可以读取 [/etc/chromium.d/zz-intel-gpup](../compat/wayland/zz-gpup-iris)。将该片段安装为管理员所有、权限 0644 的文件即可。它只在原生驱动和 Wayland 会话中自动选择 OpenGL ES 和 WebGPU 兼容模式。显式指定图形后端或无头模式时不会追加这两个选项。

使用 `accelp-wayland chromium` 启动新会话即可。脚本在临时 Weston 配置的 `[core]` 段设置 `repaint-window=16`。在 Weston 14.0.2 的 60 Hz 虚拟输出上，这会让合成器更早准备下一帧，减少连续动画的等待时间。该值以毫秒计，刷新率保持不变。已运行的会话沿用原设置。比较动画流畅度时，应使用相同的启动脚本和显示后端。

#### 用原版 Chromium 试用 WebGPU Core 和视频硬编

以下说明适用于测试过的 Debian Chromium 156 和此版本驱动。启动参数只影响本次启动。保留现有配置，使用独立的浏览器进程。已有 Chromium 实例可能直接接收新窗口，忽略新进程的 GPU 参数。

- 只用硬编时，在 Wayland 会话中给客户端设置 `GBM_BACKENDS_PATH=/opt/accelp/lib` 并启用 `--enable-features=AcceleratedVideoEncoder`。媒体分配器使用同一个驱动文件的 `accelp_gbm.so` 入口。配套 GBM 的默认目录也有 `gbm/accelp_gbm.so` 相对链接，此时可省略搜索路径变量。配套 GBM 会按需选择窗口后端，无需设置 `GBM_BACKEND`。脚本使用不带面板和锁屏的桌面外壳，避免连续销毁窗口时触发 kiosk-shell 崩溃。
- 同时使用 WebGPU Core 时，先按[系统 Vulkan 清单](#系统-vulkan-清单)完成配置和校验。
- 下面的命令假设已经安装以上驱动、配套加载库和 Intel ICD 清单。使用普通用户启动。无需改浏览器文件或关闭沙箱。

```bash
accelp-wayland env GBM_BACKENDS_PATH=/opt/accelp/lib \
  VK_DRIVER_FILES=/etc/vulkan/icd.d/intel_icd.x86_64.json \
  chromium --use-webgpu-adapter=vulkan \
  --enable-features=ForceEnableWebGpuInterop,AcceleratedVideoEncoder
```

合成仍走 GL。WebGPU 通过 Vulkan 调用 ANV，按[设备隔离规则](#图形能力及限制)取得渲染文件。ANV 在此构建中不启动磁盘缓存工作线程。不要再强制启用 Vulkan 合成，早期对照出现过 GPU 进程退出。

可在私有磁盘工作目录运行 `accelp-wayland python3 -B /path/to/tests/gpup/browser.py --video`。该测试使用临时用户配置和本地页面，检查像素、硬件适配器、Core 模式下两个设备的独立性、VA 硬编帧数和三路免下载硬解。测试日志保存在当前目录下的 `chrome.log`。加 `--default` 可独立检查发行版已有的启动配置，此时可能没有 WebGPU Core 或硬编。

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
  LIBVA_DRIVER_NAME=accelp LIBVA_DRIVERS_PATH=/opt/accelp/lib \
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
lib=/opt/accelp/lib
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
