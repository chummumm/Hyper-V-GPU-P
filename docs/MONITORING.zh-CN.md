# 用系统工具看 GPU-P

开发版的 DRM 设备名为 `accelp`，请更新监控配置。下文的实测值来自 0.4.0。验证环境为 Debian 13、htop 3.4.1、procps-ng 4.0.4。发行包不改用户的个人配置，也无需启动后台服务。

## 日常使用

- `htop` 主列表显示 `GPU%` 和 `GPU_TIME`。按 `Tab` 切到 `GPU` 页，按 GPU 使用率排序。窄终端推荐用这个页面。按 `H` 可以隐藏用户线程。部分线程行显示所属进程的累计值，不要把同一进程的线程相加。
- `top` 按大写 `Y`，输入进程 PID，选择 `GPU-P` 后回车。检查窗口显示本次快照，重新进入即可刷新。绑定量用 MiB，引擎时间用毫秒。`Error` 为 0 表示当前未记录客户端失效。`gpup-jobs-N` 是节点累计提交次数。
- 新配置在下次启动工具时生效。刚打开工具时请等两个刷新周期再看瞬时百分比。没有采样权限或尚未提交任务时可能看不到使用量。

## 每个账户只需配置一次

以需要查看监控的用户操作。先启动 `htop`，进入 F2 设置保存并退出。首次使用 `top` 时按大写 `W` 保存配置，记下提示的实际路径，按 `q` 退出。若已配置过，可直接使用现有文件。先退出旧窗口，避免它在退出时重新保存旧设置。

```bash
setup=/usr/share/doc/hyperv-accelp/configure-monitors.py
cfg="${XDG_CONFIG_HOME:-$HOME/.config}"
python3 "$setup" htop "${HTOPRC:-$cfg/htop/htoprc}"
python3 "$setup" top "$cfg/procps/toprc"
```

源码树中的同一脚本位于 `scripts/configure-monitors.py`。配置路径以工具实际使用的为准。脚本只更新指定账户拥有的配置，对未知格式拒绝写入。重复运行不会重复加列。自定义布局可直接用 F2 选择 `GPU_PERCENT` 和 `GPU_TIME`，保留自己习惯的表头。没有配置检查菜单时，普通 top 主表不会自动新增 GPU 列。

## 统计来源和边界

驱动使用原有 GPU-P 通道和渲染文件所属的宿主进程句柄，查询 [WDDM 进程节点统计](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/ns-d3dkmthk-d3dkmt_querystatistics)。把 [RunningTime](https://raw.githubusercontent.com/microsoft/win32metadata/main/generation/WinSDK/RecompiledIdlHeaders/shared/d3dkmthk.h) 的 100 纳秒单位换算为 [Linux DRM fdinfo](https://docs.kernel.org/gpu/drm-usage-stats.html) 的纳秒字段。`drm-client-id` 相同的多个文件描述符应只计一次。

| 节点 | 标准字段 | 用途 |
| --- | --- | --- |
| 0 | drm-engine-render | 渲染 |
| 1 | drm-engine-video0 | 媒体 |
| 2 | drm-engine-copy | 拷贝 |
| 3 | drm-engine-video-enhance | 视频处理 |
| 4 | drm-engine-video1 | 媒体 |
| 5 | drm-engine-compute | 计算 |

[htop 的实现](https://github.com/htop-dev/htop/blob/3.4.1/linux/GPU.c)用引擎时间之和的差值除以采样间隔。举例来说，1 秒内使用两个引擎各 600 毫秒，可能显示 120%。这个数值反映该进程的累计引擎用时，不能直接和 Windows 任务管理器中的整卡百分比对比。绑定字节统计覆盖驱动跟踪的内存绑定，不能用来判断宿主物理显存余量。

- 只有读取 `/proc/PID/fdinfo/FD` 时才会采样。其他读取 fdinfo 的程序也能触发查询。没有读取就没有统计流量。
- 限于已经有提交的节点。每个打开文件的统计快照缓存 100 毫秒。连续两秒没有新提交且时间读数不增长的节点停止查询，下一次提交后再次按需查询。多个客户端分开统计。
- DRM 文件可以比其中的 WDDM 设备存在更久。例如浏览器结束一个编码任务后，可能保留该文件用于下一段视频。最后一个设备关闭时停止采样，下一次创建设备时重新计时，在已观测的累计值上加上新设备的时间。跨越关闭和重建的在途回复会被丢弃。采样间隔内已结束的任务可能没有被观察到。
- 统计请求使用 25 毫秒的单次回复等待预算，发送队列繁忙时跳过重试。同一设备存续期间查询失败后保留已有的读数并退避 5 秒，缺失的引擎不会凭空补值。重置后客户端需要重建。`/sys/module/accelp/parameters/stats_queries` 和 `stats_errors` 分别统计查询尝试和失败。
- 当前只接入标准 DRM 统计接口。[nvtop 的 Intel 后端](https://github.com/Syllo/nvtop/blob/master/src/extract_gpuinfo_intel.c)还要求识别 i915 或 xe。没有冒用这些驱动名称。温度、频率、功耗和同宿主其他虚拟机负载均未提供。

## 回归测试

在专用空闲客机关掉监控工具，然后运行 `python3 tests/gpup/fdinfo.py`，或为已有的 `tests/gpup/smoke.sh` 设置 `GPUP_TEST_FDINFO=1`。测试只暂停和恢复自己启动的 FFmpeg 子进程。检查无读取时的统计流量、重复文件描述符、双进程隔离、静止与恢复、退出回收。
