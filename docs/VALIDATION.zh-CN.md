# 验证范围与限制

## v0.3.0 图形与视频

测试环境为两台 Debian 13 amd64 客机，宿主分配 Intel Arrow Lake-S 核显。以下数字只描述本次测试。

- 两台均使用安装目录和系统 ICD 清单分别运行 [Vulkan 1.2 测试](../tests/gpup/check-vulkan12.c)。每次执行 16 轮队列提交、主机信号与等待、查询池重置和时间戳读回，时间线终值为 32。用户地址导入查询返回不支持。Wayland 窗口以 320×240、800×600 和 1280×720 各绘制 60 帧。没有运行完整的 Vulkan CTS。
- 两台均通过 OpenGL 三角形像素检查，Chromium 在离屏 Wayland 下识别 Intel WebGL。每台采样 200 个动画回调间隔，分别有 5 个与 10 个超过 25 毫秒。浏览器仍偶有长帧。
- [视频处理组合](../tests/gpup/check-vpp.c)每台 124 帧，各抽查 10,168,992 个分量，最大偏差为零。保留前版的取样范围限制。另以 [HLG 样本](../tests/gpup/pq-samples.sh)验证 640×360 原尺寸、缩至 320×180 和 3840×2160 缩至 1920×1080。转为有限范围 BT.709 NV12 后，亮度和色度相对双精度参考的最大偏差均为 1 个码值。保留 HLG 的 P010 字幕测试通过。
- 使用 Debian 的完整 FFmpeg 7.1.6，H.264、HEVC、VP9 和 AV1 各转码并独立解码 24 帧。HLG 转 320×180 H.264 的 12 帧均带 BT.709 标记。另用原版 Plex Transcoder 显式指定 `scale_vaapi`，4 帧 HLG 和 48 帧 Profile 8.1 的 HDR10 基础层均转成 1080p H.264，视频帧下载计数为零。未验证 Plex 自动点播时的滤镜选择。
- [单层 Dolby Vision 验证](../tests/gpup/verify-dolby.sh)使用三段本地 Profile 8.1 视频，各 48 帧。1280 宽动态转色结果与软件解码、独立 libplacebo 输出逐帧比较，最低 PSNR 为 47.18 dB。固定峰值检测及抖动参数后，每段前三帧开关 RPU 均有可测差异。此对照用于检查 GPU 图像共享和转码结果，不能证明符合杜比参考显示器的色彩表现。
- 同一段约 12 秒、288 帧的 4K Profile 8.1 视频使用 `gpup-video dolby-sdr`，输出 1080p 和原尺寸 H.264 的 FFmpeg 速度分别为 1.33× 和 1.02×。两路均通过独立解码。另一次 48 帧 4K 输出仅为 0.78×。速度不包含启动前的元数据检查，不能保证实时播放。

可在目标客机指定 `VK_DRIVER_FILES=/opt/gpup/lib/gpup_icd.json` 运行编译好的 `./check-vulkan12`。用完整 FFmpeg、ffprobe 和带有明显动态映射效果的本地短片执行 `tests/gpup/verify-dolby.sh clip.mkv`。输入需有 3 到 120 个视频包，测试会在当前目录建立临时目录，完成后清理。请选用有足够空间的私有磁盘目录。

## v0.2.0 视频处理回归（历史版本）

- 两台客机均用已安装驱动运行 [check-vpp](../tests/gpup/check-vpp.c)。分别检查 96 张合成画面，以及同一上下文复用和销毁重建后的 4 张画面。每台抽查 8,200,800 个分量，最大偏差为零。测试跳过内部色块的插值过渡带，覆盖外边缘、字幕位置、两种位深、两种矩阵变换方向、PQ 转 SDR、四种方向和三种镜像状态。当时另检查非法裁剪与 HLG 转 SDR 被拒绝。
- [FFmpeg 回归](../tests/gpup/verify-scale.sh)中，四种 `transpose_vaapi` 模式与软件结果逐字节一致。320×192 NV12 原尺寸升至 P010 完全匹配。放大至 400×240 时，相对浮点参考的最大偏差为 3 个十位码值，平均绝对偏差 0.026。按 1/256 像素取样精度计算，最大偏差为 1。3840×2160 HDR10 转 1920×1080 BT.709 的三个平面最大偏差均为 1 个八位码值。
- [字幕回归](../tests/gpup/verify-overlay.sh)中，NV12 和 P010 的透明区域完全匹配，HEVC Main10 三种异步深度的码流一致。原版 Plex Transcoder 以 3840×1608 和 1920×804 转码带图形字幕的 HDR10 片段，另测一次跳转。部署前后共 408 帧通过独立解码，驱动报告视频帧下载为零。跳转片段没有字幕包。该测试未测量手机客户端等待时间。
- 两台均通过 OpenGL 像素读回、三种尺寸的 Vulkan 窗口绘制、Chromium 离屏 Wayland 的 Intel WebGL 识别和 OpenCL C 数值检查。动画回调仍偶有长帧。没有重新测量下列全部历史项目。

使用 `tests/gpup/build-tests.sh` 构建测试后，在含有待测 VA 驱动及其入口的目录内运行 `LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ./check-vpp`。缩放测试使用 `samples.sh`、`hevc-samples.sh` 和 `pq-samples.sh` 分别生成的三个目录。

## 先前的常驻驱动复测

两台 Debian 13 客机分别使用 6.12.118 和 6.12.121 系列内核。均使用同一份 Mesa 26.3.2 驱动，保留浏览器沙箱。以下结果覆盖本轮测试，不代表长期稳定性。

- Chrome for Testing 161.0.8219.4 Beta 在无显示服务器时通过四种格式硬解和三种格式硬编接硬解。两台均能在不设置专用库搜索环境变量的情况下硬解四个样片。测试指定了实际渲染节点。
- 系统 Chromium 156 在离屏 Wayland 下使用 Intel WebGPU Core。两台均通过网页计算、8 次纹理绘制、画布回读和四种格式硬解。
- 从网页取得结果后才打开 `chrome://gpu`。纯无头的网页在打开诊断页之前就没有取得 Core 适配器。改用[按库名加载的系统清单](IRIS.zh-CN.md#系统-vulkan-清单)后，两台诊断页均可枚举 Intel Vulkan，纯无头网页仍只能使用兼容级 WebGPU。
- 两台均完成 3 种分辨率的 Vulkan 窗口渲染以及每台 16 组 H.264、HEVC、VP9 和 AV1 的 MP4、MKV 编码与转码回读。媒体服务所在客机另有 5 段实片全部经 VA 硬解和 H.264 硬编，4 段使用 OpenCL 转色。独立解码器读回 1,498 个视频帧和对应音轨。

### 源码版 OpenCL 复测

在一台客机上使用同一份新构建的驱动完成以下测试。测试覆盖独立转码器进程，未覆盖各播放器的网络播放体验。

- [OpenCL C 数值测试](../tests/gpup/cl-source.py)逐项校验一维浮点运算、二维带偏移索引、三维索引各 4,096 个值。两次提交的局部及全局原子求和匹配 CPU 结果。缺失编译器、语法错误、错误选项和非法工作组均返回预期错误。
- 原版 Plex Transcoder 通过 Hable、Reinhard 和 Mobius，系统 FFmpeg 通过 Hable 和 Reinhard。相同片段经过 VA 硬解、缩放、OpenCL 转色、VA 硬编，七次共读回 552 帧 1920×802 H.264。解码器报告的视频帧下载次数均为零。
- 安装后再以服务账号独立运行 Plex Transcoder 两次，每次读回 120 帧，均有 5 个 IDR 和 115 个 P 帧。首次编译耗时 394 毫秒，同一程序复用编译器缓存时为 16 毫秒。该时间仅覆盖构建程序。
- OpenGL 4.6 兼容上下文绘制三角形并读回前景和背景像素。Vulkan 在 Wayland 窗口以 320×240、800×600 和 1280×720 各绘制 60 帧。Chromium WebGL 2 报告 Intel OpenGL ES 3.2。

### 编解码与应用边界

| 格式 | VA 硬解 | VA 硬编 | 网页端实测 |
| --- | --- | --- | --- |
| H.264 | 8 位逐行 4:2:0 | High，单参考帧 | 硬解和硬编 |
| HEVC | Main、Main 10 | Main、Main 10 | 硬解。两版浏览器 WebCodecs 均拒绝 hvc1 和 hev1 硬编 |
| VP9 | Profile 0、Profile 2 的 10 位样片 | Profile 0，8 位 | 8 位硬解和硬编 |
| AV1 | Profile 0，8 位和 10 位 | Profile 0，8 位和 10 位 | 8 位硬解和硬编 |

- Debian FFmpeg 7.1.6 和精简 FFmpeg 7.1.6 各做 6 组 720p 编码和回读。每组 24 帧，硬解和独立软件解码的有效图像逐字节一致。另有 36 帧 VP9 10 位输入，两套工具硬解均与软件一致。对同一份有损编码结果比较两种解码器，不能用来证明无损编码。
- HEVC Main 和 Main 10 分别测 CBR、AVBR。720p、24 fps、4 Mbps，每组 144 帧。CBR 两组平均约 4.00 和 4.02 Mbps。HEVC 编码限制见[原生说明](NATIVE.zh-CN.md#hevc-硬编码与回读)。Plex 服务经 VA 解码后重新编码为 Main 10，独立读回三段共 2,279 帧，其中两段仍带 BT.2020 和 PQ 标记。没有验证全部终端的 HDR 显示效果。
- 两个 H.264 输入在片头和跳转点共测 10 组 120 帧，VA 解码与软件输出一致。另对三个 MKV 分片会话检查时间戳与独立解码，共 816 帧。某个样本的 Opus 包头触发解析警告，软件视频编码对照也有，两个样本的音频包及解码后 PCM 摘要一致。
- FFmpeg 的 VP9 编码上下文按 64 像素对齐。实际可见尺寸与输入布局在收到图像参数后分别验证，不能假设二者相同。
- 纯无头和离屏 Wayland 都测试了网页端。浏览器选项见[运行说明](IRIS.zh-CN.md)。Linux Chromium 的 [VA 编码实现](https://github.com/chromium/chromium/blob/main/media/gpu/vaapi/vaapi_video_encode_accelerator.cc)与应用直接使用 FFmpeg 的能力不同。
- 离屏 Wayland 冷启动观察到 GPU 进程重启。两次故障位置都紧邻着色器缓冲区末尾。在 Iris 为指令预取保留映射后，原场景额外跑了 8 次，又用 4 个页面分别做了 3 次独立冷启动。后 12 次的首次内容切换最长帧为 29–50 ms，未再观察到 GPU 进程退出。结果只覆盖测试页面，宿主机复核独立进行。
