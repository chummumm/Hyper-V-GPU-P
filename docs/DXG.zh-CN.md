# DXG 全局功能查询与可选探测

## 改动

Microsoft 的 [D3DKMT_ISFEATUREENABLED 接口](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/ns-d3dkmthk-d3dkmt_isfeatureenabled) 要求查询全局功能时使用空适配器句柄。基线 [ioctl.c](https://github.com/microsoft/WSL2-Linux-Kernel/blob/3982a2100b5f763d875296f55a21df102a9c7dca/drivers/hv/dxgkrnl/ioctl.c) 对所有请求先查适配器，空句柄在进入 VMBus 前就返回了 `-EINVAL`。

补丁让空句柄在全局通道读锁保护下走已有的 `ISFEATUREENABLED_GLOBAL` 分支。非空句柄仍校验适配器并获取原有的锁。结果由宿主返回，查询成功时功能也可能处于关闭状态。

DXCore 还会尝试多种驱动接口。基线驱动把每次负返回值都记为错误。补丁从发往宿主的同一份内核缓冲区识别请求，在收到回复后核对原始 NTSTATUS。只有下列组合降为 `dev_dbg`，返回给应用的错误码不变。

| 请求 | 匹配条件 | 宿主返回值 |
| --- | --- | --- |
| 用户态驱动名，类型 1 | 524 字节，版本 0、1、2 对应 DX9、DX10、DX11 | `STATUS_INVALID_PARAMETER` |
| 注册表查询，类型 48 | 552 字节，适配器键，名称完整匹配 `DXCoreWSLAttributes` | `STATUS_OBJECT_NAME_NOT_FOUND` |

查询编号与布局见 [d3dkmthk.h](https://github.com/microsoft/win32metadata/blob/main/generation/WinSDK/RecompiledIdlHeaders/shared/d3dkmthk.h) 和 [d3dukmdt.h](https://github.com/microsoft/win32metadata/blob/main/generation/WinSDK/RecompiledIdlHeaders/shared/d3dukmdt.h)。DX12 查询失败、传输错误、设备移除、异常缓冲区大小及其他注册表项仍走原错误处理。此改动不涉及 GPU 调度、视频编码或宿主显卡驱动。

## 在 Debian 13 x86-64 上构建

目标为 Linux `6.12.118+deb13-amd64`。构建前需要匹配的内核头文件、编译工具、curl、GNU patch 和 coreutils。第二个补丁适配该内核的 Hyper-V GUID、任务名和 DMA fence 接口。其他内核需核对这些接口。内核已内置 `dxgkrnl` 的系统应走对应内核的构建流程。

在项目根目录使用 Bash 运行。下面仅获取指定的上游文件并编译，不安装或卸载模块。

```bash
mkdir -p build
src="$PWD/build/wsl-source"
base=https://raw.githubusercontent.com/microsoft/WSL2-Linux-Kernel/3982a2100b5f763d875296f55a21df102a9c7dca
while read -r _ file; do
    mkdir -p "$src/$(dirname "$file")"
    curl --fail --location --retry 2 "$base/$file" -o "$src/$file" || exit 1
done < kernel/dxgkrnl/upstream.sha256
./scripts/prepare-dxgkrnl.sh "$src" build/dxgkrnl
make -C "/lib/modules/$(uname -r)/build" M="$PWD/build/dxgkrnl" modules
modinfo build/dxgkrnl/dxgkrnl.ko
```

已有该提交的完整源码时可直接复用。脚本校验 14 个输入文件的 SHA-256，只写入新建的输出目录。构建 `dxgdrm` 见[构建指南](BUILD.zh-CN.md)。

## 安装与核对

下面的可选操作会更新当前内核的 DKMS 模块。确认已有受信任的模块签名流程，并先检查现有驱动的安装来源和可恢复版本。执行时从上游源码重新准备一份无编译产物的目录。

```bash
v=6.18-3982a2100.gpup1
./scripts/prepare-dxgkrnl.sh "$src" "build/dxgkrnl-$v"
sudo dkms add "$PWD/build/dxgkrnl-$v"
sudo dkms build -m dxgkrnl -v "$v" -k "$(uname -r)"
sudo dkms install -m dxgkrnl -v "$v" -k "$(uname -r)"
modinfo -F version dxgkrnl
modinfo -F srcversion dxgkrnl
cat /sys/module/dxgkrnl/{version,srcversion}
```

`modinfo` 展示磁盘版本，`/sys/module` 展示已加载的版本。内核模块在使用中时，保留应用和正在运行的模块，等下次正常启动生效。需要热加载时应在无使用者的维护窗口操作，先卸载 `dxgdrm` 再卸载 `dxgkrnl`，加载顺序相反。禁止强制卸载。加载后重新检查渲染节点编号。

## 验证

```bash
python3 tests/dxg-feature.py
ls -l /dev/dxg /dev/dri/renderD*
```

测试只对 `/dev/dxg` 发起一次全局统计扩展查询。核对 `query=ok` 后，再用已配置的 VA-API 驱动运行 `vainfo` 并实际硬编、硬解一段视频。用 `journalctl -k --since` 限定到测试开始时间检查新增记录。确认渲染器是预期的 GPU，再判断驱动初始化是否成功。出现播放错误或宿主 TDR 时，另行核对硬件处理结果和宿主事件时间。
