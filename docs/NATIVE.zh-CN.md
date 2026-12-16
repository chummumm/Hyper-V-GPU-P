# Intel GPU-P 原生实验驱动

这套代码用一份 `gpup.ko` 管理 GPU-P 设备，用一份 `gpup.so` 实现 VA-API H.264 解码和离屏 3D 绘制。默认的 [Mesa 路径](../README.md) 保持独立。当前只适合受控测试，无法替换运行桌面、Chromium 或 Plex 的完整驱动。

## 从应用到核显

1. 内核模块在 Hyper-V 的虚拟 PCI 渲染设备上注册 DRM。保留标准 `cardN` 和一个渲染节点。模块没有注册 `/dev/dxg`。Linux 自带的 `hv_vmbus`、`drm` 和 `drm_shmem_helper` 仍是依赖。
2. libva 打开渲染节点，驱动复制调用方传入的文件描述符。3D 测试调用同一动态库的 `gpup_3d_*` 接口。实测设备编号为 `renderD128`，测试工具按这个编号打开。用户态要求只枚举到一块 GPU，且设备 ID 为 `8086:7D67`。
3. [实验 ABI](../kernel/gpup/gpup_drm.h) 通过 `GPUP_INFO` 返回版本和操作掩码，通过 `GPUP_SUBMIT` 分派 17 种操作。操作号、长度、进程归属和嵌套参数仍须与配套驱动匹配。部分参数沿用微软 D3DKMT 结构。该接口只用于当前 64 位实验环境。
4. 内核保留微软开源传输代码，经 VMBus 和宿主 WDDM 驱动提交。用户态用 Intel 的 `libwsl_compute_helper.so` 转换上下文数据和提交头。解码使用节点 1 的 MFX，绘制使用节点 0 的 3D 管线。完成条件同时检查宿主 fence 和 GPU 写回标记。实验路径没有加载 D3D12、DXCore 或 Dozen。
5. GEM 对象保存 Tile4 图像。DRM PRIME 在不同进程之间传递 DMA-BUF。`GPUP_BIND` 只接受该设备的原生对象，核对分配尺寸并持有 DRM 页引用，直至宿主映射释放。两个进程各有自己的 GPU 虚拟地址。位流、命令和运动矢量保留在私有内存。

## 共享的边界

VA 导出一个 NV12 对象，支持单层双平面与分层 R8、GR88 描述。解码会话同步完成后才导出。消费者需要独立打开渲染节点，使用传入的 DMA-BUF，在读完前保持解码帧有效。测试每次读完才允许复用。当前没有通用的异步跨进程隐式同步，导出只接受只读用途，文件描述符本身没有提供强制只读隔离。仅限相互信任的测试进程。

共享测试中，3D 直接采样原图。解码器的 `vaGetImage` 下载计数为零，应用也没有把图像上传到另一个纹理。为了校验，GPU 将两平面绘制到新的线性目标，测试程序读取目标并计算摘要。未测量宿主内部迁移、帧率、延迟或功耗。每帧启动一个独立读取进程是为了检验生命周期，不适合用于性能测试。

## 验证范围

环境为 Debian 13 x86-64、Linux `6.12.121+deb13-amd64` 和 Windows 11 Hyper-V GPU-P，设备为 Intel Arrow Lake `8086:7D67`。结果仅适用于这组硬件和样片。

| 验证项 | 结果 |
| --- | --- |
| FFmpeg 直接 VA 解码 | 8 组 H.264 合成样片共 397 帧，与软件解码的逐帧 NV12 摘要全部一致 |
| 跨进程 VA 到 3D | 同一批 397 帧全部一致。含 360p、540p、720p、1080p 和 4K |
| 3D 光栅化 | 带纹理矩形、三角形各 8 次。每次核对 12,288 个像素，内部与背景均无差异 |
| 并发 | 240 帧硬解与 16 次三角形绘制并行通过 |
| P010 图像导入 | CPU 生成 6 种 Tile4 图样，覆盖 130×66、642×358 和 4K。按字节采样并核对 10 位数据，未执行 HEVC 解码或 HDR 转色 |
| 文件和进程退出 | 32 次打开、复制和关闭，跨进程继承的命令入口拒绝提交。4 种分辨率的解码进程在完成后直接退出，保留的 DMA-BUF 可先后交给两个新进程 |
| 设备解绑 | 空闲解绑后旧句柄返回 ENODEV。重新绑定后绘制和解码通过。没有在 GPU 工作中强制移除设备 |
| 异常输入 | 4 切片样片连续重开 10 次通过。17 切片样片在首次提交前拒绝 |

当前只实现单会话、8 位逐行 4:2:0、最多 16 切片和 32 个画面槽。3D 使用固定状态与测试着色器。Vulkan ICD、OpenGL、OpenCL、窗口呈现、其他编解码器、硬件编码和 HDR 转换仍待接入。启动已有 Mesa 应用需要原来的驱动环境。不要把该模块设为默认开机驱动。

## 构建

在仓库根目录使用 Bash。准备 [微软内核源文件](DXG.zh-CN.md) 及匹配的 Linux 内核头文件。脚本校验固定的微软源码，应用原先的内核适配补丁，再应用独立的 DRM 补丁。使用空的输出目录，路径请避开空格。以下步骤只编译。

```bash
export WSL_SRC=/path/to/WSL2-Linux-Kernel
export BUILD="$PWD/build/native"
export KDIR="/lib/modules/$(uname -r)/build"
scripts/prepare-gpup.sh "$WSL_SRC" "$BUILD/kernel"
make -C "$KDIR" M="$BUILD/kernel" modules
modinfo "$BUILD/kernel/gpup.ko"
```

单独的 DKMS 模板在生成的内核目录，默认关闭自动安装。签名、加载和撤销由测试机管理员按现有策略处理。原模块与新模块争用同一虚拟设备。请先保留可恢复的驱动和服务配置。

用户态构建需要 GCC/G++ 14 或兼容工具链、Ninja、Python 3、Mesa 生成工具所需的 Python 包、libdrm 与 libva 2.22 头文件。准备 [Mesa、compute-runtime 26.44.40734.8、gmmlib 22.10.2 和 IGT 2.0](../NOTICE.md) 源码。IGT 使用 [Debian 上游归档](https://deb.debian.org/debian/pool/main/i/intel-gpu-tools/intel-gpu-tools_2.0.orig.tar.xz)，SHA-256 为 `ab060a2652509e3bbaeb19d8b227c3b063074c9a905a37508830360435d2bb8f`。状态生成脚本依赖该版本的函数布局。

```bash
export MESA=/path/to/mesa
export NEO=/path/to/compute-runtime
export GMM=/path/to/gmmlib
export IGT=/path/to/igt-gpu-tools-2.0
export DXG="$WSL_SRC/include/uapi/misc"
scripts/build-gpup-native.sh "$BUILD/user"
nm -D --defined-only "$BUILD/user/gpup.so"
```

`gpup_drv_video.so` 是 libva 识别的符号链接，指向同目录下唯一一份驱动 `gpup.so`。系统需要可加载与宿主驱动匹配的 Intel 结构转换库。该库不随仓库提供。使用非系统头文件时可设置 `VA` 和 `DRMINC`，分别指向含有 `va/` 与 `drm.h` 的目录。

## 复验

使用 FFmpeg 7.1、libavformat 61、libavcodec 61、libavutil 59、对应开发包，以及带 libx264 的样片生成工具。测试工具 `render` 调用驱动的 3D 接口。`decode.so` 仅供 Python 从 FFmpeg 硬件帧取出 VA 表面编号，驱动不依赖它。

```bash
tests/gpup/build-tests.sh "$BUILD/user"
tests/gpup/samples.sh "$BUILD/samples"
```

以下操作只在已经临时加载该模块、确认没有 `/dev/dxg` 的测试机上执行。保持测试目录私有。若 Intel 转换库不在系统加载路径中，先在当前测试进程的环境中加入它的目录。脚本检查文件生命周期、绘制、共享、解码进程提前退出和 P010 数据。它不会加载内核模块或解绑设备。

```bash
repo="$PWD"
cd "$BUILD/user"
"$repo/tests/gpup/verify.sh" "$BUILD/samples"
```

独立核对 FFmpeg 的 VA 路径时，可在同一个输出目录运行以下命令并将每行最后一项与 `h1.ref` 对照。这里显式下载帧用于校验。

```bash
LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ffmpeg -nostdin -xerror \
  -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
  -i "$BUILD/samples/h1.264" -vf hwdownload,format=nv12 -pix_fmt nv12 \
  -c:v rawvideo -hash sha256 -f framehash -
```

## 后续工作

先验证长期复用同一消费者、GPU 完成信号的异步传递、工作中设备丢失和资源回收，再接 HEVC Main 10 与图形 API。VA 到 3D 的测试结果只证明受控条件下可以共享输入，其他应用仍要分别验收。
