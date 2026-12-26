# H.266 / VVC 硬件解码

从 v0.10.0 起，驱动在 VA-API 上提供 `VAProfileVVCMain10` 的 `VAEntrypointVLD` 入口。解码命令已用 FFmpeg 的真实参数离线回放。**尚未在 VVCP 硬件上验证输出画面或稳定性。** 驱动没有 H.266 编码入口。

## 设备与客户端

- [Intel 功能表](https://github.com/intel/media-driver/blob/intel-media-26.3.5/README.md#L134-L135)将 Lunar Lake、Panther Lake 和 Nova Lake 列为 VVC 8 位及 10 位解码平台。[Wildcat Lake 有单独的禁用分支](https://github.com/intel/media-driver/blob/intel-media-26.3.5/media_softlet/linux/xe3_lpm/ddi/media_sku_wa_ptl.cpp#L245-L253)。驱动按[具体平台](BACKENDS.zh-CN.md)识别，不能只看 Xe 代数。Arrow Lake-S `7D67` 和 N100 没有这条硬解路径。
- 应用必须能解析 H.266 并向 VA-API 提交 VVC 参数。测试使用 libva 2.22 的 [VA VVC 结构](https://github.com/intel/libva/blob/2.22.0/va/va_dec_vvc.h)和 FFmpeg 9.1 的 [VA-API VVC 客户端](https://github.com/FFmpeg/FFmpeg/blob/master/libavcodec/vaapi_vvc.c)。FFmpeg 7.1.6 构建保留原有视频格式。升级驱动不会为 Plex、Chromium 或旧 FFmpeg 增加解析器。
- 当前路径处理单层 Main 10、4:2:0、8 位 NV12 或 10 位 P010。可见尺寸上限为 3840×2160，解码命令中的图像宽高以 8 为粒度，最多 64 个完整 slice、440 个 tile。单帧压缩数据合计至多 4 MiB 减 4 KiB。超限、缺失参数、未支持的格式按错误返回。未覆盖多层、4:2:2、4:4:4 和 12 位。

## 如何使用

```bash
accelp-probe --report /dev/dri/renderD128
accelp-run accelp-video info
```

应同时看到 `compatible_kernel=true`、`codecs.vvc_decode=true` 和 `VAProfileVVCMain10 : VAEntrypointVLD`。报告查询不会试着解码。若 FFmpeg 不在默认工具路径，指定含 `ffmpeg` 的目录。以下命令只处理视频并将解码后的原始帧写入新文件。

```bash
GPUP_TOOLS=/path/to/ffmpeg-build accelp-video decode input-8bit.vvc output.nv12
GPUP_TOOLS=/path/to/ffmpeg-build accelp-video decode10 input-10bit.vvc output.p010
```

`decode` 和 `decode10` 会将结果下载到内存，适合验收。要在 GPU 上继续处理，应把 VA 帧交给兼容的 VPP 或其他格式编码器。VVC 输入到其他格式输出的完整转码链仍需实机验证。

## 命令与状态

[VA 入口](../native/gpup/driver.c)按当前解码上下文管理参数和表面。[VVCP 实现](../native/gpup/vvc.h)解析图像、子图、tile 和 slice 布局，生成地址、参考图像、加权预测、ALF、LMCS 和量化矩阵命令。仅使用已绑定表面与当前队列的内存地址。参考图像按表面和 POC 检查，显式标记为不可用的随机访问参考按硬件格式处理。

VVC 使用一个解码槽。提交成功才切换参数集并登记当前图像的参考几何。下一帧复用前要检查完成值和保护标记。更换码流需要独立的上下文。离线回放的分辨率变化用每条流最大编码宽高分配共享池，实际客户端如需中途重建上下文，须另外验证跨上下文的参考管理。

## 离线回归

先准备[内核源码和媒体构建环境](NATIVE.zh-CN.md#构建)，在本地磁盘设置私有的 `TMPDIR`。测试不联网，也不打开渲染节点。另行准备以下输入。

| 输入 | 校验与用途 |
| --- | --- |
| [FFmpeg 9.1 源码](https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz) | SHA-256 `1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433` |
| [Intel media-driver 26.3.5](https://github.com/intel/media-driver/releases/tag/intel-media-26.3.5) | 可选。核对三代 VVCP 命令头、长度与上游结构布局，并按位检查回放时写入的保留字段 |
| [30 条样本清单及摘要](../tests/gpup/vvc.sha256) | 将文件放在同一目录。`Hierarchical.bit` 和两个 `.vvc` 文件来自 [FATE vvc](https://fate-suite.ffmpeg.org/vvc/)，其余来自 [FATE vvc-conformance](https://fate-suite.ffmpeg.org/vvc-conformance/) |
| [VVenC 1.14.0](https://github.com/fraunhoferhhi/vvenc/releases/tag/v1.14.0) | 可选。配合带 `lavfi` 的完整 FFmpeg 在本地生成 8 位和 10 位两条 4K 测试流，仅用于测试 |

```bash
export FFMPEG_SRC=/path/to/ffmpeg-9.1
export FFMPEG_BUILD=/path/to/new-ffmpeg-build
export VVC_SAMPLES=/path/to/fate-inputs
export INTEL_MEDIA_SRC=/path/to/intel-media-26.3.5
root=$PWD
mkdir "$FFMPEG_BUILD"
(cd "$FFMPEG_BUILD" && bash "$root/scripts/build-gpup-ffmpeg.sh" "$FFMPEG_SRC")

# 可选。无 4K 样本时省略下面两行
export GPUP_VVC_UHD=/path/to/new-uhd-fixtures
tests/gpup/generate-vvc-uhd.sh /usr/bin/ffmpeg /path/to/vvencapp "$GPUP_VVC_UHD"

GPUP_TEST_MEDIA=1 tests/gpup/ci.sh
tests/gpup/verify-vvc.sh --reference "$FFMPEG_BUILD/ffmpeg" "$VVC_SAMPLES"
```

[捕获程序](../tests/gpup/vvc-ffmpeg.c)保留 FFmpeg 的解析、参考帧管理和 VA 参数生成，用内存记录代替真实设备。[回放测试](../tests/gpup/xe-vvc.c)在三套命令生成器上运行 VA 帧处理和提交检查，仅模拟设备应答。`--reference` 单独进行软件解码，核对可见画面数量。两种检查都不能证明硬件输出正确。

## 实机逐帧核验

选择已分配目标核显的专用客机，先确认驱动已成套加载。保留上面的环境变量，将 `--reference` 换成实际节点。该命令会运行 GPU 负载。

```bash
tests/gpup/verify-vvc.sh /dev/dri/renderD128 "$FFMPEG_BUILD/ffmpeg" "$VVC_SAMPLES"
```

[对照脚本](../tests/gpup/verify-vvc.sh)要求硬件分支返回 VA 表面，显式下载为与参考相同的像素格式，逐帧比较字节数和 SHA-256。客户端回落到软件时无法通过硬件下载步骤。还需单独核查设备丢失、异常色块、宿主重置和实时吞吐。
