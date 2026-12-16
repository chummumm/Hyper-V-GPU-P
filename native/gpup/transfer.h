// SPDX-License-Identifier: MIT
#pragma once
#include "render.h"
uint8_t *gpup_transfer_base(struct gpu *g);
int gpup_transfer(struct gpu *g, uint32_t from, uint32_t to, uint32_t size);
uint64_t gpup_transfer_completed(struct gpu *g);
