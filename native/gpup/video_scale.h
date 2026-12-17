// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>
struct gpu;
enum caption_space { CAPTION_UNSUPPORTED, CAPTION_BT709, CAPTION_HDR10 };
struct caption {
   enum caption_space space;
   // Rows outside [first, end) are implicitly all zero.
   unsigned first, end;
   uint8_t *pixels;
   unsigned width, height;
   uint64_t serial;
   float alpha;
   bool premultiplied;
};
// Width and height include allocation padding. Pitch and UV offset in bytes.
struct video_layout {
   unsigned width, height, pitch, uv, size;
   bool tenbit;
};
struct video_view {
   struct video_layout layout;
   unsigned width, height;
};
int gpup_extend_planes(struct gpu *g, int prime, const struct video_view *src, uintptr_t target,
                       const struct video_view *dst);
struct gpu *gpup_scale_open(int fd);
int gpup_scale_planes(struct gpu *g, int prime, const struct video_view *src, uintptr_t target,
                      const struct video_view *dst, bool linear, bool pq, const struct caption *overlay);
