# Intel GPU-P 原生实验驱动

这套代码用一份 `gpup.ko` 管理 GPU-P 设备，用一份 `gpup.so` 实现 四种 VA-API 硬解、H.264 硬编码、离屏 3D 绘制和一条实验性 Vulkan 队列。默认的 [Mesa 路径](../README.md) 保持独立。当前只适合受控测试，无法替换运行桌面、Chromium 或 Plex 的完整驱动。

## 从应用到核显

1. 内核模块在 Hyper-V 的虚拟 PCI 渲染设备上注册 DRM。保留标准 `cardN` 和一个渲染节点。模块没有注册 `/dev/dxg`。Linux 自带的 `hv_vmbus`、`drm` 和 `drm_shmem_helper` 仍是依赖。
2. libva 打开渲染节点，驱动复制调用方传入的文件描述符。3D 测试调用同一动态库的 `gpup_3d_*` 接口。实测设备编号为 `renderD128`，测试工具按这个编号打开。用户态要求只枚举到一块 GPU，且设备 ID 为 `8086:7D67`。
3. [实验 ABI](../kernel/gpup/gpup_drm.h) 通过 `GPUP_INFO` 返回版本和操作掩码，通过 `GPUP_SUBMIT` 分派 18 种操作。操作号、长度、进程归属和嵌套参数仍须与配套驱动匹配。部分参数沿用微软 D3DKMT 结构。该接口只用于当前 64 位实验环境。
4. 内核保留微软开源传输代码，经 VMBus 和宿主 WDDM 驱动提交。用户态用 Intel 的 `libwsl_compute_helper.so` 转换上下文数据和提交头。视频使用节点 1。MFX 处理 H.264，HCP 解码 HEVC 和 VP9，AVP 解码 AV1，VDEnc 配合 MFX 编码 H.264。绘制与缓冲区复制使用节点 0 的 3D 管线。完成条件同时检查宿主 fence 和 GPU 写回标记。实验路径没有加载 D3D12、DXCore 或 Dozen。
5. GEM 对象保存 Tile4 图像。DRM PRIME 在不同进程之间传递 DMA-BUF。`GPUP_BIND` 只接受该设备的原生对象，核对分配尺寸并持有 DRM 页引用，直至宿主映射释放。两个进程各有自己的 GPU 虚拟地址。位流、命令和运动矢量保留在私有内存。

## 共享的边界

VA 导出一个 Tile4 的 NV12 或 P010 对象。支持单层双平面与分层描述，NV12 分层为 R8、GR88，P010 分层为 R16、GR1616。当前测试对 NV12 覆盖了两种描述，对 P010 核对了单层双平面。导出仅接受只读用途，文件描述符本身没有提供强制只读隔离。仅限相互信任的测试进程。

解码器等待写入完成，把 DMA-BUF 交给另一个进程。消费者通过 `gpup_3d_begin` 提交两平面的采样，通过 `gpup_3d_sync_file` 将本次 WDDM 完成点导出为 Linux `sync_file`，再用 Unix 套接字传回。生产者用 libdrm 把它导入二进制 DRM syncobj 并等待。消费者还要调用 `gpup_3d_finish` 核对 GPU 写回标记。测试程序等像素摘要也匹配后才释放 AVFrame。

一个 3D 上下文最多有一项操作尚未完成。生产者可在等第 N 帧确认前解码第 N+1 帧。导入时完成信号可能已经到达。实测覆盖显式同步和缓冲区寿命，未验证隐式同步、完全异步的提交队列或 GPU 之间无 CPU 参与的等待。

3D 和编码器共用一套 DMA-BUF 映射缓存，各自持有 GPU 地址和 PRIME 文件描述符。按设备号、inode 和尺寸匹配对象。复用前核对行距与 UV 起点。3D 缓存上限为 8 个，编码器按 32 个画面槽设置上限。缓存满后淘汰最久未使用的映射。

在 3D 共享测试中，GPU 直接采样解码表面，CPU 读取另一个线性渲染目标计算摘要。标准 VA 转码在同一进程中使用同一张解码表面，编码器直接读 Tile4 数据。两种情况下均无 `vaGetImage` 下载和原图重新上传。编码后的压缩数据仍交给 CPU。没有测量宿主内部页面迁移、桌面呈现或播放器全链路复制。

## 验证范围

环境为 Debian 13 x86-64、Linux `6.12.121+deb13-amd64` 和 Windows 11 Hyper-V GPU-P，设备为 Intel Arrow Lake `8086:7D67`。结果仅适用于这组硬件和样片。最终回归使用 35 组合成样片。FFmpeg 显式下载和跨进程 3D 采样的可见像素分别与软件解码逐帧比较 SHA-256。同一帧只计一次。

| 格式 | 样片数 | 两条路径均匹配 | 3D 新导入 | 3D 复用 |
| --- | ---: | ---: | ---: | ---: |
| H.264 8 位 NV12 | 8 | 397 | 27 | 370 |
| HEVC Main 10 P010 | 11 | 241 | 61 | 180 |
| VP9 Profile 0 / 2，8 / 10 位 | 8 | 176 | 24 | 152 |
| AV1 Profile 0，8 / 10 位 | 8 | 176 | 92 | 84 |
| 合计 | 35 | 990 | 204 | 786 |

每帧各完成一次跨进程同步文件传递与等待。VP9、AV1 各档覆盖 640×360、1280×720、1920×1080 及 3840×2160。存在隐藏参考帧时，硬件解码操作数可大于输出帧数。上一版曾另测 HEVC 影片 108 帧，本次未重测，未计入表内。

| 其他验证 | 实测范围 |
| --- | --- |
| 3D 光栅化 | 矩形、三角形各检查 12,288 个像素，内部和背景均匹配 |
| 映射回收 | 12 个对象轮流使用 8 个缓存位，触发 5 次淘汰，15 次读取结果正确 |
| P010 导入 | 6 种 Tile4 图样，含 130×66、642×358 和 4K，按字节验证 10 位数据 |
| 进程与文件 | 32 次打开关闭，拒绝继承描述符提交。4 种分辨率下生产者退出，同一 DMA-BUF 仍可交给两个新消费者 |
| 等待与参数 | 空闲队列拒绝导出，工作中的队列拒绝重复提交，编码器拒绝错误行距和 UV 偏移 |

单个 VA 显示连接支持一组解码会话和一组配对的编码会话，共用 32 个画面槽。解码范围为逐行 4:2:0、最大 3840×2160。H.264 和 HEVC 至多 16 个切片。HEVC 限 Main 10、最多 8 个活动参考图像，已测 I/P/B、加权预测、波前并行、缩放矩阵及多切片。暂不支持 HEVC 分块、依赖切片、PCM 和隔行画面。VP9 和 AV1 限分辨率固定的流。VP9 暂不接受 intra-only 帧。AV1 限单个 tile，未支持胶片颗粒、分割、帧内块复制或超分辨率。P010 只校验像素，未验证 HDR 元数据或色调映射。

## H.264 硬编码

标准入口是 `VAProfileH264High` 和 `VAEntrypointEncSliceLP`。输入限同一连接已完成解码的 8 位 NV12 表面。驱动生成 Annex B 头和单切片 CABAC 码流，固定一个参考帧。支持 CQP、IDR 和 P 帧。宽度 128 至 3840 且为 16 的倍数，高度 64 至 2160 且为偶数。QP 取 10 至 51，关键帧间隔取 1 至 120。仅测特定参数组合。未支持 VA 上传任意软件帧、B 帧编码、码率控制、HEVC 或 AV1 硬编码。

用 H.264、VP9 和 AV1 输入做 7 组转码，覆盖 320×192 至 4K。QP 24、关键帧间隔 6、12 或 24，共 408 帧，其中 26 帧 IDR、382 帧 P。另测 12 帧全 IDR。每组走三条路径，分别为 FFmpeg `h264_vaapi`、原生 PRIME 输入、软件解码后 CPU 上传。三条路径产生的 H.264 码流逐字节一致，软件独立解码成功，最低单帧平均 PSNR 为 46.84 dB。该测试验证画面和帧序，未测音视频同步、实时吞吐或 Plex 客户端兼容性。

早期编码试验有一次 GPU 完成等待失败。补上统计与状态缓冲区后，后续完整测试通过。客机日志无法单独判断宿主是否触发 TDR。

## Vulkan 离屏实验

系统 Vulkan 加载器使用临时 ICD 清单，指向 VA 使用的同一个驱动文件。`vkCmdCopyBuffer` 覆盖 64、4,352、49,152 和 1,048,576 字节，每档 4 次。另用 `vkCmdClearColorImage` 清屏，以 `vkCmdBlitImage` 在 93×53 的源图上绘制偏心色块，最近邻缩放到 320×180 的不同目标区域，再用 `vkCmdCopyImageToBuffer` 回读。8 轮合计检查 460,800 个像素、目标外保护区及 VkFence 的等待、超时和复位。两部分共完成 68 批 GPU 命令。

这个私有 ICD 只实现上述 Vulkan 1.0 调用子集。队列同步完成，VkFence 在 CPU 确认 GPU 完成后置位。缓冲区复制的偏移与大小须为 64 字节的倍数。最多 8 个内存槽，每槽 1 MiB。图像限单层单级 BGRA8，单边最多 1024 像素且须放得进一个槽。只支持全源图像的最近邻缩放，回读宽度须为 16 的倍数。暂无线性过滤、通用 `vkCmdDraw`、计算管线、信号量或交换链。三角形测试使用自有接口。未通过 Vulkan 一致性认证，请勿安装为默认 ICD。

## 构建

在仓库根目录使用 Bash。准备 [微软内核源文件](DXG.zh-CN.md) 及匹配的 Linux 内核头文件。脚本校验固定的微软源码，应用原先的内核适配补丁，再应用独立的 DRM 补丁。使用空的输出目录，路径请避开空格。以下步骤只编译。

```bash
export WSL_SRC=/path/to/WSL2-Linux-Kernel
export BUILD="$PWD/build/native"
export KDIR="/lib/modules/$(uname -r)/build"
scripts/prepare-gpup.sh "$WSL_SRC" "$BUILD/kernel"
make -C "$KDIR" M="$BUILD/kernel" modules
modinfo "$BUILD/kernel/gpup.ko"
```

单独的 DKMS 模板在生成的内核目录，默认关闭自动安装。签名、加载和撤销由测试机管理员按现有策略处理。原模块与新模块争用同一虚拟设备。请先保留可恢复的驱动和服务配置。

用户态构建需要 GCC/G++ 14 或兼容工具链、Ninja、Python 3、Mesa 生成工具所需的 Python 包、libdrm 与 libva 2.22 头文件。准备 [Mesa、compute-runtime 26.44.40734.8、gmmlib 22.10.2 和 IGT 2.0](../NOTICE.md) 源码。IGT 使用 [Debian 上游归档](https://deb.debian.org/debian/pool/main/i/intel-gpu-tools/intel-gpu-tools_2.0.orig.tar.xz)，SHA-256 为 `ab060a2652509e3bbaeb19d8b227c3b063074c9a905a37508830360435d2bb8f`。状态生成脚本依赖该版本的函数布局。

```bash
export MESA=/path/to/mesa
export NEO=/path/to/compute-runtime
export GMM=/path/to/gmmlib
export IGT=/path/to/igt-gpu-tools-2.0
export DXG="$WSL_SRC/include/uapi/misc"
scripts/build-gpup-native.sh "$BUILD/user"
nm -D --defined-only "$BUILD/user/gpup.so"
```

`gpup_drv_video.so` 是 libva 识别的符号链接，指向同目录下唯一一份驱动 `gpup.so`。系统需要可加载与宿主驱动匹配的 Intel 结构转换库。该库不随仓库提供。使用非系统头文件时可设置 `VA` 和 `DRMINC`，分别指向含有 `va/` 与 `drm.h` 的目录。

## 复验

使用 FFmpeg 7.1、libavformat 61、libavcodec 61、libavutil 59、对应开发包，系统 Vulkan 加载器 libvulkan.so.1，以及带 libx264、libx265、libvpx、libaom 和软件 AV1 解码器的样片生成工具。Vulkan 头文件取自固定版本的 Mesa。测试工具 `render` 调用驱动的 3D 接口。`decode.so` 仅供 Python 从 FFmpeg 硬件帧取出 VA 表面编号，驱动不依赖它。

```bash
tests/gpup/build-tests.sh "$BUILD/user"
tests/gpup/samples.sh "$BUILD/samples"
tests/gpup/hevc-samples.sh "$BUILD/hevc"
tests/gpup/hevc-extra.sh "$BUILD/hevc-extra"
tests/gpup/more-samples.sh "$BUILD/more"
```

以下操作只在已经临时加载该模块、确认没有 `/dev/dxg` 的测试机上执行。保持测试目录私有。若 Intel 转换库不在系统加载路径中，先在当前测试进程的环境中加入它的目录。脚本检查文件生命周期、绘制、直接硬解、跨进程共享、缓存淘汰、解码进程提前退出和 P010 数据。FFmpeg 不在默认搜索路径时可用环境变量 `FFMPEG` 指定可执行文件。只给第一个样片目录时跳过 HEVC。最后一行单独运行 Vulkan 测试。脚本不会加载内核模块或解绑设备。

```bash
repo="$PWD"
cd "$BUILD/user"
"$repo/tests/gpup/verify.sh" "$BUILD/samples" "$BUILD/hevc" "$BUILD/hevc-extra"
"$repo/tests/gpup/verify-more.sh" "$BUILD/more"
verify="$repo/tests/gpup/verify-encode.sh"
"$verify" "$BUILD/samples/b1.264" 320 192 12 6
"$verify" "$BUILD/samples/m1.264" 640 360 24 12
"$verify" "$BUILD/samples/long.264" 1280 720 240 24
"$verify" "$BUILD/samples/h1.264" 1920 1080 24 12
"$verify" "$BUILD/samples/u1.264" 3840 2160 12 6
"$verify" "$BUILD/more/640x360-vpx-vp9.mkv" 640 360 48 12
"$verify" "$BUILD/more/640x360-aom-av1.mkv" 640 360 48 12
"$verify" "$BUILD/samples/b1.264" 320 192 12 1
"$repo/tests/gpup/vk-copy.sh"
```

如果客机没有软件 AV1 解码器，可以用另一台机器的 libdav1d 从同一文件生成参考图像，并将其作为 `verify-encode.sh` 的第六个参数。下面的第一条命令在有 libdav1d 的机器上运行。

```bash
ffmpeg -nostdin -v error -xerror -c:v libdav1d -i "$BUILD/more/640x360-aom-av1.mkv" -pix_fmt nv12 -f rawvideo av1.nv12
"$verify" "$BUILD/more/640x360-aom-av1.mkv" 640 360 48 12 av1.nv12
```

单独复验标准 VA 硬件转码时，不需要 Python 测试程序。

```bash
LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ffmpeg -nostdin -xerror \
  -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
  -i "$BUILD/samples/long.264" -an -c:v h264_vaapi -profile:v high -low_power 1 \
  -rc_mode CQP -qp 24 -bf 0 -g 24 -async_depth 1 out.264
```

独立核对 FFmpeg 的 VA 路径时，可在同一个输出目录运行以下命令并将每行最后一项与 `h1.ref` 对照。这里显式下载帧用于校验。

```bash
LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ffmpeg -nostdin -xerror \
  -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
  -i "$BUILD/samples/h1.264" -vf hwdownload,format=nv12 -pix_fmt nv12 \
  -c:v rawvideo -hash sha256 -f framehash -
```

## 后续工作

下一步验证 HEVC Main 10 到 SDR 的 GPU 缩放和色调映射、字幕、更多硬编码格式、设备丢失后的回收。图形仍需通用绘制和窗口呈现，OpenGL 与 OpenCL 也需独立接入。在 Chromium、Plex 和桌面分别验收前，请保留原来的驱动环境。
