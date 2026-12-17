// SPDX-License-Identifier: MIT
// A bounded, reusable linear image for explicit VA downloads. The decoder
// remains tiled. No allocation here when the client exports or transcodes.
#pragma once
#include "vebox.h"

struct readback {
   struct gpu gpu;
   struct import_cache cache;
};

static int release_readback(struct readback *r) {
   if (!r->gpu.mem) return 0;
   fprintf(stderr,"native-VA VEBOX frames=%lu imports=%lu hits=%lu\n",
           r->gpu.done,r->cache.imports,r->cache.reuse);
   int rc=clear_imports(&r->gpu,&r->cache);
   rc |= shutdown_hw(&r->gpu);
   *r=(struct readback){0};
   return rc;
}

// First image slot only. Other outstanding images get independent storage.
// The owning display lock serializes acquisition and destruction.
static uint8_t *reserve_readback(struct readback *r, int fd, VAImage *img) {
   unsigned pitch=align_to(img->pitches[0],128);
   unsigned uv=align_to(img->height,32);
   unsigned bytes=pitch*(uv+align_to(img->height/2,32));
   unsigned span=UNIT+align_to(bytes,UNIT);
   if (r->gpu.mem && (r->gpu.failed || r->gpu.span<span) && release_readback(r))
      return NULL;
   if (!r->gpu.mem && init_hw(&r->gpu,fd,span,GPUP_PROCESS)) return NULL;
   r->cache.limit=MAX_SURFACES;
   img->pitches[0]=img->pitches[1]=pitch;
   img->offsets[1]=pitch*uv;
   img->data_size=bytes;
   return r->gpu.mem+UNIT;
}
