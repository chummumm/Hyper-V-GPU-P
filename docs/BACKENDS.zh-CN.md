# Intel 核显的自动识别与分代实现

表中的平铺格式描述媒体表面。Vulkan 内部图像按代际和采样方式另选布局，`7D67` 的 4× MSAA 已实测 Tile64。

v0.12.0 使用一个 `gpup.ko`（DKMS 0.6.0）和一个 `accelp.so`。每台客机挂载一块 GPU-P 适配器。初始化时根据 PCI 身份、内核能力和宿主提供的节点选择实现，已收录的设备无需单独启用。宿主 KMD 和 WDDM 版本只用于诊断。

**适用范围**　下表列出源码支持的组合。当前共 19 个平台和 106 个设备号。实机基线为 Arrow Lake-S `8086:7D67`。其他型号只做了[离线验证](VALIDATION.zh-CN.md)，尚未验证新设备上的 WDDM 私有记录、图像正确性、速度和稳定性。驱动不会给宿主增加 GPU 分区功能。

| 平台 | 设备号数 | Mesa 图形目标 | 媒体实现 | 视频布局 | H.266 解码 |
| --- | ---: | --- | --- | --- | --- |
| Tiger Lake、Rocket Lake、Alder Lake、Raptor Lake，含 N100 所在的 ADL-N | 65 | Xe-LP 120 | Xe-M | Y | 无 |
| Meteor Lake、Arrow Lake-S/U | 8 | Xe-LPG 125 | Xe-LPM+ | Tile4 | 无 |
| Arrow Lake-H | 2 | Xe-LPG+ 125 | Xe-LPM+ | Tile4 | 无 |
| Lunar Lake | 3 | Xe2 200 | Xe2-LPM | Tile4 | 有 |
| Panther Lake-H/U | 12 | Xe3 300 | Xe3-LPM | Tile4 | 有 |
| Wildcat Lake | 2 | Xe3 300 | Xe3-LPM | Tile4 | 无 |
| Nova Lake-S/U | 5 | Xe3 300 | Xe3P-LPM | Tile4 | 有 |
| Nova Lake-P | 9 | Xe3P 350 | Xe3P-LPM | Tile4 | 有 |

`120/125/200/300/350` 是 Mesa 命令生成器使用的 `GFX_VERx10`。同一图形目标可能搭配不同的媒体引擎或计算指令集。比如 Nova Lake-S/U 的图形为 300，视频使用 Xe3P-LPM。不同型号的功能还会受可用队列限制。

## 查看当前设备

`accelp-probe` 由[统一构建脚本](../scripts/build-gpup.sh)生成，主包安装到 `/usr/bin`。前两类查询只读内置表。`--report` 打开给定渲染节点读取客机可见的实际属性，不建队列或提交工作。省略路径时读取 `/dev/dri/renderD128`。

```bash
accelp-probe --list
accelp-probe --pci 8086:46d1
accelp-probe --pci 8086:64a0
accelp-probe --report /dev/dri/renderD128
accelp-run accelp-video info
```

- `--pci` 返回 `mode=catalog`，可在无 GPU 的机器上使用。未收录的设备返回 `known=false` 和退出码 3。
- `--report` 中的 `compatible_kernel` 表示设备与已加载内核接口匹配。`candidate_routes` 给出可尝试创建的队列。`codecs` 中的差异项会受内核和实际队列过滤。`kmd`、`wddm` 未读到时返回 `null`。这些值均无法证明某个码流已由硬件正确解码。
- `validation=reference` 标记历史实机基线，`offline-tested` 标记只通过离线检查的型号。两者都自动选择实现。用户显式设置的 Mesa 设备排除规则仍然生效。
- `accelp-video info` 通过 `vainfo` 显示应用实际看到的 VA 入口。图形、解码、编码、视频处理和计算按可用能力分别选择。

## 从识别到提交

1. 内核和用户态共用[设备表](../kernel/gpup/intel_devices.h)。[平台描述](../native/gpup/intel_backend.h)分别选择图形目标、媒体命令和 ocloc 目标。拒绝未知设备、多适配器歧义和不匹配的内核接口。旧模块缺少 `GPUP_CAP_XE_ROUTES` 时只保留原有 `7D67` 的兼容路径。
2. [设备层](../native/gpup/device.h)在打开设备组时读取 WDDM 节点元数据。按[引擎类型](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmdt/ne-d3dkmdt-dxgk_engine_type)、GPU MMU 和必要的名称选择路由，最多检查 15 个槽位。不会把固件、未命名或保留节点当成通用计算队列。编码优先使用独立的编码节点，否则用第一条视频队列。多条视频队列时解码优先使用另一条。只有建队列期间可以改选，已提交的工作不会在超时后自动重发。
3. [Iris 和 ANV](../mesa/iris/wddm.c)复用同一 WDDM 后端。当前接口没有完整的 HWCONFIG。`7D67` 和 `46D1` 提供显式拓扑，其他型号用 Mesa 平台描述。125 及以后采用保守的 URB 预算。预算与默认拓扑仍须按实机复核。
4. [视频分派](../native/gpup/media_packets.h)根据媒体实现生成命令。H.264、HEVC、VP9、AV1 有解码路径。编码按能力发布，Xe-LP 不发布 AV1 编码，Lunar Lake 不发布 VP9 编码。VVC 的适用范围见[解码说明](VVC.zh-CN.md)。不同代的像素布局由 VA、GBM 和计算程序共同选择。
5. [计算目标](../native/gpup/intel_targets.h)与编译器支持的数字设备号分开保存。固定版 ocloc 不接受该数字时选用同系列已验证能编译的目标。构建时校验[内置程序摘要](../native/gpup/compute.sha256)，应用即时编译也使用相应目标。跨队列等待沿用[原有契约](UAPI.zh-CN.md)，逐帧提交不重新探测设备。

## 扩展与验证

增加型号时须同时核对 Intel 的媒体功能表、Mesa 设备信息、内核上下文记录、内存布局、编译目标和队列元数据。当前 Intel 配置共用一种宿主私有记录格式。无法识别的格式需要单独实现。禁止拿相近型号代替未知设备直接提交。

按[打包与测试说明](PRODUCTION.zh-CN.md)运行 `tests/gpup/ci.sh`。设置 `GPUP_TEST_MEDIA=1` 可加入媒体命令、计算、转色与共享布局测试。构建统一驱动后可单独运行以下检查，使用刚生成的 Mesa 对象核对每个设备的图形版本和用户排除规则。

```bash
python3 tests/gpup/mesa-info.py "$PWD/gpup-build"
```

实机应从只读报告和单条短任务开始，再验证[三队列依赖链](../tests/gpup/fences.c)、实际图像、取消与恢复。仅使用可信应用和码流。记录设备、模块版本、渲染节点和 UTC 时间，便于和宿主日志对照。
