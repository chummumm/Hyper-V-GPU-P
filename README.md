# Mesa Hyper-V GPU-P

让 Hyper-V 的 Linux 客机通过 GPU-P 使用 Intel 核显。当前主要验证平台是 Debian 13 x86-64 客机和 Windows 11 宿主，核显为 Intel Arrow Lake `8086:7D67`。

[English overview](docs/README.en.md) · [中文构建与使用说明](docs/BUILD.zh-CN.md) · [验证范围](docs/VALIDATION.zh-CN.md) · [许可证与上游来源](NOTICE.md)

```mermaid
flowchart LR
    A["Linux 应用<br/>Vulkan / OpenGL / VA-API"] --> B["Mesa<br/>Dozen / Gallium D3D12"]
    A --> C["dxgdrm<br/>DRM 渲染节点与 PRIME 缓冲区"]
    B --> D["D3D12 / DXCore 用户态运行时"]
    D --> E["dxgkrnl /dev/dxg"]
    E --> F["Hyper-V GPU-P 与 Windows Intel 驱动"]
    F --> G["Intel 核显"]
```

- **图形**支持 Mesa Dozen 的 Vulkan 和 Gallium D3D12 的 OpenGL。包括 Arrow Lake 上的显式资源堆、MSAA 深度模板和其他兼容性修正。
- **视频**通过 VA-API 硬解和硬编。P010 缩小按实际画幅计算每轴滤波参数，2 倍缩小保留专用快速路径。NV12 的部分字幕合成直接在 GPU 纹理上处理。
- **浏览器**通过 `gpup-wayland` 启动离屏 Weston 会话。符合条件的 NV12/P010 解码表面可在 Mesa GL 中直接读取，省去视频帧搬回 CPU 再上传的步骤。
- **Plex** 可在同一转码进程使用与其 libc ABI 匹配的 VA 和 Mesa 库。公开树包含驱动、接口适配和本地生成色调映射程序的工具。

## 驱动由哪些部分组成

同一块核显有两个内核模块。进程用 `dxgkrnl` 提交工作，用 `dxgdrm` 分配和共享 DRM 缓冲区。两者可以同时加载，单 GPU 配置下只需一个对应的 `renderD*` 节点。

| 构建产物 | 职责 |
| --- | --- |
| `dxgkrnl.ko` | 提供 `/dev/dxg` 和 Hyper-V 通道。本仓库提供微软上游源码的补丁及 Debian 6.12 构建步骤 |
| `dxgdrm.ko` | 提供 DRM 渲染节点和 PRIME 缓冲区 |
| `libvulkan_dzn.so` | Mesa Dozen Vulkan 驱动 |
| `libgallium-*.so` | 系统 OpenGL 和 VA-API 共用的 Gallium D3D12 驱动，GLX、EGL、VA 通过各自入口访问 |
| 专用 VA-API 库 | 可选。按 Plex 等应用的运行库 ABI 单独构建视频驱动 |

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
