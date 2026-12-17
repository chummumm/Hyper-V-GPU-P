// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>
struct gpu;
struct gpup_frame;
// The VPP plan contains only value types. No VA pointers survive RenderPicture.
enum video_color { VIDEO_KEEP, VIDEO_PQ709, VIDEO_HLG709, VIDEO_601_709, VIDEO_709_601, VIDEO_COLORS };
enum caption_color { SUB_NONE, SUB_709, SUB_601, SUB_PQ, SUB_HLG, SUB_COLORS };
struct video_plan {
   enum video_color color;
   enum caption_color caption;
   unsigned x, y, width, height;
   unsigned rotation, mirror;
   bool linear;
};
struct caption {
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
struct device_group;
struct gpu *gpup_scale_open(int fd, struct device_group *group);
// A successful scale submission pins both pictures until gpup_finish_planes.
int gpup_finish_planes(struct gpu *g);
int gpup_scale_planes(struct gpu *g, const struct gpup_frame *input, bool resident,
                      const struct video_view *src, uintptr_t target,
                      const struct video_view *dst, const struct video_plan *plan, const struct caption *overlay);
