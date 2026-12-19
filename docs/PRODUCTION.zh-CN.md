# 受控节点部署与回归

适用范围为自管、可信工作负载的 Debian 13 amd64 客机，每台连接一块受支持的 Intel 核显。历史实机基线为 `8086:7D67`。新平台与测试范围见[设备表](BACKENDS.zh-CN.md)。给宿主更新安排维护窗口，在测试节点通过回归后再推广。项目不会修改 Windows 更新策略。不要将该驱动当成不可信多租户的隔离边界。当前[验收结果与缺口](VALIDATION.zh-CN.md)需随版本一起审阅。

## 安装 Debian 包

下面的安装命令针对 v0.9.0。当前源码打包生成 `0.10.0~xe1`，含 DKMS 0.5.0 和 `/usr/bin/gpup-probe`。新增设备需要该版本的内核及用户态，不能用历史包单独替换其中一项。测试候选包时请在下方安装命令中使用实际文件名。

选择[同一发行版](https://github.com/chummumm/Hyper-V-GPU-P/releases/tag/v0.9.0)的 SHA256SUMS 和需要的 deb 文件。在专用下载目录中校验。仅安装图形和视频时只需主包。使用需要运行时编译的轻量媒体 OpenCL 时加装 compiler，使用 Rusticl 时加装 rusticl。后两者均依赖同版本主包。

```bash
sha256sum --check --ignore-missing SHA256SUMS
sudo apt install "linux-headers-$(uname -r)" dkms vainfo vulkan-tools
sudo apt install ./hyperv-gpup_0.9.0_amd64.deb
# 需要时安装
sudo apt install ./hyperv-gpup-compiler_0.9.0_amd64.deb ./hyperv-gpup-rusticl_0.9.0_amd64.deb
dkms status gpup
modinfo -F signer gpup
modinfo -F version gpup
```

- 安装前核对运行内核、头文件、GPU-P 分配、设备占用及模块冲突。升级时先排空工作，确保客户端不会在切换过程中自动启动。默认安装脚本不会卸载正在使用的驱动。切勿强制卸载。
- 启用 Secure Boot 时，用本机 DKMS 的签名密钥。在需要注册公钥的客机上，核对本地证书指纹，通过客机的 MOK 流程注册并验证受信任状态。私钥只保存在客机。签名者非空还需确认内核接受加载。
- 主包将 DKMS 源码放在 `/usr/src/gpup-0.4.0`，设置 modules-load，配置与驱动放在 `/opt/gpup`。新内核启用前核查对应模块和签名。首次安装使用 `sudo modprobe gpup`。热切换仅在空闲时执行 `sudo modprobe -r gpup && sudo modprobe gpup`。确认磁盘和运行版本均为 0.4.0。
- 选择 Debian 包或[手动安装](NATIVE.zh-CN.md)，不要在同一前缀混装。已有手动安装应先核对别名和加载器配置。包仅重建已有且原来与主驱动同 inode 的 musl 别名。Plex 的其他运行库和服务配置需单独准备，见 [Plex](IRIS.zh-CN.md#plex)。

```bash
cat /sys/module/gpup/version
gpup-run vainfo --display drm --device /dev/dri/renderD128
gpup-run vulkaninfo --summary
cat /sys/module/gpup/parameters/stats_queries
dpkg --verify hyperv-gpup
```

`gpup-run` 在本次进程内选择 Vulkan、GLVND、GBM、libva 和媒体 ICD。`gpup-rusticl` 单独选择 Iris 计算后端和私有 LLVM 库，无须替换发行版 Mesa 或向全局加载路径添加 LLVM。需要 Weston 的应用另见[应用指南](IRIS.zh-CN.md)。应用沙箱可能过滤环境变量。apt 升级后核对运行内核、DKMS、加载器、入口 inode 和实际应用。

## 诊断与恢复

先读[接口及失效契约](UAPI.zh-CN.md)。遇到异常，先保留时间、应用错误和内核错误码，再停止向失效设备提交。重建设备和资源后做小负载验证，重复失效的节点应移出调度。恢复旧版本时内核、驱动和可选包须成套恢复。

```bash
cd /sys/module/gpup/parameters
grep . generation open_files bound_bytes bound_limit_mb total_limit_mb quota_refusals device_losses host_probes
```

默认单个打开文件的堆绑定上限 2048 MiB，客机合计 3072 MiB。可在加载时设置 `bound_limit_mb` 和 `total_limit_mb`。按部署预算留出余量。这两个限制只计算驱动跟踪的绑定字节，无法代替宿主实时分区预算。原版 htop 和 top 的配置见[监控指南](MONITORING.zh-CN.md)。`stats_queries` 记录实际尝试的引擎统计请求，`stats_errors` 记录失败次数。

## 构建与打包

按[图形构建](IRIS.zh-CN.md)准备 Mesa 26.3.2、原生对象和环境变量。另备匹配的 Rust、bindgen、LLVM/Clang 21、libclc、SPIR-V 工具和 LLVM SPIR-V Translator。用新的输出目录构建 Rusticl，避免将 LLVM 链接给只使用视频的进程。

```bash
GPUP_RUSTICL_ONLY=1 scripts/build-gpup-iris.sh "$PWD/gpup-build/objects" "$PWD/rusticl-build"
mkdir -p "$STAGE/src" "$STAGE/bin"
scripts/prepare-gpup.sh "$WSL_SRC" "$STAGE/src/gpup-0.5.0"
install -m755 gpup-build/bin/gpup-probe "$STAGE/bin/"
cp -a gpup-build/mesa/lib "$STAGE/"
install -m644 rusticl-build/lib/libRusticlOpenCL.so.1 "$STAGE/"
# 先按下表补齐许可、运行库与编译器
scripts/package-gpup.sh "$STAGE" "$NEW_DEST"
```

执行最后一条命令前，先备齐下表材料。`NEW_DEST` 必须不存在。可设置 `SOURCE_DATE_EPOCH` 固定打包时间。

| STAGE 内的路径 | 输入 |
| --- | --- |
| lib/、licenses/ | 保留硬链接的 gpup-build/mesa/lib 及对应第三方许可 |
| bin/gpup-probe | 与 lib/ 一起构建的设备查询工具 |
| src/gpup-0.5.0/ | 已校验并应用补丁的 DKMS 源码 |
| libRusticlOpenCL.so.1 | rusticl-build/lib 产物 |
| runtime/、runtime-licenses/ | 按[运行库清单](../packaging/rusticl-runtime.sha256)提供文件及许可 |
| compiler/usr/、igc-license | [媒体编译器清单](../packaging/compiler.sha256)中的 ocloc、IGC、GMM 文件、配套 SONAME 链接与许可 |

## 测试入口

在独立工作目录设置私有磁盘 `TMPDIR`。CI 可运行 `WSL_SRC=/path/to/kernel tests/gpup/ci.sh`。它检查上游源码、补丁、UAPI 和本地策略。传入 `KERNEL_BUILD` 追加模块编译，传入 `MESA` 追加 Mesa 全套补丁试应用。需要 C 编译器、libdrm 开发头文件、patch，编译模块另需 Linux 构建工具。

将 `GPUP_TEST_LIBDIR` 指向已构建或解包的 `gpup.so` 所在目录可校验驱动文件、VA、Vulkan、GBM 和媒体 OpenCL 的入口。该项使用真实共享库与模拟的 DRM 应答，不需要显卡。设置 `GPUP_TEST_MEDIA=1` 并提供图形构建使用的 `MESA`、`IGT`、`OCLOC`、`IGA64` 和依赖，可检查各代命令、VPP、内置计算程序和即时编译。可选的 `INTEL_MEDIA_SRC`、`FFMPEG_SRC`、`FFMPEG_BUILD`、`VVC_SAMPLES` 与 `GPUP_VVC_UHD` 用法见 [VVC 回归](VVC.zh-CN.md#离线回归)。新增平台的只读入口为 `gpup-probe --report /dev/dri/renderD128`。

实机只执行受信任的源码和构建产物。按[测试构建说明](IRIS.zh-CN.md)生成 objects，安装对应版本驱动，用专用空闲客机运行。`contract` 将主动使它自己的一个文件失效，预期内核记录一次超时。并发检查只向本轮创建的子进程发送 SIGKILL。取消可选环境变量即可跳过相应项。

```bash
export GPUP_STRESS_CLIP=/path/to/720p-h264-at-least-4s.mkv GPUP_ROUNDS=3
export GPUP_CTS=/path/to/deqp-vk GPUP_TEST_RUSTICL=1
tests/gpup/smoke.sh "$PWD/gpup-build/objects"
```

`GPUP_CTS` 指向可在客机正常运行的 Vulkan CTS 可执行文件或本地启动器。专用运行库仅限该进程。测试清单在 [cts.txt](../tests/gpup/cts.txt)。小配额测试需单独维护窗口，以 `bound_limit_mb=1` 加载模块后执行 `contract --quota`，测试后恢复正常上限。以上命令不触发宿主重置。
