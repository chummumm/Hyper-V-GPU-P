// SPDX-License-Identifier: MIT
#pragma once
#include "render.h"
uint8_t *gpup_transfer_base(struct gpu *g);
int gpup_transfer(struct gpu *g, uint32_t from, uint32_t to, uint32_t size);
uint64_t gpup_transfer_completed(struct gpu *g);

struct gpup_rect {
   uint32_t src, dst, src_width, src_height, dst_width, dst_height;
   uint32_t x, y, width, height, color;
   bool clear;
};
int gpup_draw_rect(struct gpu *g, const struct gpup_rect *r);
