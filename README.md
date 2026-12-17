# Hyper-V GPU-P

在 Hyper-V 的 Linux 客机中使用 Intel 核显，运行 OpenGL、Vulkan 和 VA-API 应用。已在 Windows 11 宿主、Intel Arrow Lake-S 核显（`8086:7D67`）和 Debian 13 amd64 客机上验证。客机须已分配对应的 GPU 分区。

[下载发行包](https://github.com/chummumm/Hyper-V-GPU-P/releases/latest) · [安装与内核构建](docs/NATIVE.zh-CN.md) · [用户态构建与应用配置](docs/IRIS.zh-CN.md) · [验证结果和限制](docs/VALIDATION.zh-CN.md) · [English](docs/README.en.md)

v0.6.0 在同一 VA 连接内共享解码、画面处理和编码的 GPU 映射。H.264 和 HEVC 最多可排队解码 4 帧。使用固定量化参数时，两者最多可排队编码 2 帧。重复上传同一张位图字幕时，驱动可以复用纹理。[工作方式](docs/NATIVE.zh-CN.md#视频流水线) · [实测结果与限制](docs/VALIDATION.zh-CN.md#v060-多帧队列与显存复用)

从 v0.5.0 升级时，一起更新 `gpup.so` 和它的全部硬链接。保留 `gpup.ko`、应用和启动设置。当前[硬件后端](docs/BACKENDS.zh-CN.md)只支持 Intel `8086:7D67` 单适配器。

驱动在这款核显上提供 Vulkan 1.2。VA-API 可在一次请求中组合裁剪、旋转、镜像、缩放、位深转换、HLG 或 HDR10 转 SDR 和位图字幕。独立工具 `gpup-video dolby-sdr` 还可利用单层 Dolby Vision 的动态元数据，已验证 Profile 8.1。[支持范围](docs/NATIVE.zh-CN.md#gpu-缩放和-hdr10-转-sdr) · [升级方法](docs/NATIVE.zh-CN.md#安装发行包)

## 驱动结构

| 组件 | 作用 |
| --- | --- |
| `gpup.ko` | 管理 Hyper-V 通信、GPU 内存和同步，提供 DRM 设备 `cardN` 与 `renderD*` |
| `gpup.so` | 集成 Mesa 26.3.2 的 Iris、ANV、GBM 后端、VA-API 和[OpenCL C 编译与媒体共享](docs/NATIVE.zh-CN.md#opencl-与视频帧共享) |
| 配套库和清单 | 让 EGL、GLX、GBM、Vulkan 和 libva 找到同一份驱动 |

应用通过各自的标准接口使用核显。在单 GPU 客机上，应用通常打开 `/dev/dri/renderD128`。发行包里的 `gpup_drv_video.so`、`gpup_gbm.so` 和 `libgallium-26.3.2.so` 都是 `gpup.so` 的硬链接，只占一份驱动空间。

## 从哪里开始

1. 按[安装指南](docs/NATIVE.zh-CN.md#安装发行包)核对内核版本、模块签名和设备权限。预编译模块仅适用于标明的内核。
2. 用 `gpup-video info` 查看视频能力。H.264、HEVC、VP9 和 AV1 均有硬件解码与编码路径，位深、尺寸和参考帧范围见[验证表](docs/VALIDATION.zh-CN.md#编解码与应用边界)。
3. 已有 Wayland 会话时可直接启动应用。无桌面的客机可用 `gpup-wayland` 启动临时 Weston 会话。[应用指南](docs/IRIS.zh-CN.md)列出了 Chromium、FFmpeg、Plex 和 Vulkan 的用法。

v0.1.1 起支持部分 OpenCL C 程序。升级使用 OpenCL 转色的服务前，请按[编译器配置](docs/NATIVE.zh-CN.md#opencl-与视频帧共享)准备 Intel ocloc 和 IGC。

这是面向特定硬件的实验驱动。宿主显卡驱动变化可能影响命令提交。Vulkan 1.2 未做一致性认证。纯无头 Chromium 的能力取决于浏览器构建，WebGPU Core 已在离屏 Wayland 下验证。

许可证和上游来源见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE.md)。
