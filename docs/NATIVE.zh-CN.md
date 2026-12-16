# Intel GPU-P 原生实验驱动

这套代码用一份 `gpup.ko` 管理 GPU-P 设备，用一份 `gpup.so` 实现 VA-API H.264 与 HEVC Main 10 解码、离屏 3D 绘制和一条实验性 Vulkan 传输队列。默认的 [Mesa 路径](../README.md) 保持独立。当前只适合受控测试，无法替换运行桌面、Chromium 或 Plex 的完整驱动。

## 从应用到核显

1. 内核模块在 Hyper-V 的虚拟 PCI 渲染设备上注册 DRM。保留标准 `cardN` 和一个渲染节点。模块没有注册 `/dev/dxg`。Linux 自带的 `hv_vmbus`、`drm` 和 `drm_shmem_helper` 仍是依赖。
2. libva 打开渲染节点，驱动复制调用方传入的文件描述符。3D 测试调用同一动态库的 `gpup_3d_*` 接口。实测设备编号为 `renderD128`，测试工具按这个编号打开。用户态要求只枚举到一块 GPU，且设备 ID 为 `8086:7D67`。
3. [实验 ABI](../kernel/gpup/gpup_drm.h) 通过 `GPUP_INFO` 返回版本和操作掩码，通过 `GPUP_SUBMIT` 分派 17 种操作。操作号、长度、进程归属和嵌套参数仍须与配套驱动匹配。部分参数沿用微软 D3DKMT 结构。该接口只用于当前 64 位实验环境。
4. 内核保留微软开源传输代码，经 VMBus 和宿主 WDDM 驱动提交。用户态用 Intel 的 `libwsl_compute_helper.so` 转换上下文数据和提交头。H.264 通过节点 1 的 MFX 解码，HEVC 通过同一节点的 HCP 解码。绘制与缓冲区复制使用节点 0 的 3D 管线。完成条件同时检查宿主 fence 和 GPU 写回标记。实验路径没有加载 D3D12、DXCore 或 Dozen。
5. GEM 对象保存 Tile4 图像。DRM PRIME 在不同进程之间传递 DMA-BUF。`GPUP_BIND` 只接受该设备的原生对象，核对分配尺寸并持有 DRM 页引用，直至宿主映射释放。两个进程各有自己的 GPU 虚拟地址。位流、命令和运动矢量保留在私有内存。

## 共享的边界

VA 导出一个 Tile4 的 NV12 或 P010 对象。支持单层双平面与分层描述，NV12 分层为 R8、GR88，P010 分层为 R16、GR1616。当前测试对 NV12 覆盖了两种描述，对 P010 核对了单层双平面。导出仅接受只读用途，文件描述符本身没有提供强制只读隔离。仅限相互信任的测试进程。

解码器等待写入完成，再把 DMA-BUF 交给独立打开渲染节点的消费者。消费者通过 `gpup_3d_begin` 提交两个平面，通过 `gpup_3d_finish` 等待同一次提交的完成通知。每个上下文最多有一次尚未完成的提交。生产者在等待第 N 帧的确认之前可以解码第 N+1 帧，并持有第 N 帧的 AVFrame 引用直到消费者确认读完。此处由两个进程明确配合，尚未实现 Linux 通用的隐式同步或跨进程同步文件。

每个持续运行的 3D 上下文最多缓存八个导入映射。驱动按设备号、inode 和尺寸匹配对象，保留 PRIME 文件描述符以固定对象身份。复用时仍检查行距、尺寸和 UV 起点。缓存满后淘汰最久未使用的映射。

共享测试中，3D 直接采样原图。解码器的 `vaGetImage` 下载计数为零，应用没有把图像上传到另一个纹理。为了逐帧校验，GPU 把两平面画到新的线性目标，CPU 读取该目标计算摘要。以上结果只说明解码表面到采样器这段省去了 CPU 搬运。宿主内部迁移、窗口呈现与转码全程的复制次数尚未测量。

## 验证范围

环境为 Debian 13 x86-64、Linux `6.12.121+deb13-amd64` 和 Windows 11 Hyper-V GPU-P，设备为 Intel Arrow Lake `8086:7D67`。结果仅适用于这组硬件和样片。各项视频测试分别核对 FFmpeg 直接 VA 解码下载和跨进程 3D 采样的可见像素，与软件解码逐帧比较 SHA-256。同一帧经过两条路径只计一次。

| 验证项 | 结果 |
| --- | --- |
| H.264 NV12 | 8 组合成样片共 397 帧，两条路径全部一致。持续运行的读取进程合计导入 27 次、复用 370 次 |
| HEVC Main 10 P010 | 11 组合成样片共 241 帧，3 段 4K 影片共 108 帧，两条路径全部一致。合计导入 79 次、复用 270 次。复验脚本只包含合成样片 |
| 跨进程共享 | 共 746 个输入帧，3D 逐帧各提交一次，合计 746 次。12 个对象轮流占用 8 个缓存位置，5 次淘汰，15 次读取结果正确 |
| 3D 光栅化 | 带纹理矩形、三角形各 8 次。每次核对 12,288 个像素，内部与背景均无差异 |
| 并发 | 240 帧硬解与 16 次三角形绘制并行通过 |
| P010 图像导入 | 另用 CPU 生成 6 种 Tile4 图样，覆盖 130×66、642×358 和 4K。按字节采样并核对 10 位数据 |
| 文件和进程退出 | 32 次打开、复制和关闭，跨进程继承的命令入口拒绝提交。4 种分辨率的解码进程在完成后直接退出，保留的 DMA-BUF 可先后交给两个新进程 |
| 设备解绑 | 前一阶段用同一内核模块验证了空闲解绑与恢复。没有在 GPU 工作中强制移除设备 |
| 异常输入 | H.264 四切片样片连续重开 10 次通过。17 切片样片在首次提交前拒绝。3D 拒绝覆盖尚未完成的提交 |

VA 解码目前只支持单会话、逐行 4:2:0、最多 3840×2160、16 个切片和 32 个画面槽。HEVC 限 10 位，每帧至多 8 个活动参考图像，独立切片总数据量不超过 2 MiB 减 4 KiB。已测 I/P/B、加权预测、波前并行、缩放矩阵和 8 切片。暂不支持 HEVC 分块、依赖切片、PCM 和隔行画面。P010 结果只检验像素数据，未验证 HDR 元数据传递或色调映射。

## Vulkan 传输实验

测试程序只通过系统 Vulkan 加载器调用驱动。脚本为当前运行临时生成一份 ICD 清单，指向 VA 使用的同一个文件，退出时清理。驱动在一个传输队列上接收 `vkCmdCopyBuffer`，利用 3D 管线读写线性缓冲区。64、4,352、49,152 和 1,048,576 字节各重复 4 次，16 次提交共执行 20 批 GPU 命令。复制内容与目标范围外的字节均符合预期。

仅实现测试所需的部分 Vulkan 1.0 调用。队列同步完成，缓冲区偏移和复制长度须为 64 字节的倍数，最多 8 个内存槽，每槽 1 MiB。没有通用图形或计算管线、窗口交换链、信号量或应用可用的 Vulkan 栅栏。该入口未做一致性认证，不能安装为系统默认 ICD。离屏三角形使用自有接口。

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

使用 FFmpeg 7.1、libavformat 61、libavcodec 61、libavutil 59、对应开发包，系统 Vulkan 加载器 libvulkan.so.1，以及带 libx264、libx265 的样片生成工具。Vulkan 头文件取自固定版本的 Mesa。测试工具 `render` 调用驱动的 3D 接口。`decode.so` 仅供 Python 从 FFmpeg 硬件帧取出 VA 表面编号，驱动不依赖它。

```bash
tests/gpup/build-tests.sh "$BUILD/user"
tests/gpup/samples.sh "$BUILD/samples"
tests/gpup/hevc-samples.sh "$BUILD/hevc"
tests/gpup/hevc-extra.sh "$BUILD/hevc-extra"
```

以下操作只在已经临时加载该模块、确认没有 `/dev/dxg` 的测试机上执行。保持测试目录私有。若 Intel 转换库不在系统加载路径中，先在当前测试进程的环境中加入它的目录。脚本检查文件生命周期、绘制、直接硬解、跨进程共享、缓存淘汰、解码进程提前退出和 P010 数据。FFmpeg 不在默认搜索路径时可用环境变量 `FFMPEG` 指定可执行文件。只给第一个样片目录时跳过 HEVC。最后一行单独运行 Vulkan 传输测试。脚本不会加载内核模块或解绑设备。

```bash
repo="$PWD"
cd "$BUILD/user"
"$repo/tests/gpup/verify.sh" "$BUILD/samples" "$BUILD/hevc" "$BUILD/hevc-extra"
"$repo/tests/gpup/vk-copy.sh"
```

独立核对 FFmpeg 的 VA 路径时，可在同一个输出目录运行以下命令并将每行最后一项与 `h1.ref` 对照。这里显式下载帧用于校验。

```bash
LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ffmpeg -nostdin -xerror \
  -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
  -i "$BUILD/samples/h1.264" -vf hwdownload,format=nv12 -pix_fmt nv12 \
  -c:v rawvideo -hash sha256 -f framehash -
```

## 后续工作

下一步接入跨进程完成信号，验证工作中设备丢失和资源回收。视频还需要 VP9、AV1、GPU 缩放、HDR 转 SDR 和硬件编码。图形仍缺 Vulkan 图像、通用绘制和窗口呈现，OpenGL 与 OpenCL 也需独立接入。在 Chromium、Plex 和桌面分别验收之前，请保留原来的驱动环境。
