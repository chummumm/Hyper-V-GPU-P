# Hyper-V GPU-P

在 Hyper-V 的 Linux 客机中使用 Intel 核显，运行 OpenGL、Vulkan 和 VA-API 应用。已在 Windows 11 宿主、Intel Arrow Lake-S 核显（`8086:7D67`）和 Debian 13 amd64 客机上验证。客机须已分配对应的 GPU 分区。

[下载发行包](https://github.com/chummumm/Hyper-V-GPU-P/releases/latest) · [安装与内核构建](docs/NATIVE.zh-CN.md) · [用户态构建与应用配置](docs/IRIS.zh-CN.md) · [验证结果和限制](docs/VALIDATION.zh-CN.md) · [English](docs/README.en.md)

**v0.12.0** 在 `7D67` 上实测 Vulkan 1.4。旧版 Vulkan 扩展可以申请低优先级队列，4× MSAA 渲染保留 Tile64。多个 Vulkan 设备各自管理地址空间。GBM 可以在同一个设备上处理视频和创建图形窗口，Rusticl 内置匹配的 Mesa 数学函数库。详见[图形能力及限制](docs/IRIS.zh-CN.md#图形能力及限制)。

驱动在启动时自动匹配 [106 个 Intel 设备号](docs/BACKENDS.zh-CN.md)，涵盖 Xe-LP（含 N100）至 Xe3P。Lunar Lake、Panther Lake 和 Nova Lake 共 29 个设备号包含 [H.266 / VVC Main 10 硬解路径](docs/VVC.zh-CN.md)。实机验证范围为 `8086:7D67`。其他设备与 H.266 仅通过离线验证。

支持原版 `htop` 的 GPU 占用率和累计执行时间。普通 `top` 可按 `Y` 查看指定进程的引擎时间、内存绑定和提交次数。按[监控指南](docs/MONITORING.zh-CN.md)配置界面。

本项目面向受控的单机与私有节点。驱动在设备初始化和首次使用对应引擎时探测能力，缓存结果。宿主 Intel 驱动和 WDDM 版本仅供诊断。提交时保留本地参数和设备失效检查。详见[部署与恢复](docs/PRODUCTION.zh-CN.md)、[接口契约](docs/UAPI.zh-CN.md)和[验证记录](docs/VALIDATION.zh-CN.md)。

## 安装

每台客机连接一个 GPU 分区。Debian 13 amd64 只需下载[一个完整安装包](https://github.com/chummumm/Hyper-V-GPU-P/releases/download/v0.12.0/hyperv-gpup_0.12.0_amd64.deb)和[校验文件](https://github.com/chummumm/Hyper-V-GPU-P/releases/download/v0.12.0/SHA256SUMS)。在下载目录中执行以下命令。

```bash
sha256sum -c SHA256SUMS
sudo apt install ./hyperv-gpup_0.12.0_amd64.deb "linux-headers-$(uname -r)"
```

包内含 `gpup` 内核模块源码、统一图形和视频驱动、Rusticl 与私有 LLVM 运行库、Intel ocloc 和 IGC、musl 接口库及启动工具。APT 自动安装 Debian 依赖，DKMS 为本机内核编译和签名。驱动包版本为 `0.12.0`，内核模块版本为 `0.6.0`。`linux-headers-amd64` 让头文件随 Debian 标准内核更新。

首次加载、升级和 Secure Boot 请看[安装指南](docs/NATIVE.zh-CN.md#安装发行包)。安装器保留正在使用的内核模块。

VA-API 可在一次请求中组合裁剪、旋转、镜像、缩放、位深转换、HLG 或 HDR10 转 SDR 和位图字幕。独立工具 `gpup-video dolby-sdr` 还可利用单层 Dolby Vision 的动态元数据，已验证 Profile 8.1。[支持范围](docs/NATIVE.zh-CN.md#gpu-缩放和-hdr10-转-sdr) · [升级方法](docs/NATIVE.zh-CN.md#安装发行包)

## 驱动结构

| 组件 | 作用 |
| --- | --- |
| `gpup.ko` | 管理 Hyper-V 通信、GPU 内存和同步，提供 DRM 设备 `cardN` 与 `renderD*` |
| `gpup.so` | 集成 Mesa 26.3.2 的 Iris、ANV、GBM 后端、VA-API 和[OpenCL C 编译与媒体共享](docs/NATIVE.zh-CN.md#opencl-与视频帧共享) |
| 配套库和清单 | 让 EGL、GLX、GBM、Vulkan 和 libva 找到同一份驱动 |

应用通过各自的标准接口使用核显。在单 GPU 客机上，应用通常打开 `/dev/dri/renderD128`。发行包里的 `gpup_drv_video.so`、`gpup_gbm.so` 和 `libgallium-26.3.2.so` 都是 `gpup.so` 的硬链接，只占一份驱动空间。

## 从哪里开始

1. 首次安装并确认模块签名后执行 `sudo modprobe gpup`。升级时先确认设备空闲，按[升级说明](docs/PRODUCTION.zh-CN.md#安装-debian-包)切换。
2. 运行 `gpup-probe --report /dev/dri/renderD128` 核对设备与队列，运行 `gpup-video info` 查看视频能力。`7D67` 支持部分 H.264、HEVC、VP9 和 AV1 硬件解码与编码组合。详情见[验证表](docs/VALIDATION.zh-CN.md#编解码与应用边界)。
3. 无桌面时，普通用户可以用 `gpup-wayland chromium` 启动临时 Weston 会话。`gpup-run` 选择图形、视频和媒体 OpenCL 环境，`gpup-rusticl` 选择通用计算环境。两个入口随包安装。[应用指南](docs/IRIS.zh-CN.md)列出 Chromium、FFmpeg、Plex 和 Vulkan 的用法。

这是面向特定硬件的实验驱动。宿主显卡驱动变化可能影响命令提交。Vulkan 仅通过选定的 CTS 用例，尚未获得一致性认证。纯无头 Chromium 的能力取决于浏览器构建，WebGPU Core 已在离屏 Wayland 下验证。

许可证和上游来源见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE.md)。
