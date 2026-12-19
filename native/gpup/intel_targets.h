// SPDX-License-Identifier: MIT
#pragma once
// One pinned compiler target per instruction set and product variant.
// Also consumed by prepare-compute.py. These PCI IDs are compiler inputs,
// not substitutes for the adapter identity or the queue capability probe.
#define GPUP_INTEL_TARGETS(X) \
   X(TGL,  0x9a49, 120) \
   X(RKL,  0x4c8a, 120) \
   X(ADLS, 0x4680, 120) \
   X(ADLP, 0x46a0, 120) \
   X(ADLN, 0x46d1, 120) \
   X(MTLU, 0x7d67, 125) \
   X(MTLH, 0x7d55, 125) \
   X(ARLH, 0x7d51, 125) \
   X(LNL,  0x64a0, 200) \
   X(PTLH, 0xb080, 300) \
   X(PTLU, 0xb090, 300) \
   X(WCL,  0xfd80, 300) \
   X(NVLS, 0xd740, 300) \
   X(NVLU, 0xd741, 300) \
   X(NVLP, 0xd750, 350)

#define GPUP_BINARY(target, id, ver) GPUP_BIN_##target,
enum gpup_compute_binary {
   GPUP_INTEL_TARGETS(GPUP_BINARY)
   GPUP_BIN_COUNT
};
#undef GPUP_BINARY

#define GPUP_TARGET(target, id, ver) \
   static const char gpup_target_##target[] = #id; \
   enum { GPUP_BINARY_VER_##target = ver };
GPUP_INTEL_TARGETS(GPUP_TARGET)
#undef GPUP_TARGET
