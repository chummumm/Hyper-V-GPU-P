// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>
struct gpu;
int iris_gpup_dup_render_fd(void);
bool gpup_drm_fd(int fd);
struct gpu *gpup_open_device(int fd);
void gpup_close_device(struct gpu *g);
uint32_t gpup_new_queue(struct gpu *g, unsigned node);
void gpup_drop_queue(struct gpu *g, uint32_t id);
uint32_t gpup_create_bo(int fd, uint64_t size);
void *gpup_map_bo(int fd, uint32_t handle, uint64_t size);
int gpup_bind_bo(struct gpu *g, uint32_t handle, uint64_t addr, uint64_t size, uint32_t *alloc);
int gpup_release_bo(struct gpu *g, uint32_t *alloc);
int gpup_run_batch(struct gpu *g, uint32_t ctx, unsigned node, uint64_t address,
                   uint32_t bytes);
