# Hyper-V Accel-P

在 Hyper-V Linux 客机中用一个驱动管理 Intel GPU 和 NPU 分区。GPU 提供 OpenGL、Vulkan 和 VA-API，NPU 通过 Level Zero 和 OpenVINO 执行推理。客户机需要预先获得对应分区。

**当前源码**使用 `accelp.ko` 0.7.0，已在 Debian 13 amd64 和 Arrow Lake-S 上验证 GPU `8086:7D67` 与 NPU `8086:AD1D` 同时工作。[NPU 入门和共享张量示例](docs/NPU.zh-CN.md)介绍应用侧零拷贝。NPU 接口仅适合可信测试环境。

[下载发行包](https://github.com/chummumm/Hyper-V-Accel-P/releases/latest) · [安装与内核构建](docs/NATIVE.zh-CN.md) · [用户态构建与应用配置](docs/IRIS.zh-CN.md) · [验证结果和限制](docs/VALIDATION.zh-CN.md) · [English](docs/README.en.md)

**v0.12.0** 在 `7D67` 上实测 Vulkan 1.4。旧版 Vulkan 扩展可以申请低优先级队列，4× MSAA 渲染保留 Tile64。多个 Vulkan 设备各自管理地址空间。GBM 可以在同一个设备上处理视频和创建图形窗口，Rusticl 内置匹配的 Mesa 数学函数库。详见[图形能力及限制](docs/IRIS.zh-CN.md#图形能力及限制)。

驱动在启动时自动匹配 [106 个 Intel 设备号](docs/BACKENDS.zh-CN.md)，涵盖 Xe-LP（含 N100）至 Xe3P。Lunar Lake、Panther Lake 和 Nova Lake 共 29 个设备号包含 [H.266 / VVC Main 10 硬解路径](docs/VVC.zh-CN.md)。GPU 实机验证范围为 `8086:7D67`。其他设备与 H.266 仅通过离线验证。

支持原版 `htop` 的 GPU 占用率和累计执行时间。普通 `top` 可按 `Y` 查看指定进程的引擎时间、内存绑定和提交次数。按[监控指南](docs/MONITORING.zh-CN.md)配置界面。

本项目面向受控的单机与私有节点。驱动在设备初始化和首次使用对应引擎时探测能力，缓存结果。宿主 Intel 驱动和 WDDM 版本仅供诊断。提交时保留本地参数和设备失效检查。详见[部署与恢复](docs/PRODUCTION.zh-CN.md)、[接口契约](docs/UAPI.zh-CN.md)和[验证记录](docs/VALIDATION.zh-CN.md)。

## 安装

- **开发版**请按[内核构建](docs/NATIVE.zh-CN.md#构建)或[完整打包](docs/PRODUCTION.zh-CN.md#构建与打包)操作。应用入口统一使用 `accelp-` 前缀。DRM 名称和 VA 驱动名改为 `accelp`，请同步升级内核模块与用户态，更新应用的启动命令和库路径。使用 `accelpctl status` 查看设备和计数。
- **已发布的 GPU 版 v0.12.0** 请使用[对应版本的安装说明](https://github.com/chummumm/Hyper-V-Accel-P/tree/v0.12.0#安装)。该版本不含 NPU 支持，命令仍使用旧名称。

## 驱动结构

| 组件 | 作用 |
| --- | --- |
| `accelp.ko` | 管理 VMBus、内存和同步，提供 GPU 的 `renderD*` 与 NPU 的 `accel*` 节点 |
| `accelp.so` | 集成 Mesa 26.3.2 的 Iris、ANV、GBM 后端、VA-API 和[OpenCL C 编译与媒体共享](docs/NATIVE.zh-CN.md#opencl-与视频帧共享) |
| 配套库和清单 | 让 EGL、GLX、GBM、Vulkan 和 libva 找到同一份驱动 |

应用通过各自的标准接口使用核显。在单 GPU 客机上，应用通常打开 `/dev/dri/renderD128`。发行包里的 `accelp_drv_video.so`、`accelp_gbm.so` 和 `libgallium-26.3.2.so` 都是 `accelp.so` 的硬链接，只占一份驱动空间。独立 Vulkan 清单为 `accelp_icd.json`，媒体 OpenCL 清单为 `accelp.icd`。Debian 包名 `hyperv-accelp`，DKMS 登记名 `accelp`，安装目录为 `/opt/accelp`。

## 安装开发版后

1. 首次安装并确认模块签名后执行 `sudo modprobe accelp`。升级时先确认设备空闲，按[升级说明](docs/PRODUCTION.zh-CN.md#安装-debian-包)切换。
2. 运行 `accelp-probe --report /dev/dri/renderD128` 核对设备与队列，运行 `accelp-video info` 查看视频能力。`7D67` 支持部分 H.264、HEVC、VP9 和 AV1 硬件解码与编码组合。详情见[验证表](docs/VALIDATION.zh-CN.md#编解码与应用边界)。
3. 无桌面时，普通用户可以用 `accelp-wayland chromium` 启动临时 Weston 会话。`accelp-run` 选择图形、视频和媒体 OpenCL 环境，`accelp-rusticl` 选择通用计算环境。两个入口随包安装。[应用指南](docs/IRIS.zh-CN.md)列出 Chromium、FFmpeg、Plex 和 Vulkan 的用法。

这是面向特定硬件的实验驱动。宿主显卡驱动变化可能影响命令提交。Vulkan 仅通过选定的 CTS 用例，尚未获得一致性认证。纯无头 Chromium 的能力取决于浏览器构建，WebGPU Core 已在离屏 Wayland 下验证。

许可证和上游来源见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE.md)。
