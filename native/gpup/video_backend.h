// SPDX-License-Identifier: MIT
#pragma once
// VA owns client buffers, dependencies, backpressure and recovery. Each
// encoder owns the parameter parser, command builder and bitstream result.
struct encoder_ops {
   Status (*params)(struct session *, const VABufferID *, int);
   VABufferID (*output)(const struct session *, bool *);
   Status (*submit)(V, struct session *);
   Status (*result)(struct session *, struct buffer *);
};
struct video_ops {
   struct encoder_ops avc, hevc, av1, vp9;
   int (*close_encoder)(struct gpup_encoder *);
   Status (*submit_decode)(struct session *, unsigned *);
   void (*finish_decode)(struct session *);
   struct gpu *(*open_scale)(int, struct device_group *, bool);
   int (*scale)(struct gpu *, const struct gpup_frame *, bool, const struct video_view *,
                uintptr_t, const struct video_view *, const struct video_plan *, const struct caption *);
   int (*finish_scale)(struct gpu *);
   int (*close_scale)(struct gpu *);
};

#include "arl_video.h"

static const struct video_ops *video_backend(enum gpup_video_impl impl) {
   switch (impl) {
   case GPUP_VIDEO_XELP:
   case GPUP_VIDEO_XELPM:
   case GPUP_VIDEO_XE2:
   case GPUP_VIDEO_XE3:
   case GPUP_VIDEO_XE3P: return &arl_video;
   default: return NULL;
   }
}
