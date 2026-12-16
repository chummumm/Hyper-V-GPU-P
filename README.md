# Mesa Hyper-V GPU-P

让 Hyper-V 的 Linux 客机通过 GPU-P 使用 Intel 核显。当前主要验证平台是 Debian 13 x86-64 客机和 Windows 11 宿主，核显为 Intel Arrow Lake `8086:7D67`。

[English overview](docs/README.en.md) · [中文构建与使用说明](docs/BUILD.zh-CN.md) · [验证范围](docs/VALIDATION.zh-CN.md) · [许可证与上游来源](NOTICE.md)

**原生实验驱动**　[单模块、六个节点的分工与并发测试、四种硬解、GPU 缩放、PGS 字幕合成、HDR10 保留与转 SDR、H.264、HEVC 与 AV1 帧间硬编码和平均码率控制、跨进程同步、OpenCL 内置计算与 Vulkan 离屏测试](docs/NATIVE.zh-CN.md)。该目标独立于下图的默认 Mesa 路径。在已验证的 7D67 平台上，FFmpeg 硬件转码和离屏图像操作无需加载 D3D12、DXCore 或 Intel 的 libwsl_compute_helper。[Mesa Iris 实验路径](docs/IRIS.zh-CN.md)在 Debian 13 的 Wayland 会话下验证了核显合成、WebGL 2、视频硬解和 WebGPU 兼容模式。日常桌面仍建议使用已验证的原有环境。

```mermaid
flowchart LR
    A["Linux 应用"] -->|"Vulkan / OpenGL / VA-API"| B["一个 Mesa 系统驱动<br/>Dozen / Gallium D3D12"]
    A -->|"libva / GBM"| C["dxgdrm<br/>DRM 渲染节点与 PRIME 缓冲区"]
    B <-->|"共享缓冲区标识"| C
    B --> D["D3D12 / DXCore 用户态运行时"]
    D --> E["dxgkrnl /dev/dxg"]
    E --> F["Hyper-V GPU-P 与 Windows Intel 驱动"]
    F --> G["Intel 核显"]
```

- **图形**支持 Mesa Dozen 的 Vulkan 和 Gallium D3D12 的 OpenGL。包括 Arrow Lake 上的显式资源堆、MSAA 深度模板和其他兼容性修正。
- **视频**通过 VA-API 硬解和硬编。P010 缩小按实际画幅计算每轴滤波参数，2 倍缩小保留专用快速路径。NV12 的部分字幕合成直接在 GPU 纹理上处理。
- **浏览器**通过 `gpup-wayland` 启动离屏 Weston 会话。符合条件的 NV12/P010 解码表面可在 Mesa GL 中直接读取，省去视频帧搬回 CPU 再上传的步骤。
- **Plex** 可以在转码进程内加载与 Chromium、FFmpeg 相同的 Mesa 文件。转码进程仍使用与其 libc 匹配的 VA、DRM 等依赖。公开树包含驱动、接口适配和本地生成色调映射程序的工具。

## 驱动由哪些部分组成

系统上的 Vulkan、OpenGL 和 VA-API 可以加载同一个 `libgallium` 文件。Dozen 和 Gallium 共用 DXCore 工厂函数的加载逻辑，仍各自管理设备和队列。GLVND、Vulkan Loader 和 libva 保留各自的标准入口。

应用调用图形或视频 API。D3D12 和 DXCore 在调用进程里打开 `/dev/dxg`，因此进程的文件描述符中会出现这个节点。应用无需自己实现 DXG 协议。Linux 侧的设备发现和帧共享还会用到 `/dev/dri/renderD*`。这两个节点职责独立，渲染命令无需先通过 DRM 再转发给 DXG。单 GPU 配置下通常只有一个对应的 DRM 渲染节点。

| 构建产物 | 职责 |
| --- | --- |
| `dxgkrnl.ko` | 提供 `/dev/dxg` 和 Hyper-V 通道。本仓库提供微软上游源码的补丁及 Debian 6.12 构建步骤 |
| `dxgdrm.ko` | 提供 DRM 渲染节点和 PRIME 缓冲区 |
| `libgallium-*.so` | 同时提供 Vulkan ICD、OpenGL DRI 和 VA-API。ICD 清单及 VA 驱动链接指向同一文件 |
| Wayland 和 DXCore 辅助库 | 管理进程内的共享纹理、同步和提交时的映射生命周期 |

默认构建 `unified` 即可。在验证过的 glibc 和 Plex 的 musl 环境中，VA 驱动链接可以指向同一份 `libgallium`。驱动支持运行时分配线程局部存储，按需加载 X11 符号。各进程仍有各自的设备、队列和同步状态。仅需无窗口视频功能时，可选 `video` 裁剪构建。

详见 [DXG 查询修复与内核模块构建](docs/DXG.zh-CN.md)。全局功能查询通过全局通道发送，特定可选探测的预期失败保留返回码并改用调试日志。

## 源码目录

| 目录 | 内容 |
| --- | --- |
| `kernel/` | `dxgdrm` 源码、用户态 ABI、`dxgkrnl` 补丁及两个模块的 DKMS 定义 |
| `mesa/` | 固定 Mesa 版本的补丁、HLSL 和本地 OpenCL 程序打包工具 |
| `compat/` | Wayland/GBM、DRM 设备识别、libva 加载和服务进程适配 |
| `scripts/` | 应用补丁、构建 Mesa、编译 Wayland 辅助库和重生成 DXIL |
| `docs/` | 构建、验证与已知限制 |

这是实验性驱动。构建和测试前需要已分配的 GPU-P 设备、可用的 `dxgkrnl` 和与设备对应的 Microsoft/Intel 用户态运行时。厂商二进制、应用专用的 OpenCL 生成表及预编译安装包由使用环境自行准备。支持范围见[验证说明](docs/VALIDATION.zh-CN.md)。
