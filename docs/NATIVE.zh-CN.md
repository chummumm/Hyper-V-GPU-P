# 安装与内核构建

下文安装示例对应 v0.9.0 发行包。当前源码的 DKMS 版本为 0.5.0，新增平台请使用[源码构建](#构建)及[同版打包说明](PRODUCTION.zh-CN.md#构建与打包)。支持列表和实测范围见[设备表](BACKENDS.zh-CN.md)。

## 安装发行包

推荐使用[Debian 包与独立加载配置](PRODUCTION.zh-CN.md)。以下为 tar.xz 手动安装方式，两种方式择一。

适用于已经分配 Intel `8086:7D67` GPU 分区的 Debian 13 amd64 客机。准备匹配的内核头文件、DKMS、FFmpeg、vainfo，以及应用所需的 libva、GLVND、Vulkan Loader 和 Wayland 运行库。离屏 Wayland 还需要 Weston。以下为首次安装示例。若已有驱动占用设备，应先安排维护窗口，避免强制卸载使用中的模块或覆盖已加载的库。

1. 从 [Releases](https://github.com/chummumm/Hyper-V-GPU-P/releases/latest) 下载压缩包和 `SHA256SUMS`，在下载目录执行以下命令。核对客机的完整内核版本与模块的 `vermagic`。

```bash
grep "  hyper-v-gpu-p-0.9.0-debian13-amd64.tar.xz$" SHA256SUMS | sha256sum -c -
tar -xJpf hyper-v-gpu-p-0.9.0-debian13-amd64.tar.xz
cd hyper-v-gpu-p-0.9.0-debian13-amd64
sha256sum -c FILES.sha256
uname -r
ls modules
```

2. 选择一种安装方法。推荐使用包内源码和 DKMS。v0.9.0 发行包里的内核模块使用 DKMS 版本 0.4.0。使用标准 GPU 引擎时间统计需要加载此版本的模块。需要本机签名时，请确认 DKMS 的签名密钥已受此客机信任。构建前检查 `/lib/modules/$(uname -r)/build` 是否可用。模板启用 DKMS 自动安装，更新内核后仍需核对构建和签名结果。

```bash
sudo cp -a --no-preserve=ownership src/gpup-0.4.0 /usr/src/
sudo dkms add -m gpup -v 0.4.0
sudo dkms install -m gpup -v 0.4.0 -k "$(uname -r)"
```

仅在内核版本完全匹配且允许加载未签名模块时，才可改用预编译模块。不要同时执行两种安装方法。

```bash
k=$(uname -r)
modinfo -F vermagic "modules/$k/gpup.ko"
sudo install -Dm644 "modules/$k/gpup.ko" "/lib/modules/$k/updates/gpup.ko"
sudo depmod -a "$k"
```

3. 首次安装时，将用户态文件安装到新的专用目录。保留硬链接。应用用户需要有对应 DRM 节点的读写权限，通常由 `render` 组提供。最后以应用用户检查设备。

```bash
sudo install -d -m755 /opt/gpup/lib
sudo cp -a --no-preserve=ownership lib/. /opt/gpup/lib/
sudo cp -a --no-preserve=ownership config /opt/gpup/
sudo install -m755 bin/gpup-* /usr/local/bin/
sudo modprobe gpup
ls -l /dev/dri/
gpup-video info
```

### 升级已有安装

先按第 2 步更新模块。`modinfo -F version gpup` 显示磁盘上的版本，`cat /sys/module/gpup/version` 显示当前加载的版本。缺少必需能力位时新版用户态拒绝启动。等使用该设备的应用退出后再切换。若设备忙，请稍后再试，切勿强制卸载。

```bash
sudo modprobe -r gpup && sudo modprobe gpup
cat /sys/module/gpup/version  # 应为 0.4.0
```

手动升级时同步更新启动脚本、配置和 ICD 清单。先在目标文件系统内暂存并校验新 `gpup.so`，为四个入口创建指向它的硬链接，再逐个重命名替换旧入口。若已配置 Plex，同步替换服务库目录下的 `gpup_drv_video.so` 硬链接。不要原地写入已被映射的文件。替换后检查各入口的设备号和 inode 一致。已启动的进程继续使用旧映射，新进程加载新版。

更早版本还应核对 `bin/gpup-video`、`bin/gpup-wayland` 和 `lib/gpup_icd.json`。使用系统 ICD 清单时，保留库名，将 `api_version` 设为 `1.3.0`。硬件支持范围见[硬件后端](BACKENDS.zh-CN.md)。

系统 Vulkan 清单、应用搜索路径和渲染验证见[部署与验证](IRIS.zh-CN.md#部署与验证)。发行包的 `musl/` 目录提供 Plex 所需的两份[接口库](#应用如何找到驱动)，其他运行依赖见 [Plex 配置](IRIS.zh-CN.md#plex)。不要将 `musl/` 里的文件复制到系统库目录。发行包不含 Plex、浏览器、FFmpeg 或宿主显卡软件。

## 构建

在仓库根目录用 Bash 执行。准备 [Microsoft WSL2 Linux Kernel 固定版本](https://github.com/microsoft/WSL2-Linux-Kernel/tree/3982a2100b5f763d875296f55a21df102a9c7dca) 和目标内核头文件。脚本按 [SHA-256 清单](../kernel/gpup/upstream.sha256) 校验所需的传输源码，再生成可独立构建的模块目录。请选择尚不存在且不含空格的输出路径。

```bash
export WSL_SRC=/path/to/WSL2-Linux-Kernel
export BUILD="$PWD/build"
scripts/prepare-gpup.sh "$WSL_SRC" "$BUILD/gpup-0.5.0"
make -C "/lib/modules/$(uname -r)/build" M="$BUILD/gpup-0.5.0" modules
modinfo "$BUILD/gpup-0.5.0/gpup.ko"
```

用户态使用[统一构建入口](IRIS.zh-CN.md#构建)。构建需要 GCC 14 或兼容工具链、Ninja、Python 3、Mesa 生成工具所需的 Python 包、libdrm 与 libva 2.22 头文件。准备 [Mesa 和 IGT 2.0](../NOTICE.md) 源码以及 Intel IGC 2.43.9 中的 `iga64`。另需 [Intel ocloc 26.44.40734.8](https://github.com/intel/compute-runtime/releases/tag/26.44.40734.8) 和 IGC 2.43.9+23453 的 OpenCL 编译库。构建时组装像素着色器并编译计算程序。离线生成脚本校验整个计算内核的指令摘要，工具版本不匹配时停止构建。内置操作运行时无需组装器或编译器。应用提交的 OpenCL C 程序另需下文的运行时编译环境。IGT 使用 [Debian 上游归档](https://deb.debian.org/debian/pool/main/i/intel-gpu-tools/intel-gpu-tools_2.0.orig.tar.xz)，SHA-256 为 `ab060a2652509e3bbaeb19d8b227c3b063074c9a905a37508830360435d2bb8f`。状态生成脚本依赖该版本的函数布局。

## 节点与并行

以下编号仅适用于 `7D67` 的历史测试环境。当前源码按设备返回的引擎类型选择路由，实际结果用 `gpup-probe --report` 查看。

`renderD128` 是应用打开的设备。Windows WDDM 通过 GPU-P 提供内部的引擎编号。驱动在创建上下文时选择编号，同一设备可以拥有多个队列。测试平台的适配器统计返回 15 个编号。按 [Windows SDK 的 d3dkmdt.h](https://github.com/microsoft/win32metadata/blob/main/generation/WinSDK/RecompiledIdlHeaders/shared/d3dkmdt.h) 对 `D3DKMT_NODEMETADATA` 逐字节打包，含两个布尔字段共 78 字节。按普通 C 结构对齐成 80 字节会导致这台设备拒绝查询。

| 编号 | 宿主返回的类型或名称 | 7D67 客机验证结果 |
| --- | --- | --- |
| 0 | 3D | 光栅化、缩放、色调映射、字幕合成、64 行 HEVC 补边 |
| 1 | Video Decode | 已验证解码及 H.264、HEVC 编码。当前为编码保留 |
| 2 | Copy | 已验证线性缓冲区复制 |
| 3 | Video Processing | VEBOX 将 NV12、P010 从 Tile4 转成线性图像 |
| 4 | Video Decode | 四种格式硬解。仅在建队列失败时改用节点 1 |
| 5 | Compute | 8 个上下文共 512 个单精度平方结果正确。OpenCL 内置程序可读写共享视频帧 |
| 6 | GSC | [图形安全控制器](https://docs.kernel.org/gpu/i915.html)的内部通信，未向它提交应用任务 |
| 7–14 | Other，名称为空 | 均未报告 GPU MMU 或 I/O MMU 支持。创建普通 GPU 虚拟地址上下文时返回 EINVAL |

[微软的引擎说明](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)指出多个引擎可能共用底层资源。[Intel 枚举](https://github.com/intel/gmmlib/blob/intel-gmmlib-22.10.2/Source/inc/umKmInc/UmKmEnum.h)有虚拟编号，[i915 文档](https://docs.kernel.org/6.9/gpu/i915.html)说明各引擎用途。编号表只适用于实测配置。通用节点 0–5 均通过了 8 次队列信号测试。并发运行两路硬转码、独立视频读回、Vulkan 复制和固定计算，结果与各自对照一致。测试没有测量物理单元占用率。

## 视频流水线

同一 VA 显示连接内的解码、视频处理和编码队列默认共用一个 WDDM 设备。每个队列仍有独立的命令区和完成标记。在画面仍有有效映射时，后续阶段直接复用地址，减少导入、映射和驻留请求。若应用先关闭处理上下文，剩余画面仍能通过 PRIME 导入。驱动不会跨转码进程缓存画面。

| 阶段 | 最多待完成任务 | 条件 |
| --- | --- | --- |
| H.264、HEVC 解码 | 4 | 各任务独占命令和输入区，按同一个硬件队列的顺序更新参考画面 |
| H.264、HEVC 编码 | 2 | 固定 QP，独立保存参数头、计数器和码流。HEVC 64 行补边以及需要逐帧码率反馈的模式保留单任务 |
| 每个视频处理上下文 | 2 | 两份独立的命令和状态区。覆盖仍在读取的字幕纹理前须同步 |
| AV1、VP9 编解码 | 各 1 | 可与其他阶段处理不同帧 |

队列深度表示允许同时等待完成的任务数。拖动时仍要从可用的随机访问点解码参考帧。驱动保留应用请求的固定 QP，画面复杂时片段可能很大。需要控制码率的应用可以在支持的编码模式下请求 CBR。

同一字幕表面再次上传 BGRA 时，驱动比较有效行范围和像素。内容一致时保留版本号。透明度和预乘方式改变时，合成器仍会更新纹理。

从 v0.7.0 起，解码到处理、处理到处理、输入到编码均可由 GPU 等待。仅对同一设备组中仍保有映射且未对外共享的内部画面生效。驱动找到最后写入该画面的任务，只等待这个任务的完成值，后续无关帧不会额外阻塞读取。已完成的画面直接检查结果，同一队列依靠执行顺序。提交等待被拒绝且设备仍有效时，驱动改由 CPU 同步。

`GPUP_TRACE_PIPELINE=1` 输出的 `decode_vpp`、`vpp_vpp`、`to_encode` 统计三类已提交的 GPU 等待。`ready` 表示检查时生产者已完成，`cpu` 统计交接时仍需 CPU 等待的次数，`rejected` 统计被拒绝的等待，`vpp_depth` 是处理队列深度峰值。`cpu=0` 只描述这几类交接。各计数会随时序变化，不能据此推算 GPU 利用率。

诊断时可用 `GPUP_CPU_WAIT=1` 单独改回 CPU 等待，用 `GPUP_VPP_DEPTH=1` 将处理队列限制为一个任务，或用 `GPUP_SERIAL_VIDEO=1` 进行串行对照。测试结束后取消设置。另可设置 `GPUP_DECODE_DEPTH=1` 或 `2` 缩短解码队列，`GPUP_ENCODE_DEPTH=1` 关闭双帧编码，`GPUP_SEPARATE_DEVICES=1` 恢复各上下文独立创建设备。常规使用无需设置。跟踪中的 `depth` 表示待回收任务数峰值，`concurrent` 统计提交后前一任务尚未完成的采样，`resident` 统计编码器直接复用输入映射的次数。

- [驱动](../native/gpup/va_pipeline.h)在使用输入前检查生产者，在覆盖、导出、释放或显式同步表面前也检查仍在读取它的任务。关闭上下文时等待各阶段完成。外部导入或已经导出的画面仍在交接点同步。遇到设备丢失、超时或完成标记错误时，驱动报告失败并丢弃失效的编码参考状态。
- `vaQuerySurfaceStatus` 可以查询画面是否就绪。`vaSyncBuffer` 和 `vaSyncSurface2` 以零超时轮询时，未就绪返回超时，调用方可稍后重试。应用每帧立即取回输出或复用同一张画面时，重叠机会会减少。
- `gpup-video` 使用 `-async_depth 2`，让 FFmpeg 同时保留两个编码任务。此前版本的默认值为 1。客户端自行启动 FFmpeg 时需要自行设置队列深度。Plex 和 Chromium 的应用选项维持原样。
- 临时设置 `GPUP_TRACE_PIPELINE=1`，退出时可见延后取结果的各阶段提交计数。`paired` 和 `triple` 分别统计采样时至少两个和三个阶段的 GPU 完成标记尚未到达的次数。每次延后取结果时采样一次。同一帧可能涉及多次采样，计数不能换算为帧数、引擎占用率或物理执行时间。设置 `GPUP_SERIAL_VIDEO=1` 可在单次测试中切回逐阶段等待，做完对照后取消该环境变量。
- 各滤镜仍由应用分别提交。取码流、队列满时回收槽位、资源复用、外部共享、特殊补边和关闭上下文时仍可能需要 CPU 等待。GPU 排序后，驱动仍须校验上游任务的完成标记，校验失败时不交付依赖该帧的码流。

## 应用如何找到驱动

Plex 与系统 FFmpeg 测试使用同一份 `gpup.so`。系统 libva 和 GBM 使用标准驱动名称。Plex 会重置子进程的 VA 搜索目录和 OpenCL 选择。为此另行构建两份开源用户态接口库，限于独立的 musl 服务环境。测试不修改应用的安装文件，不向 Plex 缓存写入驱动硬链接，无驱动目录挂载、预加载库或转码代理。影片库仍需按正常方式提供。

- [libdrm](../compat/libdrm/gpup-id.patch) 保留虚拟 PCI 地址和节点。只在微软虚拟设备、DRM 名为 `gpup`、单一适配器且查询成功时，按 [D3DKMT_DEVICE_IDS](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/ns-d3dkmthk-_d3dkmt_device_ids) 返回硬件标识。多适配器或查询失败时保留原值。
- [libva](../compat/libva/gpup-loader.patch) 在唯一 DRM 驱动名为 `gpup` 时，优先通过动态库搜索路径查找 `gpup_drv_video.so`。仅在显式设置 `GPUP_MEDIA_ICD=1` 时，它还会在进程内将 `OCL_ICD_FILENAMES` 指向同一份驱动。这一步须早于首次初始化 OpenCL。
- 用 [构建脚本](../scripts/build-gpup-compat.sh) 生成 `libdrm.so.2` 与 `libva.so.2`。另需 musl-gcc、已生成的 libva 头文件和 Linux x86-64 UAPI。指定绝对路径，使用新的输出目录。

```bash
export DRM_SRC=/path/to/libdrm-2.4.124 VA_SRC=/path/to/libva-2.22.0
export VA=/path/to/libva-dev/usr/include DXG=/path/to/include/uapi/misc
bash scripts/build-gpup-compat.sh "$PWD/gpup-compat"
```

测试将两份接口库和名为 `gpup_drv_video.so` 的原生驱动放入同一管理员控制、服务只读的独立目录。仅在该服务中把此目录放到原有库路径之前，并设置上述开关。禁止用这些 musl 库覆盖发行版或应用内置文件。服务原有的库搜索目录仍需保留。

## H.266 / VVC 硬解

源码提供单层 Main 10 的 8/10 位 4:2:0 解码命令，支持范围、客户端要求和逐帧校验见 [VVC 指南](VVC.zh-CN.md)。当前不提供 H.266 硬编码。

## HEVC 硬编码与回读

`VAProfileHEVCMain` 对应 NV12，`VAProfileHEVCMain10` 对应 P010。两个配置都提供 `VAEntrypointVLD` 和 `VAEntrypointEncSliceLP`。主画面从解码或缩放表面经 PRIME 直接送入 VDEnc。VA 客户端提供 VPS、SPS、PPS、可选前缀 SEI 和切片头，HCP 与 VDEnc 生成压缩数据。CPU 仍负责打包命令、同步、处理码流和封装。

当前编码器限定为 128×64 至 3840×2160、偶数宽高、4:2:0、64×64 CTU、单切片、CQP 10–51、AVBR 或 CBR。使用 `-bf 0`，FFmpeg 把预测帧写成低延迟 GPB。两个参考列表都指向上一帧，不依赖未来画面。已测过 QP 15、16、24 和 GOP 1 到 120 的部分组合。尚未实现多参考、分块和帧重排序。CBR 使用逐帧反馈，在允许填充且有足够空间时追加 HEVC FD_NUT。短片平均码率不能保证每个分片都命中目标。

对于可直接复用映射的内部 HEVC CQP 输入，编码队列最多保留两个任务。下一帧的缩放或字幕合成可以同时进行。64 行补边使用单独的渲染设备，依赖码率反馈的编码需要先读取前一帧的结果。

## AV1 硬编码与回读

`VAProfileAV1Profile0` 与 `VAEntrypointEncSliceLP` 支持 NV12 和 P010，要求 64×64 超块、单 tile、关键帧与前向预测帧、`-bf 0`。使用 FFmpeg 7.1.6 生成的序列头和帧头，编码器校验参考图像、有效尺寸和滤镜参数。仅测逐行 4:2:0、固定偶数宽高、320×192 至 3840×2160 的部分组合。未覆盖 B 帧、分块、动态分辨率和严格恒定码率。

- 使用三组重建、运动矢量及缩小图像缓冲区。写入新帧时保留 LAST 和 GOLDEN。单独轮换两份概率表。AVBR 根据已编码字节数选择下一帧的量化索引，同时更新帧头与硬件命令。CPU 做码率反馈和封装，转码阶段 VA 回读计数为零。

## GPU 缩放和 HDR10 转 SDR

每次提交一张画面时，驱动从 [VA 参数](../native/gpup/video_plan.h)读取源矩形、方向、颜色和目标格式。在同一次 `vaBeginPicture` 到 `vaEndPicture` 之间，可以先提交一层视频，再提交一层可选的 BGRA 字幕。两层可一次或分两次交给 `vaRenderPicture`。驱动在构建时组合[着色器](../native/gpup/prepare-pq.py)，运行时只填入取样参数。亮度和色度各绘制一次，合并为一次 GPU 提交，步骤之间无需中间视频帧。

应用分开提交的画面仍分别完成。同一 VA 连接内共享设备的队列可以直接读取已完成且仍有映射的表面。跨设备或旧映射已释放的输入通过 PRIME 导入。上下文销毁后旧 GPU 地址失效，存活的表面可在新上下文重新导入。应用主动下载视频、软件滤镜和字幕位图上传仍可能产生复制。

| 请求 | 支持范围 |
| --- | --- |
| 输入裁剪和缩放 | 逐行 4:2:0 视频，最大 3840×2160。输入矩形的坐标和宽高均为偶数，输出矩形从原点开始。默认双线性取样，`fast` 使用最近邻 |
| 旋转和镜像 | 顺时针 0°、90°、180°、270°，之后可水平或垂直镜像。字幕位于输出坐标系 |
| NV12 与普通 P010 | 可双向转换，8 位码值 16 对应 10 位码值 64。写回 P010 时低六位为零。普通位深转换不改变传递函数 |
| BT.601 与 BT.709 矩阵 | 有限范围、相同原色与传递函数。显式提供矩阵系数 5 或 6 与 1，双向转换 |
| 有限范围 HDR10 转 BT.709 | 输入为显式标记的 P010、BT.2020 非恒定亮度、PQ。显式请求有限范围 BT.709 输出，可选 NV12 或 P010。可同时缩放和叠字幕 |
| 有限范围 HLG 转 BT.709 | 输入同上，传递函数为 HLG。用 `scale_vaapi` 请求 BT.709，勿传入 HDR10 专用的元数据滤镜 |

[像素着色器](../native/gpup/prepare-pq.py)分别按 PQ 或 [BT.2100 HLG](https://www.itu.int/rec/R-REC-BT.2100/en) 还原光强。HLG 使用 1000 尼特参考显示器和 1.2 系统伽马。两者在线性空间转换原色，按最亮分量压缩高光。目标为 100 尼特、理想黑位、显示伽马 2.4。VA 路径采用固定曲线和居中采样，未利用动态元数据、母版峰值或环境光信息。全范围 HDR 尚未支持。未请求转换时，PQ 或 HLG 画面只能保留在 P010，驱动拒绝直接写为 NV12。

### 转成 SDR 视频

在 Debian 13 上安装完整的 `ffmpeg` 软件包和 `vainfo`。下面两条命令默认从 `/usr/bin` 加载 FFmpeg 和 ffprobe。其他安装位置可用 `GPUP_SDR_TOOLS` 指定。输出为有限范围 BT.709 H.264，复制首条音轨，省略宽度时保留原尺寸。输入必须为本地文件，输出须为新的 MKV 或 MP4。

```bash
gpup-video sdr input-hlg.mkv output-sdr.mkv 1920
gpup-video dolby-sdr input-dv.mkv output-dv-sdr.mkv 1920
```

- `sdr` 要求明确的 BT.2020 非恒定亮度、有限范围和 HLG 或 PQ 标记。GPU 完成解码、转色、缩放和硬编码。工具在封装前删除已失效的 HDR 帧元数据。普通 SDR 片源应使用 `gpup-video transcode h264`。
- `dolby-sdr` 使用 [FFmpeg libplacebo](https://ffmpeg.org/ffmpeg-filters.html#libplacebo) 和 Vulkan。工具先用 ffprobe 检查前 12 个视频包，要求容器声明单层 Profile 5 或 8，含 RPU，且解码器能解析出 Dolby Vision 元数据。只有 [Profile 8.1](https://ott.dolby.com/OnDelKits/Dolby_Vision_Online_Delivery_Kit/v1/Documentation/Specs/Visio_Profiles/help_files/topics/c_dovi_profiles_public.html) 做过实片验证。Profile 5 和 8.4 未验证，含增强层的 Profile 7 会被拒绝。部分片源开头缺少可解析的 RPU，也会被拒绝。
- 动态路径把 VA 解码面导入派生的 Vulkan 设备。libplacebo 处理后的画面通过一次 GPU 计算写入 VA 编码面，主转码链无需把视频帧下载到 CPU。检测阶段会短暂解码输入。独立工具不改变 Plex 的滤镜选择。

VA 写入导出仅面向独立可写的编码输入池。使用 DRM PRIME 2、`VA_EXPORT_SURFACE_WRITE_ONLY` 和 `VA_EXPORT_SURFACE_SEPARATE_LAYERS`。外部生产者负责在 VA 读取前同步写入。不能将已有解码参考帧、活动的视频处理目标或外部分配的表面改作此类输入池。

## 位图字幕与 HDR

同一个 VA 连接允许三个视频处理上下文，支持把转色、缩放和字幕叠加分开执行。额外图像槽只在使用时分配像素存储。直接指定 `tonemap_vaapi`、`scale_vaapi` 和可选的 `overlay_vaapi`，四部 HDR10 片源分别开关 PGS 字幕共 768 帧通过独立解码。服务器自动点播仍可能使用 CPU 转色。

`overlay_vaapi` 支持将全画幅 BGRA 字幕叠加到有限范围的 BT.601、BT.709、HDR10 或 HLG P010 视频上。字幕使用输出画面的色彩空间。没有颜色标记的普通 SDR 视频默认按 BT.709 混合。保留 HDR10 或 HLG 时，应用需明确标出 BT.2020 原色、非恒定亮度矩阵、相应的 PQ 或 HLG 曲线和有限范围。GPU 按伽马 2.2 和 203 尼特参考白转换字幕颜色，在相应的 HDR 编码值上按透明度混合。驱动上传字幕时跳过上下两端的空白行，并清除上一张字幕留下的像素。主视频帧可留在 GPU 上继续编码。

画布从左上角铺满目标，暂不支持任意位置的输出矩形、文字排版或跨设备输入。字幕和视频的显示宽高比不同时，应先按片源准备合适的画布，避免字形变形。

[字幕回归测试](../tests/gpup/verify-overlay.sh)会检查 NV12 和 P010 的透明区域、字幕移动后旧区域的清除、P010 低六位及 HDR 字幕颜色。它还会比较 HEVC 在 `async_depth` 为 1、2 和 4 时的输出。

## OpenCL 与视频帧共享

[Intel VA 共享接口](https://registry.khronos.org/OpenCL/extensions/intel/cl_intel_va_api_media_sharing.txt)的只读实验支持同一驱动实例中的设备选择、平面导入、获取、释放和图像属性查询。Y 与 UV 视图复用同一个 DMA-BUF 绑定。导入期间必须保持 VA 显示连接和对应表面有效。显式请求 `clEnqueueCopyImageToBuffer` 时，由 GPU [读取 Tile4](../native/gpup/tile.cl) 并写入线性缓冲区。仅限四字节对齐的区域。9 组共 160 帧的两平面均匹配软件参考。此处显式复制用于检查像素，不能称为整条计算链零拷贝。

### 用 Intel 编译器运行应用提交的程序

v0.1.1 起支持部分 OpenCL C 1.2 程序。升级前请为使用 OpenCL 转色的进程准备 Intel 编译器。图形和普通 VA-API 编解码不需要运行时编译器。

应用调用 `clBuildProgram` 时，驱动启动一次 [Intel ocloc](https://github.com/intel/compute-runtime/releases/tag/26.44.40734.8)，提交源代码和支持的编译选项。编译完成后，驱动读取 Xe 二进制中的内核、参数布局和资源需求，在应用自己的 GPU 上下文中提交任务。编译器不接收视频帧。驱动不再按源码摘要选择固定的色调映射算法。

使用上文构建时的 ocloc 和 IGC 版本。下面假定将 Intel 软件包解压到 `/opt/gpup/compiler` 并保留包内目录结构。按实际安装位置调整。只给需要它的应用设置这些变量。

```bash
export GPUP_OCLOC=/opt/gpup/compiler/usr/bin/ocloc-26.44.1
export GPUP_OCLOC_LIBDIR=/opt/gpup/compiler/usr/lib/x86_64-linux-gnu:/opt/gpup/compiler/usr/local/lib
export GPUP_CL_CACHE_DIR="$HOME/.cache/gpup-ocloc"
install -d -m 700 "$GPUP_CL_CACHE_DIR"
```

- `GPUP_OCLOC` 须指向可执行文件的绝对路径。缺少编译器时，设备查询返回 `CL_DEVICE_COMPILER_AVAILABLE=CL_FALSE`，源码构建返回 `CL_COMPILER_NOT_AVAILABLE`。内置计算操作仍可执行。
- `GPUP_OCLOC_LIBDIR` 只影响编译器子进程。系统已能找到其依赖时可省略。不要把编译器的 glibc 库路径加进 musl 应用。
- `TMPDIR` 应指向可写磁盘目录。编译临时目录权限为 0700，正常返回时清除。可选的 `GPUP_CL_CACHE_DIR` 必须已存在，由进程用户拥有且权限为 0700。建议给服务单独设置缓存目录。驱动向 Intel 编译器请求 64 MiB 缓存上限。缓存目录不符合检查条件时跳过缓存。
- 用 `GPUP_TRACE_CL=1` 检查编译耗时和执行计数。程序构建失败时可查询 `CL_PROGRAM_BUILD_LOG`。只对可信应用和可信源代码启用。请勿注册为全局 ICD。

### 验证与边界

在可写的私有磁盘目录中，按上面设置编译环境和 `TMPDIR`。将待测的 `gpup.so` 链接到该目录，并通过系统 OpenCL 加载器运行[数值测试](../tests/gpup/cl-source.py)。

```bash
ln -s /opt/gpup/lib/gpup.so ./gpup.so
LD_LIBRARY_PATH=/opt/gpup/lib python3 -B /path/to/tests/gpup/cl-source.py
```

- 支持普通缓冲区、标量、静态局部内存、部分原子操作与屏障，以及一到三维工作组。各维局部大小须为 2 的幂并整除全局大小。每个程序最多 16 个内核，每个内核最多 24 个参数。执行队列同步完成。
- 视频写入需要 `GPUP_MEDIA_ICD=1` 和同一 VA 驱动实例。实测路径是同尺寸 P010 双平面读入、NV12 双平面写出。色调映射可直接访问 VA 表面。内联采样器限未归一化坐标、最近邻和边缘钳制。
- 驱动只处理已支持的 Xe-LPG 指令布局和 `.ze_info` 元数据。不支持动态局部内存、任意可写图像、用户提供的二进制和完整 OpenCL API。部分调度表项为空，未通过 OpenCL 一致性认证。
