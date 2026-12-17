# Intel GPU-P 原生实验驱动

完整构建使用 [Mesa 26.3.2 的 Iris 与 ANV](IRIS.zh-CN.md)，生成 `gpup.ko` 配套的单一用户态驱动 `gpup.so`。同一文件提供图形、视频和媒体计算入口。下文记录各阶段的专项验证。历史离屏探针和独立媒体测试程序用于诊断，部署仅需统一构建。旧的 D3D12 路线仍由单独脚本维护。

## 从应用到核显

1. 内核模块在 Hyper-V 的虚拟 PCI 渲染设备上注册 DRM。保留标准 `cardN` 和一个渲染节点。模块没有注册 `/dev/dxg`。Linux 自带的 `hv_vmbus`、`drm` 和 `drm_shmem_helper` 仍是依赖。
2. libva 打开渲染节点，驱动复制调用方传入的文件描述符。3D 测试调用同一动态库的 `gpup_3d_*` 接口。实测设备编号为 `renderD128`，测试工具按这个编号打开。用户态要求只枚举到一块 GPU，且设备 ID 为 `8086:7D67`。
3. [实验 ABI](../kernel/gpup/gpup_drm.h) 通过 `GPUP_INFO` 返回版本和操作掩码，通过 `GPUP_SUBMIT` 分派 19 种操作。第 19 项 `GETDEVICESTATE` 只在支持时用于设备移除诊断。旧模块仍可执行前 18 项。操作号、长度、进程归属和嵌套参数仍须与配套驱动匹配。部分参数沿用微软 D3DKMT 结构。该接口只用于当前 64 位实验环境。
4. 内核保留微软开源传输代码，经 VMBus 和宿主 WDDM 驱动提交。用户态用 [arl_abi.h](../native/gpup/arl_abi.h) 填写 144 字节的上下文记录和 184 字节的提交头。视频解码优先走节点 4，编码走节点 1。MFX 处理 H.264，HCP 解码 HEVC 和 VP9，AVP 解码 AV1，VDEnc 配合 MFX 编码 H.264，配合 HCP 编码 HEVC，配合 AVP 编码 AV1。绘制走节点 0，线性缓冲区复制优先走节点 2。完成条件同时检查宿主 fence 和 GPU 写回标记。实验路径没有加载 Intel 的 `libwsl_compute_helper.so`、D3D12、DXCore 或 Dozen。
5. GEM 对象保存 Tile4 图像。DRM PRIME 在不同进程之间传递 DMA-BUF。`GPUP_BIND` 只接受该设备的原生对象，核对分配尺寸并持有 DRM 页引用，直至宿主映射释放。两个进程各有自己的 GPU 虚拟地址。位流、命令和运动矢量保留在私有内存。

## 节点与并行

`renderD128` 是应用打开的设备。Windows WDDM 通过 GPU-P 提供内部的引擎编号。驱动在创建上下文时选择编号，同一设备可以拥有多个队列。测试平台的适配器统计返回 15 个编号。用旧模块和新的 DRM 模块分别查询，15 项元数据一致。按 [Windows SDK 的 d3dkmdt.h](https://github.com/microsoft/win32metadata/blob/main/generation/WinSDK/RecompiledIdlHeaders/shared/d3dkmdt.h) 对 `D3DKMT_NODEMETADATA` 逐字节打包，含两个布尔字段共 78 字节。按普通 C 结构对齐成 80 字节会导致这台设备拒绝查询。

| 编号 | 宿主返回的类型或名称 | 7D67 客机验证结果 |
| --- | --- | --- |
| 0 | 3D | 光栅化、缩放、色调映射、字幕合成、64 行 HEVC 补边 |
| 1 | Video Decode | 已验证解码及 H.264、HEVC 编码。当前为编码保留 |
| 2 | Copy | Vulkan 线性缓冲区复制。创建复制队列失败时保留 3D 复制路径 |
| 3 | Video Processing | VEBOX 将 NV12、P010 从 Tile4 转成线性图像 |
| 4 | Video Decode | 四种格式硬解。仅在建队列失败时改用节点 1 |
| 5 | Compute | 8 个上下文共 512 个单精度平方结果正确。OpenCL 内置程序可读写共享视频帧 |
| 6 | GSC | [图形安全控制器](https://docs.kernel.org/gpu/i915.html)的内部通信，未向它提交应用任务 |
| 7–14 | Other，名称为空 | 均未报告 GPU MMU 或 I/O MMU 支持。两个内核入口分别创建普通 GPU 虚拟地址上下文，均返回 EINVAL |

[微软的引擎说明](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)指出多个引擎可能共用底层资源。[Intel 枚举](https://github.com/intel/gmmlib/blob/intel-gmmlib-22.10.2/Source/inc/umKmInc/UmKmEnum.h)有虚拟编号，[i915 文档](https://docs.kernel.org/6.9/gpu/i915.html)说明各引擎用途。编号表只适用于实测配置。通用节点 0–5 均通过了 8 次队列信号测试。并发运行两路硬转码、独立视频读回、Vulkan 复制和固定计算，结果与各自对照一致。测试没有测量物理单元占用率。

`nodes --check-slots` 是显式诊断选项。只对 0、5 以及元数据为空的 7–14 请求上下文，创建成功才发送一次完成信号。它跳过 6，不向未知节点提交引擎命令。0、5 均完成同步。使用原版 `/dev/dxg` 做相同请求得到相同结果。全部负载前后，7–14 的适配器统计都为零。现有证据只说明这些编号在当前分区无法接收这种工作，无法据此推断保留原因、其他宿主驱动的行为或物理引擎数量。

两路同时转 HEVC 时，以下数字是两个 FFmpeg 进程的总输出帧率。每组交替测试六次，取总帧数除以耗时中位数。对照只改变解码节点，缩放在 0，编码在 1，固定 CQP 24、GOP 24、异步深度 1。每组输出与对照的整条码流 SHA-256 一致。短测包含进程启动，受 GPU-P 共享与缓存影响。

| 输入到输出 | 每路帧数 | 解码在 1 | 解码在 4 |
| --- | ---: | ---: | ---: |
| H.264 720p 到 854×480 Main | 240 | 858.0 | 934.2 |
| HEVC 1080p 到 720p Main 10 | 144 | 571.1 | 566.1 |
| HEVC 4K 到 1080p Main 10 | 40 | 151.7 | 153.2 |

显式 `vaGetImage` 读回时，首个图像槽的未压缩数据达到 1 MiB 后，优先用 VEBOX 直接写入可映射的线性结果。按有效字节数选路径，同时考虑位深。较小图像、其他同时占用的图像槽、布局不匹配或没有可用队列时由 CPU 解排。此选择只影响读回。纯 GPU 转码不分配读回内存。

下表单独测量 FFmpeg 硬解后显式下载到线性图像的开销，两组都在节点 4 硬解。对照组用 CPU 做布局转换。每组测四轮并交替执行，按整段墙钟时间和 FFmpeg 的用户态与内核态 CPU 时间分别取中位数。CPU 秒数对应整段样片。该表不能用来预测 Plex 的播放帧率。

| 样片 | 帧数 | CPU 解排时的帧/秒 | VEBOX 解排时的帧/秒 | 整段 CPU 秒数变化 |
| --- | ---: | ---: | ---: | ---: |
| H.264 720p 8 位 | 240 | 781.3 | 729.9 | 0.327 → 0.152 |
| HEVC 720p 10 位 | 144 | 394.6 | 508.0 | 0.398 → 0.207 |
| HEVC 1080p 10 位 | 144 | 198.8 | 319.5 | 0.784 → 0.320 |
| HEVC 4K 10 位 | 40 | 43.4 | 66.6 | 0.986 → 0.474 |

较小的 H.264 画面中，128×64 和 320×192 显式读回用 CPU 的耗时更短。1 MiB 是该设备上的折中值，720p 8 位按节约 CPU 优先。没有改动小尺寸硬件编解码的选择。

## 共享的边界

VA 导出一个 Tile4 的 NV12 或 P010 对象。支持单层双平面与分层描述，NV12 分层为 R8、GR88，P010 分层为 R16、GR1616。当前测试对 NV12 覆盖了两种描述，对 P010 核对了单层双平面。导出仅接受只读用途，文件描述符本身没有提供强制只读隔离。仅限相互信任的测试进程。

解码器等待写入完成，把 DMA-BUF 交给另一个进程。消费者通过 `gpup_3d_begin` 提交两平面的采样，通过 `gpup_3d_sync_file` 将本次 WDDM 完成点导出为 Linux `sync_file`，再用 Unix 套接字传回。生产者用 libdrm 把它导入二进制 DRM syncobj 并等待。消费者还要调用 `gpup_3d_finish` 核对 GPU 写回标记。测试程序等像素摘要也匹配后才释放 AVFrame。

一个 3D 上下文最多有一项操作尚未完成。生产者可在等第 N 帧确认前解码第 N+1 帧。导入时完成信号可能已经到达。实测覆盖显式同步和缓冲区寿命，未验证隐式同步、完全异步的提交队列或 GPU 之间无 CPU 参与的等待。

3D 和编码器共用一套 DMA-BUF 映射缓存，各自持有 GPU 地址和 PRIME 文件描述符。按设备号、inode 和尺寸匹配对象。复用前核对行距与 UV 起点。通用 3D 测试的缓存上限为 8 个。视频处理和编码各自最多缓存 32 个映射，仅在首次用到表面时导入。缓存满后淘汰最久未使用的映射。

在 3D 共享测试中，GPU 直接采样解码表面，CPU 读取另一个线性渲染目标计算摘要。无需转色或缩放时，编码器直接读取解码器写入的 Tile4 数据。需要处理时，3D 引擎读取解码表面，写入独立的输出表面，编码器直接读取该结果。处理器上下文销毁时只解除自身的 GPU 地址映射，表面持有 PRIME 文件描述符直至释放。两种情况下均无 `vaGetImage` 下载和原图重新上传。编码后的压缩数据仍交给 CPU。没有测量宿主内部页面迁移、桌面呈现或播放器全链路复制。

## GBM 与应用预分配图像

标准加载器按 DRM 名称查找 `gpup_gbm.so` 和 `gpup_drv_video.so`。构建脚本使这两个入口指向同一个 `gpup.so`。GBM 后端支持线性或 Intel Tile4 布局的 NV12 和 P010，也支持线性的 ARGB、XRGB、ABGR、XBGR 8888 图像。对合成器接受带扫描输出用途的分配请求。没有 KMS 扫描输出、GBM 窗口或 EGL 实现。请求指定修饰符时，调用方可用 `gbm_bo_create_with_modifiers2`，将不需要的扫描输出标志清零。

- 先由 VA 分配时，GBM 校验图像尺寸、每行字节数、色度起点和两个文件描述符指向的对象。重复导入同一对象只在最后一次释放时关闭共用的 GEM 句柄。Tile4 图像拒绝普通 CPU 线性映射。
- 先由应用分配时，解码器可在无目标列表的情况下建立上下文。通过 `DRM_PRIME_2` 传入带显式 Tile4 修饰符的同一对象，解码器可以直接写到该对象。线性目标通过 VEBOX 从内部 Tile4 参考帧转换一次。旧式 `DRM_PRIME` 仅接受线性布局。每次导入一张，两平面须属同一个原生对象，符合驱动计算的行距、色度偏移与分配大小。此入口仅用于解码输出。应用必须等解码结束再取用，保留参考帧直至解码器释放。
- 应用预分配的 Tile4、线性和 VA 导出给 GBM 的三路测试各覆盖 9 组共 160 帧，从 320×192 到 3840×2160。核对应用原缓冲区的像素，Tile4 另查 DMA-BUF 身份。仅线性路线多一次 GPU 转换。测试末端读回像素用于对照。
- VA 配置句柄分别记录请求的格式、配置和入口。测试覆盖 13 组能力查询、同时存在的两份配置、释放后查询、属性数组太小和未创建表面时创建解码器。AV1 编码的 2160 行内容需允许分配对齐后的 2176 行表面。
- 应用提前导出分平面的解码目标时，默认使用稳定的线性 DMA-BUF。若显式限定为 Tile4，则保留该布局。解码器内部仍使用 Tile4，线性输出由 VEBOX 转换一次。未分配的合并平面目标按首次导出的对象绑定，后续写帧保留原对象。对四个 1280×720 样片分别测试预导出、指定线性修饰符、导入线性和导入 Tile4，每组 24 帧，384 帧的有效像素摘要与软件解码逐帧一致。另测 320×192 HEVC Main 10 的 P010 输出，四种方式各 12 帧也逐帧匹配。

### Chromium 显示验证

[Iris 与 ANV 构建](IRIS.zh-CN.md)使用 Mesa 26.3.2，合并视频与图形驱动入口。搭配识别原生渲染节点的 libdrm，Chromium 在沙箱开启的 Wayland 会话中默认启用核显合成、WebGL 2 和四种视频硬解。安装[启动片段](../compat/wayland/zz-gpup-iris)后，匹配的 Wayland 会话自动选择 WebGPU 兼容模式。

#### 早期 llvmpipe 对照

测试环境为 Chromium 156、Weston 无头 Wayland 合成器和 Debian Mesa。使用系统 libva 与配套的 GBM 后端。浏览器通过本机 HTTP 加载四个 720p 视频，分别核对媒体事件中的解码器、驱动完成帧数、EGL 导入结果和画布像素。验证时让浏览器进程使用同一套 Mesa 的 libEGL、libgbm、DRI 和 Gallium 库。

- Mesa 25.0.7 在导入线性 DMA-BUF 时出现 EGL_BAD_ALLOC。媒体事件显示硬解，画布读数仍为全黑。改用 Debian trixie-backports 的 26.1.6 后，四个样片均能显示。
- 使用 Wayland 并加 `--ignore-gpu-blocklist` 的受控测试中，H.264、HEVC、VP9 和 AV1 均使用 `VaapiVideoDecoder`。将播放帧和软件参考划成 16×9 个区域，逐通道比较块平均值。四个画面各通道的平均绝对误差均低于 2/255。短测有丢帧。该参数会影响其他图形功能，未加入系统启动配置。
- 默认图形设置下，H.264、VP9、AV1 使用软件解码，HEVC 播放失败。此次图形上下文为 llvmpipe，WebGPU 适配器获取失败。硬解到显示有一次 GPU 布局转换和软件图形处理，不能计为全程零拷贝。尚未验证原生无头 Chromium 的硬件显示路径。

## OpenCL 与视频帧共享

测试程序让系统 `libOpenCL.so.1` 只在当前进程查找临时 ICD 清单。清单指向 VA 和 3D 正在使用的同一个驱动文件。加载器通过 `clCreateProgramWithBuiltInKernels` 选用 [gpup_plane_xor](../native/gpup/plane.cl)。这是一个用于验证两平面读写的固定程序。它按 32 位字读取输入，在 UV 起点前后分别应用掩码，写到另一张同布局的输出图，保留解码参考帧。NV12 使用每字节 8 位，P010 只修改每个 16 位分量的高 10 位。

- VA 生产者先完成 `vaSyncSurface`。调用方校验格式、Tile4、行距、有效区域、平面偏移与对象大小，再把 DMA-BUF 的副本交给 `clCreateBufferWithProperties`。按 [Khronos 外部内存规则](https://registry.khronos.org/OpenCL/specs/unified/html/OpenCL_API.html#cl_khr_external_memory)，成功后由 ICD 持有，导入失败时仍由调用者关闭。
- 一个计算上下文对同一对象只导入一次。测试只接受本机可双向打开的完整 GEM 对象，按 `cl_mem` 标记限制访问，禁止输入输出别名。缓冲区必须显式获取并释放。使用一维、每组 1024 个工作项的同步提交。驱动等完成信号和写回标记，再允许消费者读取。CPU 参与同步，未启用跨队列隐式等待。
- 29 组 H.264、HEVC、VP9、AV1 输入共 598 帧，其中 NV12 333 帧、P010 265 帧。从 128×64 到 3840×2160，逐帧对照软件摘要，再用 3D 读取处理结果，分别检查 Y、UV 和两者同时变换。额外两组在解码器和计算上下文先后退出后验证 3D 读取。同一进程交替重开 100 轮，每轮关闭后设备和 DMA-BUF 描述符及模块引用归零。
- 另测 320×192、720p、1080p、4K 共 288 帧。节点 4 硬解、5 反转亮度、1 硬编 H.264。每个会话只导入一张计算输出，直接交给编码器。码流与软件解码、CPU 反转亮度再上传到同一编码器的对照逐字节相同，独立解码通过。GPU 路径不下载或重新上传未压缩像素。计算会读写整张图，不能据此推断没有显存流量或所有应用都实现了零拷贝。

普通缓冲区可用 `clCreateBuffer`、`CL_MEM_COPY_HOST_PTR`、`clGetMemObjectInfo` 和阻塞读写。6 组长度覆盖 7 到 262,199 字节，跨越 4 KiB 和 64 KiB 边界。读写限制以逻辑长度为准。外部视频帧仍须显式获取，不能通过普通线性缓冲区读写接口访问。

[Intel VA 共享接口](https://registry.khronos.org/OpenCL/extensions/intel/cl_intel_va_api_media_sharing.txt)的只读实验支持同一驱动实例中的设备选择、平面导入、获取、释放和图像属性查询。Y 与 UV 视图复用同一个 DMA-BUF 绑定。导入期间必须保持 VA 显示连接和对应表面有效。显式请求 `clEnqueueCopyImageToBuffer` 时，由 GPU [读取 Tile4](../native/gpup/tile.cl) 并写入线性缓冲区。仅限四字节对齐的区域。9 组共 160 帧的两平面均匹配软件参考。此处显式复制用于检查像素，不能称为整条计算链零拷贝。

默认只开放只读媒体视图。进程显式设置 `GPUP_MEDIA_ICD=1` 后，可以使用受限的 VA 读写视图和同步完成事件。驱动按完整源代码摘要匹配两个已验证的 FFmpeg 风格 Hable 程序，再运行自行实现的[预编译计算内核](../native/gpup/hable.cl)。范围限于有限量程 BT.2020 PQ P010 到 BT.709 NV12。VA 和计算接口共享原生对象。固定算法按输入峰值做色调映射，未复现任意滤镜参数和跨帧统计。源代码或选项改变会导致构建被拒绝，需要重新核对。

该 ICD 不提供在线编译、任意 OpenCL 程序和通用可写图像。未实现的调度表项可能为空，未做 OpenCL 一致性认证。仅在对应应用的独立运行环境中选择它，请勿注册为全局 ICD。

## 验证范围

环境为 Debian 13 x86-64、Linux `6.12.121+deb13-amd64` 和 Windows 11 Hyper-V GPU-P，设备为 Intel Arrow Lake `8086:7D67`。结果仅适用于这组硬件和样片。最终回归使用 35 组合成样片。FFmpeg 显式下载和跨进程 3D 采样的可见像素分别与软件解码逐帧比较 SHA-256。同一帧只计一次。

| 格式 | 样片数 | 两条路径均匹配 | 3D 新导入 | 3D 复用 |
| --- | ---: | ---: | ---: | ---: |
| H.264 8 位 NV12 | 8 | 397 | 27 | 370 |
| HEVC Main 10 P010 | 11 | 241 | 61 | 180 |
| VP9 Profile 0 / 2，8 / 10 位 | 8 | 176 | 24 | 152 |
| AV1 Profile 0，8 / 10 位 | 8 | 176 | 92 | 84 |
| 合计 | 35 | 990 | 204 | 786 |

每帧各完成一次跨进程同步文件传递与等待。VP9、AV1 各档覆盖 640×360、1280×720、1920×1080 及 3840×2160。存在隐藏参考帧时，硬件解码操作数可大于输出帧数。另测的实片转码未计入本表。

| 其他验证 | 实测范围 |
| --- | --- |
| 3D 光栅化 | 矩形、三角形各检查 12,288 个像素，内部和背景均匹配 |
| 映射回收 | 12 个对象轮流使用 8 个缓存位，触发 5 次淘汰，15 次读取结果正确 |
| P010 导入 | 6 种 Tile4 图样，含 130×66、642×358 和 4K，按字节验证 10 位数据 |
| 进程与文件 | 32 次打开关闭，拒绝继承描述符提交。4 种分辨率下生产者退出，同一 DMA-BUF 仍可交给两个新消费者 |
| 等待与参数 | 空闲队列拒绝导出，工作中的队列拒绝重复提交，编码器拒绝错误行距和 UV 偏移 |

单个 VA 显示连接支持一个解码、两个视频处理和一个编码上下文。最多有 128 个表面编号。硬件解码引用限前 32 个，最后 32 个留给 BGRA 字幕。解码范围为逐行 4:2:0、最大 3840×2160。H.264 和 HEVC 至多 16 个切片。HEVC 支持 Main 和 Main 10，最多 8 个活动参考图像。Main 由下文 HEVC 编码回读覆盖。Main 10 已测 I/P/B、加权预测、波前并行、缩放矩阵及多切片。暂不支持 HEVC 分块、依赖切片、PCM 和隔行画面。VP9 和 AV1 限分辨率固定的流。VP9 暂不接受 intra-only 帧。AV1 限单个 tile，未支持胶片颗粒、分割、帧内块复制或超分辨率。P010 转色单独验证，见下文。

## H.264 硬编码

H.264 编码支持 `VA_ENC_PACKED_HEADER_SEQUENCE`。FFmpeg 可以在写容器头前提供带防竞争字节的 Annex B SPS 和 PPS。驱动保留这组参数，按调用方的帧号、图像顺序、初始 QP 和去块滤波设置生成切片。没有传入这组头时仍由驱动生成。Matroska 和分片输出可以直接写入，无需中间封装。可参考 [FFmpeg VA 编码初始化](https://github.com/FFmpeg/FFmpeg/blob/n6.1.2/libavcodec/vaapi_encode.c) 和 [离线验证](../tests/gpup/avc-pack.c)。

解码时，FFmpeg 在非 IDR 的 I 帧前可能提供没有已解码图像的占位表面。驱动逐片检查活动参考列表，只跳过未被使用的占位项。真正引用了无效表面的请求仍然失败。时间直接预测使用稳定的表面编号，避免参考列表重排后读取错误的运动矢量。

标准入口是 `VAProfileH264High` 和 `VAEntrypointEncSliceLP`。输入为同一连接已完成解码、上传或视频处理的 8 位 NV12 表面。驱动生成 Annex B 头和单切片 CABAC 码流，固定一个参考帧。支持 CQP、AVBR、IDR 和 P 帧。VA 输出宽度 128 至 3840，高度 64 至 2160，均取偶数。驱动按宏块分配，用 SPS 指定右边和底边的裁切量。独立编码测试接口仍要求宽度为 16 的倍数。QP 取 10 至 51，关键帧间隔取 1 至 120。仅测特定参数组合。尚不支持 AVC B 帧编码。

用 H.264、VP9 和 AV1 输入做 7 组转码，覆盖 320×192 至 4K。QP 24、关键帧间隔 6、12 或 24，共 408 帧，其中 26 帧 IDR、382 帧 P。另测 12 帧全 IDR。每组走三条路径，分别为 FFmpeg `h264_vaapi`、原生 PRIME 输入、软件解码后 CPU 上传。三条路径产生的 H.264 码流逐字节一致，软件独立解码成功，最低单帧平均 PSNR 为 46.84 dB。该测试验证画面和帧序，未测音视频同步、实时吞吐或 Plex 客户端兼容性。

早期编码试验有一次 GPU 完成等待失败。补上统计与状态缓冲区后，后续完整测试通过。客机日志无法单独判断宿主是否触发 TDR。

### H.264 平均码率与时间基准

`VA_RC_AVBR` 从调用方读取目标比特率、收敛窗口和帧率，依据已完成帧的字节数调整后续帧的 QP。CPU 只做逐帧预算计算，像素和参考图像留给硬件。无需二次编码。此模式不保证单帧上限、严格恒定码率或任意精度，极端场景会受 QP 10–51 限制。HEVC 另有下文的 AVBR 模式。CQP 和 AVBR 都把 VA 提供的帧率写入 AVC SPS 的 VUI，独立编码接口可在第一帧前调用 `gpup_encode_framerate`。

以下各档均为 24 帧/秒、240 帧、10 个 IDR 与 230 个 P 帧。720p 使用连续样片，1080p 和 4K 分别重复 24 帧与 12 帧的闭合 GOP 样片。按整条裸流的字节数计算码率。软件解码按原时间轴比较，未强制改帧率。

| 尺寸 | 目标 Mbps | 实测 Mbps | 最低单帧平均 PSNR |
| --- | --- | --- | --- |
| 720p | 1、2、4、6 | 0.9993、2.0008、3.9971、6.0055 | 36.94 dB |
| 1080p | 4、8 | 4.0059、8.0032 | 42.43 dB |
| 4K | 16、32 | 16.0241、31.9983 | 42.10 dB |

另用四部 HDR10 影片各取 240 帧，分别关闭和启用 PGS 叠加，转为 BT.709 SDR。8 段实测 4.009–4.020 Mbps，目标 4 Mbps。独立解码共 1,920 帧，均读出 24000/1001 帧率。只测了 FFmpeg 视频链路，该组未验证播放器、音频或音画同步。

## 应用如何找到驱动

Plex 与系统 FFmpeg 测试使用同一份 `gpup.so`。系统 libva 和 GBM 使用标准驱动名称。Plex 会重置子进程的 VA 搜索目录和 OpenCL 选择。为此另行构建两份开源用户态接口库，限于独立的 musl 服务环境。测试不修改应用的安装文件，不向 Plex 缓存写入驱动硬链接，无驱动目录挂载、预加载库或转码代理。影片库仍需按正常方式提供。

- [libdrm](../compat/libdrm/gpup-id.patch) 保留虚拟 PCI 地址和节点。只在微软虚拟设备、DRM 名为 `gpup`、单一适配器且查询成功时，按 [D3DKMT_DEVICE_IDS](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/ns-d3dkmthk-_d3dkmt_device_ids) 返回硬件标识。多适配器或查询失败时保留原值。
- [libva](../compat/libva/gpup-loader.patch) 在唯一 DRM 驱动名为 `gpup` 时，优先通过动态库搜索路径查找 `gpup_drv_video.so`。仅在显式设置 `GPUP_MEDIA_ICD=1` 时，它还会在进程内将 `OCL_ICD_FILENAMES` 指向同一份驱动。这一步须早于首次初始化 OpenCL。
- 用 [构建脚本](../scripts/build-gpup-compat.sh) 生成 `libdrm.so.2` 与 `libva.so.2`。另需 musl-gcc、已生成的 libva 头文件和 Linux x86-64 UAPI。指定绝对路径，使用新的输出目录。

```bash
export DRM_SRC=/path/to/libdrm-2.4.124 VA_SRC=/path/to/libva-2.22.0
export VA=/path/to/libva-dev/usr/include DXG=/path/to/include/uapi/misc
bash scripts/build-gpup-compat.sh "$BUILD/compat"
```

测试将两份接口库和名为 `gpup_drv_video.so` 的原生驱动放入同一管理员控制、服务只读的独立目录。仅在该服务中把此目录放到原有库路径之前，并设置上述开关。禁止用这些 musl 库覆盖发行版或应用内置文件。服务原有的库搜索目录仍需保留。

通过原版服务器发起 DASH 请求。1080p 档的一段 SDR 和四段 4K HDR10 片源各取 36 秒，四段 HDR 输出均自动使用 VA 硬解、GPU 缩放、`tonemap_opencl`、H.264 硬编码。各段耗时 16.5 到 18.4 秒。五段共 4,320 帧独立解码通过。此前直接指定 `tonemap_vaapi` 的结果与本次自动选择分开记录。另测较低码率档的音视频分段，服务器会按片源决定实际输出尺寸。客机实验尚未覆盖完整影片、所有字幕模式或真实手机和平板播放。

- `vaPutImage` 增加 NV12 和 P010 上传。8 组共 88 帧，64 帧用 VEBOX，其余由 CPU 排列，下载后有效像素与软件解码一致。这是显式上传测试，不能计入零拷贝。

## HEVC 硬编码与回读

`VAProfileHEVCMain` 对应 NV12，`VAProfileHEVCMain10` 对应 P010。两个配置都提供 `VAEntrypointVLD` 和 `VAEntrypointEncSliceLP`。主画面从解码或缩放表面经 PRIME 直接送入 VDEnc。VA 客户端提供 VPS、SPS、PPS、可选前缀 SEI 和切片头，HCP 与 VDEnc 生成压缩数据。CPU 仍负责打包命令、同步、处理码流和封装。

当前编码器限定为 128×64 至 3840×2160、偶数宽高、4:2:0、64×64 CTU、单切片、CQP 10–51、AVBR 或 CBR。使用 `-bf 0`，FFmpeg 把预测帧写成低延迟 GPB。两个参考列表都指向上一帧，不依赖未来画面。仅测过 QP 24、GOP 1 到 120 的部分组合。尚未实现多参考、分块和帧重排序。CBR 使用逐帧反馈，在允许填充且有足够空间时追加 HEVC FD_NUT。短片平均码率不能保证每个分片都命中目标。

| FFmpeg 7.1.6 硬编码输出 | 帧数 | IDR | GPB | 相对输入的最低单帧平均 PSNR |
| --- | ---: | ---: | ---: | ---: |
| Main，含全关键帧对照 | 408 | 27 | 381 | 45.70 dB |
| Main 10 | 88 | 10 | 78 | 45.46 dB |

另测 `VA_RC_AVBR`。解析应用提供的 PPS 和切片头，校验支持的字段后重写切片 QP 差值。Main 和 Main 10 各测 720p、1080p、4K，目标分别为 3、6、24 Mbps。6 组共 1,416 帧，整段平均码率偏差不超过 0.26%，最低单帧平均 PSNR 为 44.15 dB。短片结果不代表直播瞬时峰值。

每帧经过独立软件解码和新驱动硬解再下载，两份 NV12 或 P010 的 SHA-256 均一致。PSNR 比较的是有损编码前后画面。测试分开检查硬件解码正确性与编码失真。转码本身的 VA 下载次数为零。

早期关键帧试验遇到 GPU 等待失败。为低延迟模式的参考槽绑定实际缓冲区后，常规样片通过。128×64 和 320×64 的单行 CTU 请求出现等待超时。现在仅对编码高度为 64 的 HEVC 图片增加一次 GPU 补边，重复底部亮度与色度行，送入 72 行。驱动改写关键帧前缀中的单层 Annex B SPS，保留原有裁剪、VUI 和后续 NAL，按 4:2:0 单位增加底部裁剪。客户端必须提供匹配的打包 SPS。未支持的头部在提交前拒绝。该路径增加一次 GPU 表面写入，无 CPU 回读。

六组 MP4 共 528 帧，覆盖 128×64、130×64、320×64、854×64、128×66 和两种位深。显示尺寸、帧数、关键帧间隔和软硬解码的原始像素一致，最低单帧平均 PSNR 为 40.59 dB。另测 100 次重开、每次 12 帧的 128×64 转码，输出摘要一致，模块引用计数回到零。

完成等待用单调时钟，短任务先短暂休眠，最长等待预算为 1.5 秒。移除哨兵、超时或完成标记不匹配时，驱动停止使用失效队列。VA 编码器清除陈旧输出，拒绝沿用丢失的参考图像，下一次提交 IDR 时重建上下文。白盒测试在空闲队列模拟这三种状态，得到可独立解码的 4 个 IDR 和 4 个 P 帧。真实在途设备移除、系统级重置和应用自动重试仍待验证。

## AV1 硬编码与回读

`VAProfileAV1Profile0` 与 `VAEntrypointEncSliceLP` 支持 NV12 和 P010，要求 64×64 超块、单 tile、关键帧与前向预测帧、`-bf 0`。使用 FFmpeg 7.1.6 生成的序列头和帧头，编码器校验参考图像、有效尺寸和滤镜参数。仅测逐行 4:2:0、固定偶数宽高、320×192 至 3840×2160 的部分组合。未覆盖 B 帧、分块、动态分辨率和严格恒定码率。

- 使用三组重建、运动矢量及缩小图像缓冲区。写入新帧时保留 LAST 和 GOLDEN。单独轮换两份概率表。AVBR 根据已编码字节数选择下一帧的量化索引，同时更新帧头与硬件命令。CPU 做码率反馈和封装，转码阶段 VA 回读计数为零。
- CQP 使用 `-global_quality 90 -g 12`。8 组共 352 帧，其中 30 个关键帧、322 个 P 帧。libdav1d 独立解码通过，最低单帧平均 PSNR 为 43.88 dB。
- AVBR 使用 24 fps、GOP 24，8 位与 10 位各测试 720p、1080p 和 4K，目标分别为 3、6 和 24 Mbps。6 组共 1,416 帧，其中 59 个关键帧、1,357 个 P 帧。全部时间戳、帧型及两种解码的逐帧 SHA-256 一致，最低单帧平均 PSNR 为 45.20 dB。去除 IVF 封装开销后整段平均码率偏差小于 0.03%。多组使用闭合短片重复输入，不能据此预测任意片源的误差。
- 早期批次出现宿主媒体页错误与挂起。按 Arrow Lake 设置关键帧类型和行缓存，使用 Xe_LPM_plus 的 AVP 刷新位，显式覆盖通用打包器中预先启用的顶部和源图片预取参数。补齐两帧引用后才完成上述连续测试。离线检查覆盖 4,080 组命令、2,295 次量化字段改写及异常输入。设备状态查询成功无法排除宿主发生过超时。

## 连续负载

AV1 调试前构建的实验版本使用 720p、24 fps、3 Mbps，HEVC 持续 3,609 秒共 86,640 帧，前 1,809 秒同时运行 H.264 共 43,440 帧。两路软件解码检查帧数、时间戳和画面尺寸通过，转码阶段没有 VA 下载。同期另有 AV1 试验触发宿主故障。该结果只说明两路输出完成，仍需单独复测最终版本的长时间稳定性。

## GPU 缩放和 HDR10 转 SDR

`VAProfileNone` 与 `VAEntrypointVideoProc` 接收同一显示连接的已完成解码表面。用 3D 管线分别写亮度和色度，两次绘制合成一次提交。支持原点开始、宽高均为偶数且不超过 3840×2160 的逐行画面，尺寸由请求给出。混合限下文的全画幅字幕。尚未支持旋转、偏移矩形、通用 VA 滤镜或跨设备输入。输出宽度 854、1366 等也能继续送给 VA 硬编码。

| 请求 | 已验证的行为 |
| --- | --- |
| NV12 或普通 P010 到 NV12 | 默认双线性缩放，fast 使用最近邻。普通 10 位降至 8 位不执行色调映射 |
| P010 到 P010 | 默认双线性缩放，按 10 位取整并清零低 6 位。fast 使用最近邻保留原始样本。另测 HDR10 静态元数据，见下文 |
| 有限范围 BT.2020 非恒定亮度 PQ 到有限范围 BT.709 | 必须显式请求目标色彩参数。P010 读入，GPU 同时缩放与转色，输出 NV12。编码器写入表明有限范围和 BT.709 的 H.264 SPS |

[像素着色器](../native/gpup/prepare-pq.py) 按 ST 2084 还原光强，在线性空间转换原色，再以最亮分量为基准压缩高光。目标为 100 尼特、理想黑位、显示伽马 2.4。算法采用固定曲线和居中采样。它没有利用动态元数据、母版峰值或环境光信息。暂不支持 HLG 转 SDR、Dolby Vision 动态映射或全范围 HDR。对声明为 PQ 但未请求转换的 NV12 输出返回错误。缺失色彩信息时无法自动辨认 HDR。

合成样片覆盖 13 组共 200 帧，含等尺寸、放大、非整数比例缩放、4K 到 1080p 和 P010 保留。最近邻要求来自同一源像素，等距位置允许任一相邻像素。普通双线性最大误差为 2 个 8 位色阶。28 帧 PQ 转 SDR 与 [独立双精度参考](../tests/gpup/check-pq.c) 相差最多 1 个色阶。另送入 H.264 硬编码 140 帧，转码过程的下载计数为 0。

另用四段 4K HEVC Main 10 实片，各取 64 帧走 HDR10 基础层到 H.264 SDR。输出为 1920×1080、1920×802 或 1920×804。独立软件解码全部 256 帧。每段抽查前 12 帧，编码前与参考公式的 Y、Cb、Cr 最大偏差为 1。编码后对照编码前的 NV12 数据，最低单帧平均 PSNR 为 42.95 dB。校验使用单独的读回步骤。这些测试只验证短视频流和选定算法的数值结果，未评价显示器观感或客户端播放。

对同四部片各另取 720 帧，使用 FFmpeg 7.1 的 `-fps_mode passthrough -enc_time_base:v demux` 保留片源时间精度，封装为只含视频的 MP4。2,880 帧经过 GPU 转色和硬编码。每段用软件解码为 720 帧，输出时间戳严格递增。四次运行各用 4.00 至 5.22 秒，含启动、定位和读写。结果来自短片段，可能命中缓存，无法推断长时间播放和多路并发性能。测试版 FFmpeg 读取其中三份 MKV 时提示不支持的编码类型，仅复制视频也能复现。这三份文件均有压缩的 PGS 字幕轨道。

三组 P010 双线性采样对照共 64 帧，分别为 640×360 → 432×244、1280×720 → 854×480 和 3840×2160 → 1920×1080。第一组与上表缩放复验重叠。逐项核对输出的低 6 位和坐标插值结果，最大偏差依次为 2、2、1 个 10 位色阶。

## 位图字幕与 HDR

同一个 VA 连接允许三个视频处理上下文，支持把转色、缩放和字幕叠加分开执行。额外图像槽只在使用时分配像素存储。直接指定 `tonemap_vaapi`、`scale_vaapi` 和可选的 `overlay_vaapi`，四部 HDR10 片源分别开关 PGS 字幕共 768 帧通过独立解码。服务器自动点播仍可能使用 CPU 转色。字幕阶段把一个 BGRA 画布混合到有限范围 BT.709 NV12 表面上。画布从左上角铺满目标，暂不支持任意位置的矩形、文字排版或直接在 PQ 表面叠字幕。字幕和视频的显示宽高比不同时，应先按片源准备合适的画布，避免字形变形。

PGS 由 FFmpeg 在 CPU 解压并生成位图。FFmpeg 7.1.6 的 `overlay_vaapi` 对带透明度的输入设置预乘标志，所以先对未预乘的 PGS 调色板颜色应用 `premultiply`。经 `vaPutImage` 上传字幕，未变化的画布可以复用。GPU 按像素透明度和全局透明度混合亮度与色度。每个处理阶段都写独立的 GPU 表面。视频帧无需下载到 CPU，字幕上传与压缩码流仍需 CPU 传输。

- 透明、红、半透明蓝、绿四种图样重复三轮。12 帧的全透明区域逐字节不变，其余 Y、Cb、Cr 与独立公式相差不超过 1 级。
- 四段 4K HDR10 实片各截取 144 帧，比较同一字幕轨打开和关闭时的 H.264 和 HEVC SDR 输出。每个输出均核对帧数、时间戳和 BT.709 标记。首帧没有字幕时两版一致。按原尺寸稀疏抽查亮度，显著变化集中在下方。该检查不能确认字幕翻译、每个字形或每个时间点。
- 另取每段 72 帧保留 HDR10 基础层，转为 P010 并编码为 HEVC Main 10。检查输出的 BT.2020、PQ、母版显示信息和内容亮度信息。仅比较每段首个视频包的静态 SEI。未验证 Dolby Vision 或 HDR10+ 动态元数据，也未验证播放器显示效果。

## 原生三角形与早期 Vulkan 离屏探针

这一节只描述 `vk_probe.c` 和专用三角形测试。完整构建不链接 `vk_probe.o`，改由 [ANV 后端](IRIS.zh-CN.md) 处理 Vulkan 图形管线与 Wayland 交换链。

`gpup_3d_draw` 接受一组顶点、纹理坐标和一张最高 128×128 的 BGRA8 纹理。当前支持整数屏幕坐标和固定最近邻采样程序，背景由 CPU 初始化。测试用两枚三角形拼接矩形，再覆盖一枚镜像纹理三角形，检查边界、重叠顺序和行尾填充。128×96、854×480、1366×768、1920×1080、3840×2160 均逐像素通过。尚未验证深度、模板、多重采样和窗口呈现。

系统 Vulkan 加载器使用临时 ICD 清单，指向 VA 使用的同一个驱动文件。`vkCmdCopyBuffer` 覆盖 64、4,352、49,152、1,048,576 和 8,388,608 字节，每档 4 次。另用 `vkCmdClearColorImage` 清屏，以 `vkCmdBlitImage` 在 93×53 的源图上绘制偏心色块，最近邻缩放到 320×180 的不同目标区域，再用 `vkCmdCopyImageToBuffer` 回读。8 轮合计检查 460,800 个像素、目标外保护区及 VkFence 的等待、超时和复位。另在 93×53、854×480、1366×768、1920×1080 依次执行缓冲区上传、图像间复制和读回，验证每行的有效像素和填充。所有测试共完成 72 批 GPU 命令。

这个私有 ICD 只实现上述 Vulkan 1.0 调用子集。队列同步完成，VkFence 在 CPU 确认 GPU 完成后置位。缓冲区复制的偏移与大小须为 64 字节的倍数。设备内存池共 32 MiB，按连续的 1 MiB 块分配，每次最多 16 MiB。图像限单层单级 BGRA8，单边最多 2048 像素。只支持全源图像的最近邻缩放。整图上传和下载的缓冲区行距须按 16 个像素向上对齐，偏移按 64 字节对齐。暂无线性过滤、通用 `vkCmdDraw`、计算管线、信号量或交换链。三角形测试使用自有接口。未通过 Vulkan 一致性认证，请勿安装为默认 ICD。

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

正式部署请运行[统一构建](IRIS.zh-CN.md)。下面是旧的分项测试流程，供复现文中历史样本。用户态构建需要 GCC 14 或兼容工具链、Ninja、Python 3、Mesa 生成工具所需的 Python 包、libdrm 与 libva 2.22 头文件。准备 [Mesa 和 IGT 2.0](../NOTICE.md) 源码以及 Intel IGC 2.43.9 中的 `iga64`。另需 [Intel ocloc 26.44.40734.8](https://github.com/intel/compute-runtime/releases/tag/26.44.40734.8) 和 IGC 2.43.9+23453 的 OpenCL 编译库。构建时组装像素着色器并编译计算程序。离线生成脚本校验整个计算内核的指令摘要，工具版本不匹配时停止构建。运行时无需组装器或编译器。IGT 使用 [Debian 上游归档](https://deb.debian.org/debian/pool/main/i/intel-gpu-tools/intel-gpu-tools_2.0.orig.tar.xz)，SHA-256 为 `ab060a2652509e3bbaeb19d8b227c3b063074c9a905a37508830360435d2bb8f`。状态生成脚本依赖该版本的函数布局。

```bash
export MESA=/path/to/mesa
export IGA64=/path/to/iga64
export OCLOC=/path/to/ocloc
export IGT=/path/to/igt-gpu-tools-2.0
export DXG="$WSL_SRC/include/uapi/misc"
scripts/build-gpup-native.sh "$BUILD/user"
nm -D --defined-only "$BUILD/user/gpup.so"
```

`gpup_drv_video.so` 是 libva 识别的符号链接，指向同目录下唯一一份驱动 `gpup.so`。使用非系统头文件时可设置 `VA` 和 `DRMINC`，分别指向含有 `va/` 与 `drm.h` 的目录。

## 更换宿主驱动时先核对结构

本实现仅覆盖小端 x86-64 客机、已验证的 7D67 驱动组合及当前使用的两种记录。设备编号相同无法保证私有结构不变。换版本前请先运行下面的独立测试，将对应版本的 Intel 库放入测试进程的加载路径。比较程序不打开 GPU。没有匹配的参考库或对照失败时，请先检查结构差异，避免向未知版本提交命令。

仅此对照程序需要 G++、[compute-runtime 26.44.40734.8 和 gmmlib 22.10.2](../NOTICE.md) 头文件。它对 0 至 5 六个节点分别比较 512 组上下文和 512 组提交头，包含完整填充字节。本机共 6,144 条记录完全一致。驱动本身没有运行时探测私有结构版本的机制。

```bash
export NEO=/path/to/compute-runtime
export GMM=/path/to/gmmlib
g++ -std=c++20 -O2 -I"$GMM/Source/inc/umKmInc" -I"$NEO/shared/wsl_compute_helper/source" \
  -Inative/gpup tests/gpup/check-abi.cpp -ldl -o "$BUILD/check-abi"
LD_LIBRARY_PATH=/path/to/intel-reference-library "$BUILD/check-abi"
```

## 复验

使用 FFmpeg 7.1、libavformat 61、libavcodec 61、libavutil 59、对应开发包，系统 Vulkan 加载器 libvulkan.so.1、OpenCL 加载器 libOpenCL.so.1，系统 libgbm.so.1 和 libva.so.2，以及带 libx264、libx265、libvpx、libaom 和软件 AV1 解码器的样片生成工具。Vulkan 头文件取自固定版本的 Mesa。测试工具 `render` 调用驱动的 3D 接口。`decode.so` 仅供 Python 从 FFmpeg 硬件帧取出 VA 表面编号，驱动不依赖它。

```bash
tests/gpup/build-tests.sh "$BUILD/user"
tests/gpup/samples.sh "$BUILD/samples"
tests/gpup/hevc-samples.sh "$BUILD/hevc"
tests/gpup/hevc-extra.sh "$BUILD/hevc-extra"
tests/gpup/more-samples.sh "$BUILD/more"
tests/gpup/pq-samples.sh "$BUILD/pq"
```

以下操作只在已经临时加载该模块、确认没有 `/dev/dxg` 的测试机上执行。保持测试目录私有。脚本检查文件生命周期、绘制、直接硬解、跨进程共享、缓存淘汰、解码进程提前退出和 P010 数据。FFmpeg 不在默认搜索路径时可用环境变量 `FFMPEG` 指定可执行文件。只给第一个样片目录时跳过 HEVC。脚本不会加载内核模块或解绑设备。`recovery` 在空闲上下文中模拟故障，预期会打印三条错误诊断。独立解码应得到 8 帧。

```bash
repo="$PWD"
cd "$BUILD/user"
"$repo/tests/gpup/verify.sh" "$BUILD/samples" "$BUILD/hevc" "$BUILD/hevc-extra"
"$repo/tests/gpup/verify-more.sh" "$BUILD/more"
verify="$repo/tests/gpup/verify-encode.sh"
"$verify" "$BUILD/samples/b1.264" 320 192 12 6
"$verify" "$BUILD/samples/m1.264" 640 360 24 12
"$verify" "$BUILD/samples/long.264" 1280 720 240 24
"$verify" "$BUILD/samples/h1.264" 1920 1080 24 12
"$verify" "$BUILD/samples/u1.264" 3840 2160 12 6
"$verify" "$BUILD/more/640x360-vpx-vp9.mkv" 640 360 48 12
"$verify" "$BUILD/more/640x360-aom-av1.mkv" 640 360 48 12
"$verify" "$BUILD/samples/b1.264" 320 192 12 1
"$repo/tests/gpup/verify-scale.sh" "$BUILD/samples" "$BUILD/hevc" "$BUILD/pq"
"$repo/tests/gpup/vk-copy.sh"
./nodes --signals
./nodes --check-slots
./engines
python3 -B "$repo/tests/gpup/compute.py"
export LIBVA_DRIVERS_PATH="$PWD" LIBVA_DRIVER_NAME=gpup
export GBM_BACKENDS_PATH="$PWD"
# prime-pool.so 仅为 FFmpeg 分配外部测试缓冲区，不属于交付驱动。
for clip in "$BUILD/samples/b1.264" "$BUILD/hevc/p10.hevc"; do
    python3 -B "$repo/tests/gpup/gbm-media.py" "$clip" "${clip%.*}.ref"
    python3 -B "$repo/tests/gpup/cl-media.py" "$clip" "${clip%.*}.ref"
    for layout in tile4 linear preexport linear-mod; do
        python3 -B "$repo/tests/gpup/prime-pool.py" "$clip" "${clip%.*}.ref" "$layout"
    done
done
python3 -B "$repo/tests/gpup/cl-plane.py" "$BUILD/samples/b1.264" "$BUILD/samples/b1.ref"
python3 -B "$repo/tests/gpup/cl-plane.py" "$BUILD/hevc/p10.hevc" "$BUILD/hevc/p10.ref" early
"$repo/tests/gpup/verify-cl-encode.sh" "$BUILD/samples/long.264" "$BUILD/samples/long.ref" 1280 720 240
for height in 720 1080 2160; do
    "$repo/tests/gpup/verify-avbr.sh" "$BUILD/samples" "$height"
done
"$repo/tests/gpup/verify-tiny.sh" "$BUILD/samples" "$BUILD/hevc"
"$repo/tests/gpup/parallel.sh" "$BUILD/samples/long.264"
./recovery >recovery.264
"${FFMPEG:-ffmpeg}" -v error -nostdin -xerror -i recovery.264 -f framehash -
```

如果客机没有软件 AV1 解码器，可以用另一台机器的 libdav1d 从同一文件生成参考图像，并将其作为 `verify-encode.sh` 的第六个参数。下面的第一条命令在有 libdav1d 的机器上运行。

```bash
ffmpeg -nostdin -v error -xerror -c:v libdav1d -i "$BUILD/more/640x360-aom-av1.mkv" -pix_fmt nv12 -f rawvideo av1.nv12
"$verify" "$BUILD/more/640x360-aom-av1.mkv" 640 360 48 12 av1.nv12
```

单独复验标准 VA 硬件转码时，不需要 Python 测试程序。

```bash
LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ffmpeg -nostdin -xerror \
  -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
  -i "$BUILD/samples/long.264" -an -c:v h264_vaapi -profile:v high -low_power 1 \
  -rc_mode CQP -qp 24 -bf 0 -g 24 -async_depth 1 out.264
```

使用明确标有有限范围 BT.2020 非恒定亮度和 PQ 的 4K HEVC 输入，以下命令适用于 16:9 片源。其他宽高比应相应调整目标尺寸。输出是无音频的测试 MP4。

```bash
LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ffmpeg -nostdin -xerror \
  -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
  -i "$BUILD/pq/pqu.hevc" -an \
  -vf 'scale_vaapi=w=1920:h=1080:format=nv12:out_color_matrix=bt709:out_color_transfer=bt709:out_color_primaries=bt709:out_range=limited' \
  -c:v h264_vaapi -profile:v high -low_power 1 -rc_mode CQP -qp 24 -bf 0 \
  -g 24 -async_depth 1 -fps_mode passthrough -enc_time_base:v demux sdr.mp4
```

独立核对 FFmpeg 的 VA 路径时，可在同一个输出目录运行以下命令并将每行最后一项与 `h1.ref` 对照。这里显式下载帧用于校验。

```bash
LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD" ffmpeg -nostdin -xerror \
  -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi \
  -i "$BUILD/samples/h1.264" -vf hwdownload,format=nv12 -pix_fmt nv12 \
  -c:v rawvideo -hash sha256 -f framehash -
```

硬编码复验需要 FFmpeg 7.1.6 启用 VA-API、`hevc_vaapi`、`av1_vaapi`、IVF 封装与解封装、`psnr` 和软件 HEVC 解码器。AV1 的 check 步骤另需 libdav1d 与 ffprobe，可携带同一批输入样片和整个结果目录到另一台机器独立运行。下列脚本从 `$BUILD/user` 运行，`repo` 与上文相同。HEVC 脚本以标准样片扩展名区分 8 位 H.264 与 10 位 HEVC 输入。每组分别复查帧数、关键帧数量、编码路径的下载计数、回读摘要和最低单帧 PSNR。

```bash
./state
./av1-pack  # 只验证命令打包，不访问设备
./render /dev/dri/renderD128 list
python3 -B "$repo/tests/gpup/cl-buffer.py"
bash "$repo/tests/gpup/verify-transfer.sh" "$BUILD/samples" "$BUILD/hevc"
bash "$repo/tests/gpup/verify-av1.sh" encode "$BUILD/samples" "$BUILD/hevc" "$BUILD/av1-results"
bash "$repo/tests/gpup/verify-av1.sh" check "$BUILD/samples" "$BUILD/hevc" "$BUILD/av1-results"
bash "$repo/tests/gpup/verify-hevc-avbr.sh" "$BUILD/samples" "$BUILD/hevc"
hevc="$repo/tests/gpup/verify-hevc.sh"
for spec in 'b1 12 1' 'b1 12 6' 'm1 24 12' 's1 36 12' 'b2 48 24' 'h1 24 12' 'u1 12 6' 'long 240 120'; do
    set -- $spec
    "$hevc" "$BUILD/samples/$1.264" "$2" "$3"
done
for spec in 'p10 12 6' 'b10 24 12' 'hd10 36 12' 'f10 12 6' 'u10 4 4'; do
    set -- $spec
    "$hevc" "$BUILD/hevc/$1.hevc" "$2" "$3"
done
"$repo/tests/gpup/verify-overlay.sh" "$BUILD/samples/b1.264"
```

对已获授权的 16:9 片源，下面的示例选第一条 PGS 字幕，假设其画布是 1920×1080，时间点为 480 秒。片源以 BT.2020 PQ 标记。FFmpeg 需启用 zlib、`pgssub`、`premultiply`、`hwupload`、`scale_vaapi` 和 `overlay_vaapi`。画布尺寸与字幕轨要按输入调整。避免初始空画面采用视频尺寸而首张字幕采用另一种尺寸。输出已转 SDR，用 `-sei 0` 避免附上原 HDR 亮度信息。只处理视频。

```bash
export LIBVA_DRIVER_NAME=gpup LIBVA_DRIVERS_PATH="$PWD"
ffmpeg -nostdin -xerror -init_hw_device vaapi=va:/dev/dri/renderD128 -filter_hw_device va \
  -hwaccel vaapi -hwaccel_device va -hwaccel_output_format vaapi \
  -canvas_size:s:0 1920x1080 -ss 480 -i "$INPUT" \
  -filter_complex '[0:v:0]scale_vaapi=w=1920:h=1080:format=nv12:out_color_matrix=bt709:out_color_transfer=bt709:out_color_primaries=bt709:out_range=limited[bg];[0:s:0]format=gbrap,premultiply=inplace=1,format=bgra,hwupload[sub];[bg][sub]overlay_vaapi=w=1920:h=1080[o]' \
  -map '[o]' -fps_mode passthrough -enc_time_base:v filter -frames:v 144 -an -sn \
  -c:v hevc_vaapi -sei 0 -low_power 1 -qp 24 -rc_mode CQP -bf 0 -g 24 -async_depth 1 sub.mp4
```

保留 HDR10 时单独测试 P010 输出。以下命令不烧录字幕。

```bash
ffmpeg -nostdin -xerror -init_hw_device vaapi=va:/dev/dri/renderD128 -filter_hw_device va \
  -hwaccel vaapi -hwaccel_device va -hwaccel_output_format vaapi -ss 480 -i "$INPUT" \
  -map 0:v:0 -vf scale_vaapi=w=1920:h=1080:format=p010 -fps_mode passthrough \
  -enc_time_base:v demux -frames:v 72 -an -sn -c:v hevc_vaapi -profile:v main10 \
  -low_power 1 -qp 24 -rc_mode CQP -bf 0 -g 24 -async_depth 1 hdr.mp4
```

## 后续工作

下一步验证更多 AV1 片源、长时间码率收敛、运行中移除设备、HDR 字幕、多路持续负载及音视频同步。Iris 已通过初步的 OpenGL ES 绘制与 Wayland 窗口验证，长时间运行、更多 Vulkan 应用、完整 WebGPU 与通用 OpenCL 程序仍需验证。在 Chromium、Plex 和桌面分别验收前，请保留原来的驱动环境。
