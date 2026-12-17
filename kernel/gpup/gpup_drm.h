/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef GPUP_DRM_H
#define GPUP_DRM_H
#include "dxgdrm.h"

/* Experimental, native 64-bit ABI. The operation number is independent of
 * the DXG ioctl number. Only the specified D3DKMT payload layout is shared.
 * New operations must be explicitly added on both sides. */
#define GPUP_ABI 1
#define GPUP_OPS(X) \
 X(ENUMADAPTERS3, 1) \
 X(QUERYADAPTERINFO, 2) \
 X(CREATEDEVICE, 3) \
 X(CREATECONTEXTVIRTUAL, 4) \
 X(CREATESYNCHRONIZATIONOBJECT, 5) \
 X(CREATEPAGINGQUEUE, 6) \
 X(CREATEALLOCATION, 7) \
 X(MAPGPUVIRTUALADDRESS, 8) \
 X(MAKERESIDENT, 9) \
 X(SUBMITCOMMAND, 10) \
 X(DESTROYALLOCATION2, 11) \
 X(DESTROYPAGINGQUEUE, 12) \
 X(DESTROYSYNCHRONIZATIONOBJECT, 13) \
 X(DESTROYCONTEXT, 14) \
 X(DESTROYDEVICE, 15) \
 X(CLOSEADAPTER, 16) \
 X(SIGNALSYNCHRONIZATIONOBJECTFROMGPU, 17) \
 X(CREATESYNCFILE, 18) \
 X(GETDEVICESTATE, 19) \
 X(WAITFORSYNCHRONIZATIONOBJECTFROMGPU, 20)

enum gpup_operation {
#define GPUP_ENUM(name, id) GPUP_OP_##name = id,
	GPUP_OPS(GPUP_ENUM)
#undef GPUP_ENUM
};
struct gpup_info {
	__u32 abi;
	__u32 flags;
	__u64 operations;
};

struct gpup_request {
	__u32 abi;
	__u32 operation;
	__u32 size;
	__u32 flags;
	__aligned_u64 payload;
};

/* Bind one native GEM object to a standard existing-heap allocation. */
struct gpup_bind {
	__u32 abi;
	__u32 handle;
	__u32 size;
	__u32 flags;
	__aligned_u64 payload;
};
#define GPUP_CAP_GEM_BIND (1U << 0)
#define DRM_GPUP_BIND 0x03
#define DRM_IOCTL_GPUP_BIND DRM_IOW(DRM_COMMAND_BASE + DRM_GPUP_BIND, struct gpup_bind)
#define DRM_GPUP_INFO 0x01
#define DRM_GPUP_SUBMIT 0x02
#define DRM_IOCTL_GPUP_INFO DRM_IOR(DRM_COMMAND_BASE + DRM_GPUP_INFO, struct gpup_info)
#define DRM_IOCTL_GPUP_SUBMIT DRM_IOW(DRM_COMMAND_BASE + DRM_GPUP_SUBMIT, struct gpup_request)
#endif
