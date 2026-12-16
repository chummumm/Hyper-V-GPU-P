// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>
// Internal bring-up API, not a Vulkan ICD or a GL driver. Use a fresh
// render-node file per context. Output is valid up to the next operation.
struct gpu;
struct gpu *gpup_3d_open(int fd, uint32_t output_bytes);
int gpup_3d_close(struct gpu *g);
int gpup_3d_queue(struct gpu *g);
const uint32_t *gpup_3d_shape(struct gpu *g, const uint32_t *texture, uint32_t bg, bool triangle);
// One textured triangle list. Coordinates are pixel edges. Texture coordinates
// are normalized. The returned stride and output allocation are in bytes.
struct gpup_vertex { uint16_t x,y; float u,v; };
const uint32_t *gpup_3d_draw(struct gpu *g, unsigned width, unsigned height,
                            const uint32_t *texture, unsigned tex_w, unsigned tex_h,
                            const struct gpup_vertex *vertices, unsigned count,
                            uint32_t background, unsigned *stride);
const uint8_t *gpup_3d_sample(struct gpu *g, int prime, unsigned size, unsigned pitch,
                               unsigned uv, unsigned width, unsigned height, bool p010);

// At most one batch per context may be outstanding. The producer must
// not reuse or overwrite a surface before gpup_3d_finish returns.
int gpup_3d_begin(struct gpu *g, int prime, unsigned size, unsigned pitch,
                  unsigned uv, unsigned width, unsigned height, bool p010);
const uint8_t *gpup_3d_finish(struct gpu *g);
struct gpup_3d_stats {
   uint64_t imports, reuse, evictions, submitted, completions;
};
void gpup_3d_counters(struct gpu *g, struct gpup_3d_stats *out);

// Export a Linux sync_file for the one in-flight draw. The caller owns the fd.
// The submitting process must still check the completion marker via finish.
int gpup_3d_sync_file(struct gpu *g);
int gpup_compute_square(int fd, const float input[64], float output[64]);
