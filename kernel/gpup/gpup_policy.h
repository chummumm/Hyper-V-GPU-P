/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPUP_POLICY_H
#define GPUP_POLICY_H

/* Match protocol fields, not OS releases. Also compiled into the offline tests. */
struct gpup_node_info {
	__u32 ordinal, engine;
	__u16 name[32];
	__u32 flags;
	__u8 gpu_mmu, io_mmu;
} __attribute__((packed));

#include "intel_devices.h"

static inline unsigned int gpup_engine(unsigned int profile, unsigned int node,
				       const struct gpup_node_info *info)
{
	unsigned int kind;

	if (!profile || profile >= GPUP_PLATFORM_COUNT || info->ordinal != node)
		return 0;
	kind = gpup_classify_node(node, info->engine, info->name, info->gpu_mmu);
	/* Xe-LP dispatches compute on the render engine. */
	if (profile >= GPUP_TGL && profile <= GPUP_RPLP && kind == GPUP_NODE_COMPUTE)
		return 0;
	return gpup_umd_for_kind(kind);
}

static inline int gpup_context_ok(const void *data, unsigned int size,
				  unsigned int engine, __u32 pid)
{
	__u8 record[144] = {};
	__u64 hwid;

	if (!engine || size != sizeof(record))
		return 0;
	memcpy(&hwid, data, sizeof(hwid));
	if (!hwid || hwid >= (1ULL << 47))
		return 0;
	memcpy(record, &hwid, sizeof(hwid));
	memcpy(record + 12, &pid, sizeof(pid));
	record[19] = engine == 1;
	record[36] = 1;
	record[80] = engine;
	return !memcmp(data, record, sizeof(record));
}

static inline int gpup_header_ok(const void *data, unsigned int size,
				 unsigned int engine, __u64 addr, __u32 len)
{
	__u8 record[184] = {};
	__u64 fence[2];

	if (!engine || size != sizeof(record) || !addr || !len ||
	    addr > (1ULL << 47) - len)
		return 0;
	memcpy(fence, (const __u8 *)data + 48, sizeof(fence));
	/* WDDM assigns the fence in GPU VA, outside the guest user heap. */
	if (!fence[0] || (fence[0] & 7) || fence[0] >= (1ULL << 48) || !fence[1])
		return 0;
	record[2] = engine;
	record[8] = 64;
	memcpy(record + 48, fence, sizeof(fence));
	return !memcmp(data, record, sizeof(record));
}
#endif
