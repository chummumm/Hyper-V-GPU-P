// SPDX-License-Identifier: MIT
#pragma once
#include "gpup_drm.h"

static int gpup_call(int fd, unsigned op, void *payload, uint32_t bytes) {
   struct gpup_request r = {.abi = GPUP_ABI,
                            .operation = op,
                            .size = bytes,
                            .payload = (uintptr_t)payload};
   return ioctl(fd, DRM_IOCTL_GPUP_SUBMIT, &r);
}
#define GPUP_CALL(fd, op, ptr) gpup_call((fd), GPUP_OP_##op, (ptr), sizeof(*(ptr)))
