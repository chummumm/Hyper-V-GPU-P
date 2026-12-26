/* SPDX-License-Identifier: MIT */
/* Shared by accelp.ko, the embedded Mesa backends and accelp-probe.
 * Exact PCI matches from Mesa 26.3.2 include/pci_ids/iris_pci_ids.h.
 * The last column reports numeric target support in the pinned ocloc.
 * Hardware validation status is independent of device recognition.
 */
#ifndef GPUP_INTEL_DEVICES_H
#define GPUP_INTEL_DEVICES_H

#define GPUP_NODE_LIMIT 15
#define GPUP_VALIDATED_DEVICE 0x7d67

enum gpup_platform {
        GPUP_UNKNOWN = 0,
        GPUP_ARLS = 1, GPUP_ARLU, GPUP_MTLU, GPUP_MTLH,
        GPUP_TGL, GPUP_RKL, GPUP_ADLS, GPUP_ADLP, GPUP_ADLN, GPUP_RPLS, GPUP_RPLP,
        GPUP_ARLH, GPUP_LNL, GPUP_PTLH, GPUP_PTLU,
        GPUP_WCL, GPUP_NVLS, GPUP_NVLU, GPUP_NVLP,
        GPUP_PLATFORM_COUNT
};

#define GPUP_INTEL_DEVICES(X) \
        X(0x7d67, ARLS, 1) \
        X(0x7d41, ARLU, 1) \
        X(0xb640, ARLU, 0) \
        X(0x7d40, MTLU, 1) \
        X(0x7d45, MTLU, 1) \
        X(0x7d60, MTLU, 0) \
        X(0x7d55, MTLH, 1) \
        X(0x7dd5, MTLH, 1) \
        X(0x9a40, TGL, 1) \
        X(0x9a49, TGL, 1) \
        X(0x9a59, TGL, 1) \
        X(0x9a60, TGL, 1) \
        X(0x9a68, TGL, 1) \
        X(0x9a70, TGL, 1) \
        X(0x9a78, TGL, 1) \
        X(0x9ac0, TGL, 0) \
        X(0x9ac9, TGL, 0) \
        X(0x9ad9, TGL, 0) \
        X(0x9af8, TGL, 0) \
        X(0x4c8a, RKL, 1) \
        X(0x4c8b, RKL, 1) \
        X(0x4c8c, RKL, 1) \
        X(0x4c90, RKL, 1) \
        X(0x4c9a, RKL, 1) \
        X(0x4680, ADLS, 1) \
        X(0x4682, ADLS, 1) \
        X(0x4688, ADLS, 1) \
        X(0x468a, ADLS, 1) \
        X(0x468b, ADLS, 1) \
        X(0x4690, ADLS, 1) \
        X(0x4692, ADLS, 1) \
        X(0x4693, ADLS, 1) \
        X(0x4626, ADLP, 1) \
        X(0x4628, ADLP, 1) \
        X(0x462a, ADLP, 1) \
        X(0x46a0, ADLP, 1) \
        X(0x46a1, ADLP, 1) \
        X(0x46a2, ADLP, 0) \
        X(0x46a3, ADLP, 1) \
        X(0x46a6, ADLP, 1) \
        X(0x46a8, ADLP, 1) \
        X(0x46aa, ADLP, 1) \
        X(0x46b0, ADLP, 1) \
        X(0x46b1, ADLP, 1) \
        X(0x46b2, ADLP, 0) \
        X(0x46b3, ADLP, 1) \
        X(0x46c0, ADLP, 1) \
        X(0x46c1, ADLP, 1) \
        X(0x46c2, ADLP, 0) \
        X(0x46c3, ADLP, 1) \
        X(0x46d0, ADLN, 1) \
        X(0x46d1, ADLN, 1) \
        X(0x46d2, ADLN, 1) \
        X(0x46d3, ADLN, 1) \
        X(0x46d4, ADLN, 1) \
        X(0xa780, RPLS, 1) \
        X(0xa781, RPLS, 1) \
        X(0xa782, RPLS, 1) \
        X(0xa783, RPLS, 1) \
        X(0xa788, RPLS, 1) \
        X(0xa789, RPLS, 1) \
        X(0xa78a, RPLS, 1) \
        X(0xa78b, RPLS, 1) \
        X(0xa720, RPLP, 1) \
        X(0xa721, RPLP, 1) \
        X(0xa7a0, RPLP, 1) \
        X(0xa7a1, RPLP, 1) \
        X(0xa7a8, RPLP, 1) \
        X(0xa7a9, RPLP, 1) \
        X(0xa7aa, RPLP, 1) \
        X(0xa7ab, RPLP, 1) \
        X(0xa7ac, RPLP, 1) \
        X(0xa7ad, RPLP, 1) \
        X(0x7d51, ARLH, 1) \
        X(0x7dd1, ARLH, 1) \
        X(0x6420, LNL, 1) \
        X(0x64a0, LNL, 1) \
        X(0x64b0, LNL, 1) \
        X(0xb080, PTLH, 1) \
        X(0xb081, PTLH, 1) \
        X(0xb082, PTLH, 1) \
        X(0xb083, PTLH, 1) \
        X(0xb084, PTLH, 1) \
        X(0xb085, PTLH, 1) \
        X(0xb086, PTLH, 1) \
        X(0xb087, PTLH, 1) \
        X(0xb08f, PTLH, 1) \
        X(0xb0a0, PTLH, 1) \
        X(0xb0b0, PTLH, 1) \
        X(0xb090, PTLU, 1) \
        X(0xfd80, WCL, 1) \
        X(0xfd81, WCL, 1) \
        X(0xd740, NVLS, 1) \
        X(0xd743, NVLS, 1) \
        X(0xd741, NVLU, 1) \
        X(0xd742, NVLU, 1) \
        X(0xd745, NVLU, 1) \
        X(0xd750, NVLP, 1) \
        X(0xd751, NVLP, 1) \
        X(0xd752, NVLP, 1) \
        X(0xd753, NVLP, 1) \
        X(0xd754, NVLP, 1) \
        X(0xd755, NVLP, 1) \
        X(0xd756, NVLP, 1) \
        X(0xd757, NVLP, 1) \
        X(0xd75f, NVLP, 1)

static inline unsigned int gpup_profile_for(unsigned int vendor, unsigned int device)
{
        if (vendor != 0x8086)
                return GPUP_UNKNOWN;
        switch (device) {
#define GPUP_PCI_CASE(id, platform, compiler) case id: return GPUP_##platform;
        GPUP_INTEL_DEVICES(GPUP_PCI_CASE)
#undef GPUP_PCI_CASE
        default: return GPUP_UNKNOWN;
        }
}

/* DXGK_ENGINE_TYPE. Only the exact "Compute" OTHER engine can run a walker.
 * Firmware, crypto, unnamed slots and engines without GPU MMU are excluded.
 * WDDM video decode nodes on Intel also accept encoding on the primary VDBOX.
 */
enum gpup_node_kind {
        GPUP_NO_NODE, GPUP_NODE_RENDER, GPUP_NODE_VCS, GPUP_NODE_ENCODE,
        GPUP_NODE_VECS, GPUP_NODE_COPY = 6, GPUP_NODE_CODEC = 9, GPUP_NODE_COMPUTE = 10
};

static inline unsigned int gpup_classify_node(unsigned int ordinal, unsigned int type,
                                         const void *name, unsigned int gpu_mmu)
{
        static const unsigned short compute[] = { 'C','o','m','p','u','t','e',0 };

        if (ordinal >= GPUP_NODE_LIMIT || gpu_mmu != 1)
                return GPUP_NO_NODE;
        switch (type) {
        case 0:
                return name && !__builtin_memcmp(name, compute, sizeof(compute)) ?
                        GPUP_NODE_COMPUTE : GPUP_NO_NODE;
        case GPUP_NODE_RENDER:
        case GPUP_NODE_VCS:
        case GPUP_NODE_ENCODE:
        case GPUP_NODE_VECS:
        case GPUP_NODE_COPY:
        case GPUP_NODE_CODEC:
                return type;
        default:
                return GPUP_NO_NODE;
        }
}

static inline unsigned int gpup_umd_for_kind(unsigned int kind)
{
        switch (kind) {
        case GPUP_NODE_RENDER:
        case GPUP_NODE_COPY: return 4;
        case GPUP_NODE_COMPUTE: return 5;
        case GPUP_NODE_VCS:
        case GPUP_NODE_ENCODE:
        case GPUP_NODE_CODEC:
        case GPUP_NODE_VECS: return 1;
        default: return 0;
        }
}
#endif
