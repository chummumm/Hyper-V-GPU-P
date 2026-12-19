// SPDX-License-Identifier: MIT
#pragma once
enum video_color { VIDEO_KEEP, VIDEO_PQ709, VIDEO_HLG709, VIDEO_601_709, VIDEO_709_601, VIDEO_COLORS };
enum caption_color { SUB_NONE, SUB_709, SUB_601, SUB_PQ, SUB_HLG, SUB_COLORS };
// Fixed-width words only. Addresses are split to keep the OpenCL and C
// declarations identical without address-space-specific pointer fields.
struct gpup_vpp {
   unsigned in_pitch, in_uv, in_10, out_pitch, out_uv, out_10;
   unsigned x, y, width, height, rotation, mirror, linear, extend;
   unsigned conversion, caption, atlas_lo, atlas_hi, caption_pitch;
   unsigned caption_width, caption_height, first, end;
};
