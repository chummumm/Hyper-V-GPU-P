#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check reusable, device-mapped OpenVINO request I/O against a NumPy MLP."""

import argparse
import os
from pathlib import Path
from time import perf_counter

import numpy as np
import openvino as ov


def mapping(view):
    """Require the entire tensor to be inside one shared Linux accel mapping."""
    if not view.flags.c_contiguous or not view.flags.writeable:
        raise RuntimeError("expected a contiguous writable tensor view")
    address = view.ctypes.data
    with open("/proc/self/maps", encoding="utf-8") as maps:
        for line in maps:
            fields = line.split(maxsplit=5)
            start, end = (int(v, 16) for v in fields[0].split("-"))
            if start <= address and address + view.nbytes <= end:
                name = fields[5].strip() if len(fields) == 6 else ""
                if fields[1] == "rw-s" and name.startswith("/dev/accel/accel"):
                    node = Path(name)
                    if node.is_char_device() and int(fields[4]) == os.stat(node).st_ino:
                        return name, address, int(fields[2], 16) + address - start
                break
    raise RuntimeError("tensor is not mapped from a shared accel buffer")


def check(count, seed):
    rng = np.random.default_rng(seed)

    def weights(shape):
        return rng.integers(-3, 4, shape).astype(np.float32) / 8

    a, b, bias = weights((32, 64)), weights((64, 8)), weights((1, 64))
    op = ov.opset13
    x = op.parameter([1, 32], ov.Type.f32, name="features")
    hidden = op.relu(op.add(op.matmul(x, op.constant(a), False, False), op.constant(bias)))
    y = op.matmul(hidden, op.constant(b), False, False)
    compiled = ov.Core().compile_model(ov.Model([y], [x], "shared-io"), "NPU")
    devices = compiled.get_property("EXECUTION_DEVICES")
    if not devices or any(device.split(".")[0] != "NPU" for device in devices):
        raise RuntimeError(f"unexpected execution devices {devices}")
    req = compiled.create_infer_request()
    input_tensor, output_tensor = req.get_input_tensor(), req.get_output_tensor()
    features, scores = input_tensor.data, output_tensor.data
    src, dst = mapping(features), mapping(scores)
    if src[0] != dst[0] or np.shares_memory(features, scores):
        raise RuntimeError("expected distinct input and output on the same accelerator")

    timings = []
    worst = 0.0
    for _ in range(count):
        # Generate features in the mapped input, including quantization in place.
        rng.random(out=features, dtype=np.float32)
        features *= 7
        np.floor(features, out=features)
        features -= 3
        features *= 0.125
        expected = np.maximum(features @ a + bias, 0) @ b
        scores.fill(np.nan)
        start = perf_counter()
        result = req.infer(share_outputs=True)
        timings.append(1000 * (perf_counter() - start))
        if not np.shares_memory(result[0], scores):
            raise RuntimeError("OpenVINO returned a copy of the output")
        if (req.get_input_tensor().data.ctypes.data != src[1] or
                req.get_output_tensor().data.ctypes.data != dst[1]):
            raise RuntimeError("request changed I/O storage")
        delta = float(np.max(np.abs(scores - expected)))
        if not np.allclose(scores, expected, rtol=0.003, atol=0.002):
            raise RuntimeError(f"incorrect output, max error {delta}")
        worst = max(delta, worst)
    if mapping(features) != src or mapping(scores) != dst:
        raise RuntimeError("changed accelerator mappings")
    print(f"device={devices} node={src[0]} shared_io=true seed={seed} "
          f"passes={count} max_abs={worst:.7f} median_ms={np.median(timings):.3f} "
          f"p95_ms={np.percentile(timings, 95):.3f}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=64)
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()
    if args.count < 1:
        parser.error("--count must be positive")
    check(args.count, args.seed)
