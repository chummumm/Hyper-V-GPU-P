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

static inline unsigned int gpup_profile_for(__u32 vendor, __u32 device)
{
	static const struct { __u32 vendor, device, profile; } ids[] = {
		{ 0x8086, 0x7d67, 1 },
	};
	unsigned int i;

	for (i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i)
		if (vendor == ids[i].vendor && device == ids[i].device)
			return ids[i].profile;
	return 0;
}

static inline unsigned int gpup_engine(unsigned int profile, unsigned int node,
				       const struct gpup_node_info *info)
{
	static const __u8 types[] = { 1, 2, 6, 4, 2, 0 };
	static const __u8 umd[] = { 4, 1, 4, 1, 1, 5 };
	static const __u16 compute[] = {'C','o','m','p','u','t','e',0};

	if (profile != 1 || node >= sizeof(types) || info->ordinal != node ||
	    info->engine != types[node] || info->gpu_mmu != 1 ||
	    (node == 5 && memcmp(info->name, compute, sizeof(compute))))
		return 0;
	return umd[node];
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
