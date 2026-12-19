// SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <stdbool.h>
#include <sys/ioctl.h>
#include "gpup_drm.h"

/* Only try the old node-based path when the capability is absent.
 * A failed NEW_CLIENT on a current driver must remain an error. */
static inline int
gpup_render_peer(int source, bool *legacy)
{
   struct gpup_info info = {0};
   *legacy = false;
   if (ioctl(source, DRM_IOCTL_GPUP_INFO, &info))
      return -1;
   if (info.abi != GPUP_ABI) {
      errno = EOPNOTSUPP;
      return -1;
   }
   if (!(info.flags & GPUP_CAP_NEW_CLIENT)) {
      *legacy = true;
      errno = EOPNOTSUPP;
      return -1;
   }
   const struct gpup_new_client client = {.abi = GPUP_ABI};
   return ioctl(source, DRM_IOCTL_GPUP_NEW_CLIENT, &client);
}
