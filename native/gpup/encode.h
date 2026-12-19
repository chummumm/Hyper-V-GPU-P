// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// Native CQP experiment, one stream per context. Returned Annex B access
// units are owned by the encoder and valid until the next frame or close.
struct gpup_encoder;
struct gpup_encoder *gpup_encode_open(int fd, unsigned width, unsigned height, unsigned qp, unsigned gop);
// Optional before the first frame. Without this, raw input has no known timing.
int gpup_encode_framerate(struct gpup_encoder *enc, unsigned num, unsigned den);
int gpup_encode_nv12(struct gpup_encoder *enc, const uint8_t *pixels, unsigned size, const uint8_t **out);
// Borrow a synchronized native NV12 native-tiled PRIME object until this call returns.
// Both planes use pitch bytes per row, with Y at zero and UV at uv_offset bytes.
int gpup_encode_prime(struct gpup_encoder *enc, int fd, unsigned size, unsigned pitch,
                      unsigned uv_offset, const uint8_t **out);
int gpup_encode_close(struct gpup_encoder *enc);
