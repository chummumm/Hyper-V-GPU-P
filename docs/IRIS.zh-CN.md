# 在 GPU-P 上运行 Mesa Iris 与 Chromium

这条实验路径只验证了 Debian 13 x86-64、Intel Arrow Lake-S `8086:7D67` 和原生 `gpup.ko`。浏览器使用系统 EGL、GBM、Wayland 和 libva。驱动通过渲染节点完成图形与视频操作。当前无需升级系统 Mesa，也无需给网页合成或四种测试视频添加 `--ignore-gpu-blocklist`。需要编译带本项目改动的 Gallium。

## 工作原理

Mesa Iris 编译 OpenGL 着色器，生成渲染命令。新增的后端把 GEM 对象绑定到 Iris 指定的 GPU 虚拟地址，通过 GPU-P 提交并等待完成，再更新 DRM 同步对象。队列 0 执行绘图及计算，队列 2 用于复制。初始化会核对 DRM 驱动名、设备 ABI、绑定能力和实际适配器编号。设备信息复用了 Iris 的 i915 数据结构，内核请求由 gpup 处理。

- 这个接口没有提供 i915 的 HWCONFIG 表。这里为这款设备指定拓扑和 192 KiB 的 URB 预算。使用 768 KiB 的离线编译占位值时，独立绘图可通过，浏览器空白页的绘制仍会超时。192 KiB 是实测可用的配置，物理上限还需另行确认。
- 当前关闭 CCS 压缩和辅助页表。提交后同步等待，跨队列并行度有限。解码画面可通过 DMA-BUF 共享。视频驱动仍可执行 GPU 布局转换，浏览器合成也有自己的渲染目标。
- 此构建在 gpup 路径停用 Iris 的后台预编译、磁盘着色器缓存和线程化上下文，按需初始化跟踪队列，避免 GPU 进程在 Chromium 设置沙箱前已有工作线程。首次着色器编译可能更慢。
- 配套的 libdrm 通过已打开设备的驱动名和 `GPUP_INFO` 确认渲染节点。这个请求仅在 render 文件上成功。其他设备沿用原始检测。未修改浏览器、libva 和系统访问权限。

## 构建

先按[原生驱动说明](NATIVE.zh-CN.md)构建 native 目标，保留对应的对象文件。媒体代码的生成器仍使用 [NOTICE](../NOTICE.md) 钉住的 Mesa 源码。以下第二棵源码树用于图形部分，需要与运行环境的 Gallium ABI 匹配。这里使用 Debian 应用完发行补丁的 Mesa 源码和 libdrm 2.4.124 上游原始源码。安装 Debian 的 Mesa 构建依赖，使用配套的 LLVM、Clang、libclc 和 SPIR-V 工具链。编译机还需要 GNU binutils、Meson、Ninja、patch 和 Python 3。

```bash
# Debian 源码仓库需已启用。请在独立构建目录中执行。
apt-get source mesa=25.0.7-2+deb13u1
export MESA25="$PWD/mesa-25.0.7"
export DRM_SRC=/path/to/libdrm-2.4.124
export DXG=/path/to/d3dkmt/include/directory
bash /path/to/repo/scripts/build-gpup-iris.sh /path/to/native-objects "$PWD/iris-build"
```

脚本使用新的输出目录。构建结果保存在 `iris-build/lib/`。其中 `gpup.so`、`gpup_drv_video.so` 和 `libgallium-25.0.7-2+deb13u1.so` 是同一文件的三个名字。GL 与视频加载器各自使用约定的名字。另有配套的标准库 `libdrm.so.2`。使用保留硬链接的复制方式。此版本依赖 libstdc++ 和发行版的图形运行库，尚未用这个合并文件复测 Plex。

请为测试会话单独选用此目录，保留系统原件。合成器和应用均需继承同一设置。运行时应已有原生渲染节点和有效的 Wayland 会话。Debian 发行版更新 Gallium ABI 后应重新检查脚本中的版本限制和符号版本。

```bash
export LIBVA_DRIVERS_PATH="$PWD/iris-build/lib"
export LD_LIBRARY_PATH="$LIBVA_DRIVERS_PATH:/usr/lib/x86_64-linux-gnu"
chromium
```

## WebGPU 与验证

Chromium 156 的 Linux GL 合成路径下，默认 WebGPU 适配器请求返回空。选择 `--use-webgpu-adapter=opengles` 后，页面可用 `requestAdapter({featureLevel:"compatibility"})`。再加 `--force-webgpu-compat`，普通请求也能走兼容模式。需要默认启用时可参考[可选的 Debian 启动配置](../compat/wayland/zz-gpup-iris)。构建脚本不会安装它。该配置只在原生模块和配套驱动会话中生效，尊重显式指定的图形后端。兼容模式的限制仍然适用，不能据此推断 Vulkan 或 WebGPU Core 可用。

- [EGL 测试](../tests/gpup/iris.c)可用 `cc iris.c -o iris $(pkg-config --cflags --libs egl glesv2 gbm)` 编译。它检查渲染器，清屏后绘制 100 次，每次读回并核对 128×128 个像素。
- 通过 localhost 静态服务器打开[浏览器测试页](../tests/gpup/iris.html)。检查 WebGL 2、4× MSAA、8 位模板、32 次模板读回。WebGPU 应显示 Intel、非回退适配器，计算和绘制结果均为 true。
- 实测使用 Weston 无头 Wayland 输出和普通 Chromium 窗口。七次全新浏览器配置分别覆盖默认、网页主动请求兼容模式、五种桌面尺寸下的可选配置。桌面尺寸覆盖 1280×720、1365×767、1920×1080、2560×1440 和 3840×2160。每轮播放 H.264、HEVC、VP9、AV1 四个 720p 短片，核对媒体事件、沙箱状态和画布采样。28 个画面按 16×9 个区域比较，最大单通道平均绝对误差为 1.84/255。测试只覆盖短片和启动阶段。驱动上报的视频下载计数为零，未验证全链路零拷贝。
- 原生 Chromium `--headless` 与上述会话不同。开发版对照中，纯无头默认使用软件合成，指定 GL 后仍未跑通四种硬解。浏览器 WebCodecs 硬编码也尚未验证成功。请勿从图形功能状态页推断视频实际使用的解码器或 WebGPU 可用性。
