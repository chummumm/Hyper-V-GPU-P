# Intel NPU 分区与 OpenVINO 共享输入输出

开发版使用一个 `accelp.ko` 管理 GPU 和 NPU。两者使用各自的适配器通道，共用全局 VMBus 通道。GPU 继续通过 DRM render 节点工作。计算分区注册为 DRM accel 节点，提供 Intel Level Zero 所需的部分 IVPU 接口。GPU 应用枚举适配器时会跳过计算分区。

## 环境

- 已验证 Debian 13 amd64、Linux 6.12、Intel GPU `8086:7D67` 与 AI Boost `8086:AD1D`。客户机须能看到计算分区 `1414:008A`，只有图形分区 `1414:008E` 时无法使用 NPU。
- 按[内核构建说明](NATIVE.zh-CN.md#构建)准备模块。仅在设备空闲时切换，旧版 gpup 与 accelp 不能同时使用同一全局通道。使用图形分区时还需升级相应的用户态库。v0.12.0 发行包仅提供图形模块。
- 实测用户态为 [Intel Linux NPU 驱动 v1.39.1](https://github.com/intel/linux-npu-driver/releases/tag/v1.39.1) 中的 Level Zero 驱动和编译器、libze1 1.20.6、OpenVINO 2026.5.1 和 NumPy 2.5.5。NPU 用户态依赖需单独准备。核对 libze_loader.so.1 和 libze_intel_npu.so.1 可用，使用私有目录时可以通过 ZE_ENABLE_ALT_DRIVERS 指向后者的绝对路径。
- 只在可信的隔离测试环境运行。打开和 ioctl 需要 CAP_SYS_ADMIN，并限制发起 ioctl 的进程。不要向不可信客户端授予该能力或传递文件描述符。

在已加载模块并配置用户态的客户机上，从源码目录运行测试。仅构建内核时，使用 `scripts/accelpctl status`。

```bash
accelpctl status
python3 tests/npu/shared_io.py --count 64 --seed 1
accelpctl status
```

## 直接使用请求的张量

编译时明确选择 `NPU`。固定输入输出尺寸，为每个活跃请求各保留一组张量。生产者把特征直接写入输入视图，消费者在下一次推理前读取输出视图。

```python
compiled = core.compile_model(model, "NPU")
req = compiled.create_infer_request()
src = req.get_input_tensor()
dst = req.get_output_tensor()
features, scores = src.data, dst.data
for sample in stream:
    write_features_into(sample, features)
    req.infer(share_outputs=True)
    consume_before_reuse(scores)
```

`write_features_into` 和 `consume_before_reuse` 由应用实现。把已有数组赋给 `features[:]` 仍然会拷贝输入。需要长期保存某次结果时，请独立保存，或等消费者释放该请求后再复用。

[验证程序](../tests/npu/shared_io.py) 直接在输入视图内生成数据，检查两个张量均完整位于加速设备的可写共享映射，逐次核对张量地址、返回值与输出视图共享内存、实际执行设备和 NumPy 参考值。驱动固定 GEM 页并通过 Hyper-V 建立映射。这个测试验证应用与请求之间的零拷贝，不能排除插件、宿主或硬件内部的搬运。没有验证 GPU 到 NPU 的 DMA-BUF 导入。单独创建 host tensor 再绑定的路径在实验中发生提交错误，当前示例只使用请求自带的张量。

## 边界和统计

仅支持一个计算分区。接口使用固定的 37xx 兼容参数，同步提交并等待 fence。单缓冲区最多 256 MiB，单个打开文件最多 512 MiB。未覆盖跨进程导入、异步并发、热插拔、休眠或复位恢复。此接口不提供多租户安全隔离。

`accelpctl status` 显示当前模块及设备路径。`npu_clients` 和 `npu_bytes` 统计驱动跟踪的会话和缓冲区，`npu_inferences` 统计成功批次中的推理命令，`npu_errors` 统计批次运行失败。计数随模块卸载重置。
