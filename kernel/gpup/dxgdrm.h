/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef DXGDRM_H
#define DXGDRM_H
#ifdef __KERNEL__
#include <drm/drm.h>
#else
#include <drm.h>
#endif
#define DXGDRM_MAX_SIZE (256ULL << 20)
struct dxgdrm_create {
    __u64 size;
    __u32 flags;
    __u32 handle;
};
#define DRM_DXGDRM_CREATE 0x00
#define DRM_IOCTL_DXGDRM_CREATE DRM_IOWR(DRM_COMMAND_BASE + DRM_DXGDRM_CREATE, struct dxgdrm_create)
#endif

