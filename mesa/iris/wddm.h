// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "hw.h"
const struct gpup_intel_info *gpup_intel_device(int fd);
struct gpu;
int iris_gpup_dup_render_fd(void);
bool gpup_drm_fd(int fd);
int gpup_vk_open(int parent, const char *path);
void gpup_vk_close(int fd);
bool gpup_has_low_priority(int fd);
bool gpup_low_priority(struct gpu *g, uint32_t id);
uint64_t gpup_max_bo_size(int fd);
bool gpup_device_lost(struct gpu *g);
struct gpu *gpup_open_device(int fd);
void gpup_close_device(struct gpu *g);
uint32_t gpup_new_queue(struct gpu *g, enum gpup_engine purpose);
void gpup_drop_queue(struct gpu *g, uint32_t id);
uint32_t gpup_create_bo(int fd, uint64_t size);
void *gpup_map_bo(int fd, uint32_t handle, uint64_t size);
int gpup_bind_bo(struct gpu *g, uint32_t handle, uint64_t addr, uint64_t size, uint32_t *alloc);
int gpup_release_bo(struct gpu *g, uint32_t *alloc);
int gpup_run_batch(struct gpu *g, uint32_t ctx, enum gpup_engine purpose, uint64_t address,
                   uint32_t bytes);
