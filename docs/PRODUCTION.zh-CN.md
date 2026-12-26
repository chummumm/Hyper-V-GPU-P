# 受控节点部署与回归

适用范围为自管、可信工作负载的 Debian 13 amd64 客机，每台连接一块受支持的 Intel 核显。历史实机基线为 `8086:7D67`。新平台与测试范围见[设备表](BACKENDS.zh-CN.md)。给宿主更新安排维护窗口，在测试节点通过回归后再推广。项目不会修改 Windows 更新策略。不要将该驱动当成不可信多租户的隔离边界。当前[验收结果与缺口](VALIDATION.zh-CN.md)需随版本一起审阅。

## 安装 Debian 包

下方命令用于[从源码构建](PRODUCTION.zh-CN.md#构建与打包)的开发包，在生成的 packages 目录执行。Debian 包为 `hyperv-accelp`，DKMS 和内核模块均为 `accelp`，安装前缀为 `/opt/accelp`。升级前停止设备客户端，卸载旧模块后再加载新版。NPU 依赖见[单独说明](NPU.zh-CN.md)。使用已发布的 GPU 版请看 [v0.12.0 文档](https://github.com/chummumm/Hyper-V-Accel-P/tree/v0.12.0/docs)。

```bash
sha256sum -c SHA256SUMS
sudo apt-get -s install ./hyperv-accelp_0.13.0~dev1_amd64.deb "linux-headers-$(uname -r)"
sudo apt install ./hyperv-accelp_0.13.0~dev1_amd64.deb "linux-headers-$(uname -r)"
dkms status -m accelp
modinfo -F signer accelp
modinfo -F version accelp
```

从旧包迁移时，先检查模拟安装的结果。新包声明与旧主包和两份旧分包冲突并替换它们。v0.12.0 的卸载脚本会移除它登记的 gpup/0.6.0，独立手工安装的旧模块需要单独核对。安装器不强制卸载运行中的驱动。检查服务、脚本和自定义动态库搜索路径，改用新前缀。切换前确认能用已验证的旧包回退。

`linux-headers-$(uname -r)` 只匹配当前内核。主包依赖 `linux-headers-amd64`，用于跟随 Debian 标准 `linux-image-amd64` 更新。DKMS 在内核或头文件安装时自动重编模块。升级主包时也会为已安装且具备头文件的其他启动内核构建，避免升级驱动后下次开机缺少模块。使用其他内核系列时还要安装该系列的头文件。

系统更新后，在重启前核对下次开机的内核。下面的命令列出当前安装的各个内核。缺少模块时先补装对应版本的头文件，再运行 `sudo dkms autoinstall -k "$k"`，其中 `k` 为目标内核版本。

```bash
for image in /boot/vmlinuz-*; do
    k=${image#/boot/vmlinuz-}
    printf '%s  ' "$k"
    modinfo -k "$k" -F version accelp || echo 'check kernel headers and DKMS'
done
```

- 安装前核对运行内核、头文件、GPU-P 分配、设备占用及模块冲突。升级时先排空工作，确保客户端不会在切换过程中自动启动。默认安装脚本不会卸载正在使用的驱动。切勿强制卸载。
- 启用 Secure Boot 时，用本机 DKMS 的签名密钥。在需要注册公钥的客机上，核对本地证书指纹，通过客机的 MOK 流程注册并验证受信任状态。私钥只保存在客机。签名者非空还需确认内核接受加载。
- 主包将 DKMS 源码放在 `/usr/src/accelp-0.7.0`，设置 modules-load，配置与驱动放在 `/opt/accelp`。新内核启用前核查对应模块和签名。首次安装使用 `sudo modprobe accelp`。热切换仅在空闲时执行 `sudo modprobe -r accelp && sudo modprobe accelp`。确认磁盘和运行版本均为 0.7.0。
- 从手动安装迁移时，先运行 `type -a accelp-video accelp-wayland`。核对 `/usr/local/bin` 中的同名脚本是否仍有服务依赖。只清理已确认过期且没有引用的副本，安装器不删除自建脚本。包内 `/usr/lib/modules-load.d/accelp.conf` 负责开机加载。检查 `/etc/modules-load.d` 中是否存在同名覆盖项。
- 安装包登记[系统 Vulkan 清单](IRIS.zh-CN.md#系统-vulkan-清单)及 VA 驱动名，使用 `/etc/ld.so.conf.d/00-accelp.conf` 让整台客机优先加载 `/opt/accelp/lib` 内的图形库。遇到不同内容的已有清单、同名库冲突或由别处管理的接口库，先核实归属。原有服务的库搜索路径和媒体目录继续由管理员管理。Plex 的配置见[应用说明](IRIS.zh-CN.md#plex)。

```bash
cat /sys/module/accelp/version
accelp-probe --report /dev/dri/renderD128
accelp-run vainfo --display drm --device /dev/dri/renderD128
accelp-run vulkaninfo --summary
cat /sys/module/accelp/parameters/stats_queries
dpkg --verify hyperv-accelp
```

`accelp-run` 在本次进程内选择 Vulkan、GLVND、GBM、libva、媒体 ICD 和 Intel 编译器。`accelp-rusticl` 单独选择 Iris 计算后端和私有 LLVM 库，无须替换发行版 Mesa 或向全局加载路径添加 LLVM。需要 Weston 的应用另见[应用指南](IRIS.zh-CN.md)。应用沙箱可能过滤环境变量。apt 升级后核对运行内核、DKMS、加载器、入口 inode 和实际应用。

## 诊断与恢复

先读[接口及失效契约](UAPI.zh-CN.md)。遇到异常，先保留时间、应用错误和内核错误码，再停止向失效设备提交。重建设备和资源后做小负载验证，重复失效的节点应移出调度。若需恢复其他版本，确保运行模块与用户态来自同一版本。

```bash
cd /sys/module/accelp/parameters
grep . generation open_files bound_bytes live_allocations live_fences bound_limit_mb total_limit_mb quota_refusals device_losses host_probes
```

默认单个打开文件的堆绑定上限 2048 MiB，客机合计 3072 MiB。可在加载时设置 `bound_limit_mb` 和 `total_limit_mb`。按部署预算留出余量。这两个限制只计算驱动跟踪的绑定字节，无法代替宿主实时分区预算。原版 htop 和 top 的配置见[监控指南](MONITORING.zh-CN.md)。`stats_queries` 记录实际尝试的引擎统计请求，`stats_errors` 记录失败次数。

## 构建与打包

在仓库根目录执行。先按[内核与媒体构建](NATIVE.zh-CN.md#构建)、[图形构建](IRIS.zh-CN.md#构建)和 [musl 接口库](NATIVE.zh-CN.md#应用如何找到驱动)准备依赖。需要 Rust、bindgen、LLVM/Clang 21、CMake、Git、SPIR-V 工具、LLVM SPIR-V Translator 21、musl-gcc 和 dpkg-deb。使用匹配的 Mesa 26.3.2、libdrm 2.4.124、libva 2.22、IGT 2.0 和固定的 WSL 源码。安装发行包的客机无需准备这些构建工具。

| `DEPS` 内的路径 | 输入 |
| --- | --- |
| `licenses/` | 图形、视频与接口库等依赖的第三方许可 |
| `runtime/`、`runtime-licenses/` | [Rusticl 运行库](../packaging/rusticl-runtime.sha256)中的四个文件及对应许可 |
| `compiler/usr/`、`igc-license` | [媒体编译器清单](../packaging/compiler.sha256)中的 ocloc、IGC、GMM 文件、SONAME 链接及许可 |

```bash
git clone --branch llvm_21 https://gitlab.freedesktop.org/karolherbst/mesa-libclc.git
export MESA_LIBCLC_SRC="$PWD/mesa-libclc"
git -C "$MESA_LIBCLC_SRC" checkout --detach 7e18d1f0215c862f6d6aca5b31d6a2fd9e355066
export LLVM_CONFIG=llvm-config-21 LLVM_SPIRV=llvm-spirv-21
export WSL_SRC=/path/to/WSL2-Linux-Kernel MESA=/path/to/mesa-26.3.2
export DRM_SRC=/path/to/libdrm-2.4.124 VA_SRC=/path/to/libva-2.22.0
export VA=/path/to/libva-dev/usr/include IGT=/path/to/igt-gpu-tools-2.0
export IGA64=/path/to/iga64 OCLOC=/path/to/ocloc
export DEPS=/path/to/dependencies OUT="$PWD/gpup-release"
scripts/build-gpup-deb.sh "$DEPS" "$OUT"
tests/gpup/check-package.sh "$OUT/packages"
```

[内置函数库构建脚本](../scripts/build-mesa-libclc.sh)只取该提交的 Git 归档，检查 LLVM 版本并生成 32 位和 64 位 SPIR-V。Rusticl 构建会校验这两份文件并将其静态嵌入。版本、摘要与许可随包交付。普通安装无需单独获取 mesa-libclc。Rusticl 的粗粒度 SVM 从 Iris 实际可用的虚拟地址区间分配，按 64 KiB 对齐，映射失败时会释放已预留的地址和资源。

`OUT` 须为尚不存在的目录。构建入口按顺序校验并准备 DKMS 源码，编译统一驱动、Rusticl、查询工具和两份 musl 接口库。它使用相同的 Mesa 源码生成两个计算入口，让普通视频进程无需载入 LLVM。最终只需分发 `packages/` 中的 `.deb` 和 `SHA256SUMS`。可通过 `SOURCE_DATE_EPOCH` 固定打包时间。

只重打包时，`scripts/package-gpup.sh "$OUT/stage" "$NEW_DEST"` 复用上述构建留下的文件。保留 `DEPS` 及暂存目录内的硬链接和符号链接。`NEW_DEST` 必须不存在。

## 测试入口

在独立工作目录设置私有磁盘 `TMPDIR`。CI 可运行 `WSL_SRC=/path/to/kernel tests/gpup/ci.sh`。它检查上游源码、补丁、UAPI 和本地策略。传入 `KERNEL_BUILD` 追加模块编译，传入 `MESA` 追加 Mesa 全套补丁试应用。需要 C 编译器、libdrm 开发头文件、patch，编译模块另需 Linux 构建工具。

将 `GPUP_TEST_LIBDIR` 指向已构建或解包的 `accelp.so` 所在目录可校验驱动文件、VA、Vulkan、GBM 和媒体 OpenCL 的入口。该项使用真实共享库与模拟的 DRM 应答，不需要显卡。设置 `GPUP_TEST_MEDIA=1` 并提供图形构建使用的 `MESA`、`IGT`、`OCLOC`、`IGA64` 和依赖，可检查各代命令、VPP、内置计算程序和即时编译。可选的 `INTEL_MEDIA_SRC`、`FFMPEG_SRC`、`FFMPEG_BUILD`、`VVC_SAMPLES` 与 `GPUP_VVC_UHD` 用法见 [VVC 回归](VVC.zh-CN.md#离线回归)。新增平台的只读入口为 `accelp-probe --report /dev/dri/renderD128`。

实机只执行受信任的源码和构建产物。按[测试构建说明](IRIS.zh-CN.md)生成 objects，安装对应版本驱动，用专用空闲客机运行。请将 `TMPDIR` 设为当前用户专用且空间充足的磁盘目录。`contract` 将主动使它自己的一个文件失效，预期内核记录一次超时。并发检查只向本轮创建的子进程发送 SIGKILL。取消可选环境变量即可跳过相应项。

```bash
export GPUP_STRESS_CLIP=/path/to/720p-h264-at-least-4s.mkv GPUP_ROUNDS=3
export GPUP_CTS=/path/to/deqp-vk GPUP_TEST_RUSTICL=1
export GPUP_TEST_VK14=1 GPUP_TEST_TILE64=1 GPUP_TEST_1G=1
tests/gpup/smoke.sh "$PWD/gpup-build/objects"
```

上例包含 `7D67` 的扩展回归。`GPUP_TEST_VK14=1` 增测优先级、双设备渲染和受控失效，后者会再增加一次 `device_losses`。`GPUP_TEST_TILE64=1` 检查 509×277、720p 和 1080p 三种尺寸的 4× MSAA 像素和命令中的 Tile64 状态，另开 `GPUP_TEST_1G=1` 时也检查 4K。使用其他平铺格式的平台请省略此断言。`GPUP_TEST_1G=1` 还会绑定 1 GiB，先确认空闲内存至少有 1.5 GiB。两项附加检查都需要开启 `GPUP_TEST_VK14`。在清空测试客户端后对照 `open_files`、`bound_bytes`、`live_allocations` 和 `live_fences` 的基线。共享对象会保留到最后一份外部引用释放。

`GPUP_CTS` 指向可在客机正常运行的 Vulkan CTS 可执行文件或本地启动器。专用运行库仅限该进程。测试清单在 [cts.txt](../tests/gpup/cts.txt)。小配额测试需单独维护窗口，以 `bound_limit_mb=1` 加载模块后执行 `contract --quota`，测试后恢复正常上限。以上命令不触发宿主重置。
