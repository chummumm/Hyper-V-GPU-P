// SPDX-License-Identifier: MIT
#pragma once
#include "arl_abi.h"

// This is also the compiler target for the checked-in compute kernel hashes.
#define ARL_DEVICE_ID 0x7d67
#define ARL_STRING_(id) #id
#define ARL_STRING(id) ARL_STRING_(id)

static const uint16_t arl_compute_name[] = {'C','o','m','p','u','t','e',0};
static const struct gpup_route arl_routes[] = {
   {GPUP_RENDER,  0, 1, NULL},
   {GPUP_COPY,    2, 6, NULL},
   {GPUP_DECODE,  4, 2, NULL},
   {GPUP_DECODE,  1, 2, NULL},
   {GPUP_ENCODE,  1, 2, NULL},
   {GPUP_PROCESS, 3, 4, NULL},
   {GPUP_COMPUTE, 5, 0, arl_compute_name},
};

static unsigned arl_context_record(struct gpup_record *out, unsigned node,
                                   uint32_t pid, const uint32_t *hwid) {
   struct arl_context ctx;
   _Static_assert(sizeof ctx <= sizeof out->bytes, "context record too large");
   arl_pack_context(&ctx, node, pid, hwid);
   memcpy(out->bytes, &ctx, sizeof ctx);
   return sizeof ctx;
}

static unsigned arl_header_record(struct gpup_record *out, unsigned node,
                                  uint64_t fence, uint64_t value) {
   struct arl_header header;
   _Static_assert(sizeof header <= sizeof out->bytes, "submission record too large");
   arl_pack_header(&header, node, fence, value);
   memcpy(out->bytes, &header, sizeof header);
   return sizeof header;
}

// Mesa supplies complete batches. Only the native command builders need
// PIPE_CONTROL (render/compute) or MI_FLUSH_DW (video/copy) and a guard.
static unsigned arl_finish(uint8_t *mem, unsigned words, unsigned node,
                           unsigned marker, uint64_t value) {
   if (marker < 64 || words > marker / 4 - 16) return 0;
   uint64_t target = (uintptr_t)mem + marker;
   const uint32_t flush[8] = {
      0x13004003u, (uint32_t)target, (uint32_t)(target >> 32),
      (uint32_t)value, 0x13579bdfu, 0x05000000u, 0, 0};
   const uint32_t render_flush[8] = {
      0x7a000004u, (1u << 20) | (1u << 14) | (node == 5 ? 0 : (1u << 12)),
      (uint32_t)target, (uint32_t)(target >> 32),
      (uint32_t)value, 0x13579bdfu, 0x05000000u, 0};
   memcpy(mem + 4 * words, node == 0 || node == 5 ? render_flush : flush, sizeof flush);
   return ((words + 9u) & ~1u) * 4;
}

static bool arl_completed(const volatile uint32_t *r, uint64_t value) {
   return !r[-1] && r[0] == (uint32_t)value && r[1] == 0x13579bdfu && !r[2];
}

static const struct gpup_intel_info arl_intel = {
   .device_id = ARL_DEVICE_ID, .timestamp_hz = 19200000, .alignment = 65536,
   .urb_kb = 192, .gtt_size = 1ull << 40, .slice_mask = 1, .subslice_mask = 15, .eu_count = 64,
};

static const struct gpup_backend arl_backend = {
   .vendor = 0x8086, .device = ARL_DEVICE_ID, .vendor_name = "Intel",
   .compiler_device = ARL_STRING(ARL_DEVICE_ID), .compute_name = "Intel 7D67 GPU-P Compute",
   .va_name = "Intel 7D67 H.264, HEVC Main/Main10, VP9 and AV1 via GPU-P DRM (experimental)",
   .video = GPUP_VIDEO_ARL, .intel = &arl_intel, .address_limit = 1ull << 47,
   .routes = arl_routes, .route_count = sizeof arl_routes / sizeof arl_routes[0],
   .context = arl_context_record, .header = arl_header_record,
   .finish = arl_finish, .completed = arl_completed,
};
