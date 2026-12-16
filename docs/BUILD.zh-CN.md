# 构建与使用

## 环境

- Windows 宿主已给 Linux 虚拟机分配 GPU-P。客机能看到绑定到 `dxgkrnl` 的 Microsoft GPU-P PCI 功能，并能打开 `/dev/dxg`。
- Microsoft DXCore/D3D12 和宿主 Intel 驱动对应的 Linux 用户态运行时要从有权使用的发行渠道取得，并放进使用进程的库搜索路径。具体文件和版本随宿主驱动及发行方式变化。
- 构建需要支持 C++17 的工具链、Meson、Ninja、Python（Mako、PyYAML、packaging）、Bison、Flex、pkg-config，以及 libdrm、libva、Expat、zlib 开发文件。图形构建另需 X11、XCB、GLVND、libxshmfence、Vulkan 头文件等开发依赖，缺项由 Meson 报出。测试使用 DirectX-Headers `v1.620.2` 和 libva 2.22.0。Mesa 可以按自带的 wrap 获取 DirectX-Headers。
- `unified` 和 `video` 使用同一份打好补丁的源码，各自使用单独的构建目录。系统目标需要 XCB keysyms 开发文件和运行库，Debian 上对应 `libxcb-keysyms1-dev` 和 `libxcb-keysyms1`。两个目标都包含 P010 缩放和 BGRA 字幕计算路径。

## 1. 构建内核模块

已提供 `/dev/dxg` 的客机可以单独构建 `dxgdrm`。需要全局功能查询修复时，先阅读 [dxgkrnl 的来源、构建与验证](DXG.zh-CN.md)。两个模块分别生成和签名。

从项目根目录运行，选择与**目标客机**内核匹配的完整头文件。下列命令只构建，不安装。

```bash
repo=$PWD
mkdir -p build
cp -a "$repo/kernel/dxgdrm" "$repo/build/kernel"
make -C "/lib/modules/$(uname -r)/build" M="$repo/build/kernel" modules
modinfo "$repo/build/kernel/dxgdrm.ko"
```

目录附带 DKMS 定义和 systemd 单元。正式部署时把模块交给客机的 DKMS 或模块打包流程，启用 Secure Boot 的客机按发行版既有流程签名。先加载 `dxgkrnl`，再加载 `dxgdrm`。下面列出节点和 PCI 信息，实际数字由 DRM 分配。运行进程需要访问对应节点。

```bash
lsmod | rg '^(dxgdrm|dxgkrnl)[[:space:]]'
ls -l /dev/dxg /dev/dri/renderD*
for p in /sys/class/drm/renderD*/device; do
    printf '%s ' "$p"
    cat "$p/vendor" "$p/device"
done
```

在已签名、已安装的模块上可使用 `kernel/dxgdrm.service` 管理开机加载。切勿把驱动测试建立在固定的 `renderD128` 编号上。

## 2. 准备一次 Mesa 源码

从仓库根目录运行。补丁也可用于相同提交的干净源码归档。旧脚本调用中的 `graphics` 是 `unified` 的别名。准备脚本只执行一次。

```bash
git clone https://gitlab.freedesktop.org/mesa/mesa.git mesa-source
git -C mesa-source checkout --detach 4e4fed8f5c6c4a53d42da4b853a93539303258c4
mkdir -p build
./scripts/prepare-mesa.sh mesa-source
./scripts/build-mesa.sh mesa-source build/unified "$PWD/build/prefix" unified
meson install --no-rebuild -C build/unified
```

生成的 Dozen ICD 清单直接指向 `libgallium-*.so`。已有发行包若保留原 ICD 清单，可将原有 `libvulkan_dzn.so` 文件替换为指向同一 `libgallium` 的相对链接。请核对包管理器的所有权，避免覆盖发行版文件。

如果应用使用独立的 libc 和动态加载器，且无法加载完整图形库，可从上面已经准备好的源码另行构建无窗口视频库。该配置省去 OpenGL 初始执行 TLS、X11、Vulkan 和 zstd 依赖。目标应用使用的编译参数、配套库与可解析符号还需在实际运行时核对。

```bash
./scripts/build-mesa.sh mesa-source build/video "$PWD/build/prefix-video" video
meson install --no-rebuild -C build/video
```

构建脚本最后可接额外的 Meson 选项。两个目标共用的 DXIL 头文件可从 `mesa/*.hlsl` 重新生成，使用 [DirectXShaderCompiler](https://github.com/microsoft/DirectXShaderCompiler) 的 `dxc` 和 `dxv`。

```bash
./scripts/regenerate-dxil.sh mesa-source build/dxil "$(command -v dxc)" "$(command -v dxv)"
```

## 3. 应用侧验证

用应用专用的库搜索路径先试用，确认硬件 renderer 及 codec profiles 后再考虑系统安装。

- **Vulkan。** 给测试进程设置 `VK_DRIVER_FILES`，指向图形前缀中 Meson 安装的 `dzn_icd.x86_64.json`。运行 `vulkaninfo --summary`，核对驱动、物理设备与厂商 ID。
- **OpenGL。** 为测试进程配置 Mesa GL/EGL 前缀及 D3D12 运行时，设置 `GALLIUM_DRIVER=d3d12`。在对应 X11/EGL 环境查看 `glxinfo -B` 或 `eglinfo` 的实际 renderer。
- **VA-API。** 编译 `./scripts/build-scope.sh build/scope glibc`，只把生成的 `libgpup-scope.so` 加到应用库路径，与厂商 DXCore 一起解析依赖。生成的 `dxcore-link-only.so` 用于链接，运行时需要厂商的 `libdxcore.so`。在视频驱动目录建立 `dxgdrm_drv_video.so` 的相对链接。系统版链接到 `../libgallium-*.so`，视频版链接到同目录的 `libgallium_drv_video.so`。把 `LIBVA_DRIVERS_PATH` 指向该目录、`LIBVA_DRIVER_NAME` 设为 `dxgdrm`，用 `vainfo --display drm --device "$render_node"` 查 profile 和 entrypoint，再用 FFmpeg 实际提交一段视频。

下面的脚本要求当前机器已配置 DXCore、D3D12、GLVND、Vulkan Loader 和 libva。把 `render_node` 设为第 1 节确认的设备。先核对本次安装的 `lib/dri/d3d12_drv_video.so` 所指向的实际文件，再在该独立前缀内创建新链接。

```bash
prefix="$PWD/build/prefix"
backend=$(realpath -e "$prefix/lib/dri/d3d12_drv_video.so")
ln -sr "$backend" "$prefix/lib/dri/dxgdrm_drv_video.so"
export LD_LIBRARY_PATH="$PWD/build/scope:$prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export GALLIUM_DRIVER=d3d12 LIBVA_DRIVER_NAME=dxgdrm
export LIBVA_DRIVERS_PATH="$prefix/lib/dri"
export VK_DRIVER_FILES="$prefix/share/vulkan/icd.d/dzn_icd.x86_64.json"
python3 tests/unified.py "$backend" "$render_node"
python3 tests/unified.py "$backend" "$render_node" --gl-first
```

两次各启动一个进程，改变 API 初始化顺序。测试同时保留 Vulkan 实例、GLES 上下文和 VA 显示连接，核对硬件名称和 `/proc/self/maps` 中的驱动设备号、inode。应看到 `one mapped Mesa backend`。这项测试确认库加载与设备初始化，画面、吞吐和同步需要额外测试。

## 4. 离屏 Chromium

1. 构建 `./scripts/build-wayland-helpers.sh mesa-source mesa-source/subprojects/DirectX-Headers-1.0 build/wayland`，需要 libdrm、libva 开发头文件。
2. 用 `GPUP_PREFIX` 指定一个应用前缀。将图形构建的共享库及 `libgpup-scope.so` 放在该前缀的 `lib/`。在 `experimental/` 内放入 `gpup_gbm.so` 和 `libgpup-link.so.1`，在 `browser/` 内建立 `dxgdrm_gbm.so` 和 `dxgdrm_drv_video.so`，分别指向 GBM 辅助库和**同一图形构建**里导出 `__vaDriverInit_*` 的 `libgallium-*.so`。
3. 用可访问渲染节点的普通账号运行 `compat/wayland/gpup-wayland chromium`，安装支持 GL 渲染器及 headless backend 的 Weston。Debian 的 Chromium 包可按需使用 `compat/wayland/zz-intel-gpup` 的环境判断。用 `chrome://gpu` 检查状态，再用 `chrome://media-internals` 查看实际采用的 `VaapiVideoDecoder`。

对照时可为测试进程设置 `BR_AUDIT=1`。`GPP texture import fd` 表示走共享句柄，`GPP texture import local` 表示进程内的同设备纹理命中。每个有效 PRIME 标识至多额外保留一个消费设备的导入结果。另一个设备仍走句柄路径。最后一个 PRIME 引用释放后，辅助库释放缓存引用。两条路径都保留尺寸、格式检查和读取栅栏。不要把导入次数等同于视频帧数或 Hyper-V 消息数。

## 5. Plex 和可选的色调映射

Plex 使用独立的媒体运行环境时，应先核对转码进程的 libc ABI 和 VA 版本。部署中使用分别为其构建的 VA、DRM、Mesa 视频库及进程级库搜索路径。可审阅 `compat/libva/dxgdrm-loader.patch` 和 `compat/libdrm/`，前者按 DRM 名称选驱动，后者在 `dxgdrm` 设备上查询底层物理 PCI ID。将配套库限制到服务进程，逐个检查其动态依赖，随后在 Plex 仪表板确认硬解和硬编实际启用。服务自己的二进制由 Plex 提供。
用于该组合的 `./scripts/build-scope.sh build/plex-scope plex-compat` 仍须用 glibc 头文件的 C 编译器。它面向 Microsoft 运行时中的 GNU libc 调用。其他进入 Plex 转码进程的库仍按各自的 ABI 构建。

- libva 补丁在 libva 2.22.0 源码根运行 `git apply /path/to/dxgdrm-loader.patch`。
- libdrm 适配以 libdrm 2.4.124 为输入。脚本 `dxpatch.py` 从工作目录中的 `source/xf86drm.c` 读取源码并生成修改后的 `xf86drm.c`，构建时将其与 `dxpci.cpp`、libdrm 原有辅助源码及生成的 fourcc 表一同编译。按目标服务 ABI 选择编译器。
- 可选的 OpenCL 运行期匹配采用完整程序源码的 BLAKE3。公开构建在未提供本地程序表时保持该功能关闭。需要此功能时，用启用了 `-Dmicrosoft-clc=enabled -Dllvm=enabled` 的补丁 Mesa 构建 `src/microsoft/clc/mesa-video-aot`。在私有构建目录创建 `aot/`，把合法取得的完整 OpenCL 输入交给该工具。工具只接受经过布局检查的六参数 `tonemap` 内核，并生成 DXIL 和常量。运行 `python3 mesa/pack-media-programs.py aot /path/to/mesa-source/src/gallium/drivers/d3d12/media_programs_local.h`。准备 OpenCL C/ICD 头文件后重新配置并构建视频目标，在相应服务内通过 `GPUP_MEDIA_COMPUTE=1` 选用。换应用版本后需重新核对源码和 ABI。


服务更新时先确认没有播放会话，按维护安排重启服务，以免仍在运行的主进程同时映射旧版和新版的 `libgpup-scope.so`。一次实测中，旧进程的 HEVC 探测帧失败，转码只使用了硬编。重新加载服务后恢复硬解及硬编。验证时还应检查实际会话中的 `transcodeHwDecoding`、`transcodeHwEncoding` 和 `transcodeHwFullPipeline`，并独立解码输出片段。
