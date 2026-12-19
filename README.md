# Hyper-V GPU-P

在 Hyper-V 的 Linux 客机中使用 Intel 核显，运行 OpenGL、Vulkan 和 VA-API 应用。已在 Windows 11 宿主、Intel Arrow Lake-S 核显（`8086:7D67`）和 Debian 13 amd64 客机上验证。客机须已分配对应的 GPU 分区。

[下载发行包](https://github.com/chummumm/Hyper-V-GPU-P/releases/latest) · [安装与内核构建](docs/NATIVE.zh-CN.md) · [用户态构建与应用配置](docs/IRIS.zh-CN.md) · [验证结果和限制](docs/VALIDATION.zh-CN.md) · [English](docs/README.en.md)

**源码候选版 `0.10.0~xe1`** 在启动时自动匹配 [106 个 Intel 设备号](docs/BACKENDS.zh-CN.md)，涵盖 Xe-LP（含 N100）至 Xe3P。Lunar Lake、Panther Lake 和 Nova Lake 共 29 个设备号加入 [H.266 / VVC Main 10 硬解路径](docs/VVC.zh-CN.md)。新路径只通过离线验证。已发布的 v0.9.0 仍以 `8086:7D67` 为实机基线。

v0.9.0 支持原版 `htop` 的 GPU 占用率和累计执行时间。普通 `top` 可按 `Y` 查看指定进程的引擎时间、内存绑定和提交次数。按[监控指南](docs/MONITORING.zh-CN.md)配置界面。本版不再提供独立的 `gpup-top`。

本项目面向受控的单机与私有节点。驱动在设备初始化和首次使用对应引擎时探测能力，缓存结果。宿主 Intel 驱动和 WDDM 版本仅供诊断。提交时保留本地参数和设备失效检查。详见[部署与恢复](docs/PRODUCTION.zh-CN.md)、[接口契约](docs/UAPI.zh-CN.md)和[验证记录](docs/VALIDATION.zh-CN.md)。

请成套更新内核和用户态。v0.9.0 使用 DKMS 0.4.0，当前源码使用 0.5.0。每台客机只连接一个 GPU 分区。可选的 Rusticl 使用独立的 LLVM 运行库。

驱动在 `7D67` 上提供 Vulkan 1.3。VA-API 可在一次请求中组合裁剪、旋转、镜像、缩放、位深转换、HLG 或 HDR10 转 SDR 和位图字幕。独立工具 `gpup-video dolby-sdr` 还可利用单层 Dolby Vision 的动态元数据，已验证 Profile 8.1。[支持范围](docs/NATIVE.zh-CN.md#gpu-缩放和-hdr10-转-sdr) · [升级方法](docs/NATIVE.zh-CN.md#安装发行包)

## 驱动结构

| 组件 | 作用 |
| --- | --- |
| `gpup.ko` | 管理 Hyper-V 通信、GPU 内存和同步，提供 DRM 设备 `cardN` 与 `renderD*` |
| `gpup.so` | 集成 Mesa 26.3.2 的 Iris、ANV、GBM 后端、VA-API 和[OpenCL C 编译与媒体共享](docs/NATIVE.zh-CN.md#opencl-与视频帧共享) |
| 配套库和清单 | 让 EGL、GLX、GBM、Vulkan 和 libva 找到同一份驱动 |

应用通过各自的标准接口使用核显。在单 GPU 客机上，应用通常打开 `/dev/dri/renderD128`。发行包里的 `gpup_drv_video.so`、`gpup_gbm.so` 和 `libgallium-26.3.2.so` 都是 `gpup.so` 的硬链接，只占一份驱动空间。

## 从哪里开始

1. 按[安装指南](docs/NATIVE.zh-CN.md#安装发行包)核对内核版本、模块签名和设备权限。预编译模块仅适用于标明的内核。
2. 安装 Debian 包后用 `gpup-run gpup-video info` 查看视频能力。`7D67` 的 H.264、HEVC、VP9 和 AV1 均有硬件解码与编码路径，位深、尺寸和参考帧范围见[验证表](docs/VALIDATION.zh-CN.md#编解码与应用边界)。
3. 已有 Wayland 会话时可直接启动应用。无桌面的客机可用 `gpup-wayland` 启动临时 Weston 会话。[应用指南](docs/IRIS.zh-CN.md)列出了 Chromium、FFmpeg、Plex 和 Vulkan 的用法。

v0.1.1 起支持部分 OpenCL C 程序。升级使用 OpenCL 转色的服务前，请按[编译器配置](docs/NATIVE.zh-CN.md#opencl-与视频帧共享)准备 Intel ocloc 和 IGC。

这是面向特定硬件的实验驱动。宿主显卡驱动变化可能影响命令提交。Vulkan 1.3 未做一致性认证。纯无头 Chromium 的能力取决于浏览器构建，WebGPU Core 已在离屏 Wayland 下验证。

许可证和上游来源见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE.md)。
