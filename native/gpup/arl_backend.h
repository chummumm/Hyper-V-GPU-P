// SPDX-License-Identifier: MIT
#pragma once
#include "arl_abi.h"

static unsigned arl_context_record(struct gpup_record *out, enum gpup_engine role,
                                   uint32_t pid, const uint32_t *hwid) {
   if (!arl_umd(role)) return 0;
   struct arl_context ctx;
   _Static_assert(sizeof ctx <= sizeof out->bytes, "context record too large");
   arl_pack_context(&ctx, role, pid, hwid);
   memcpy(out->bytes, &ctx, sizeof ctx);
   return sizeof ctx;
}

static unsigned arl_header_record(struct gpup_record *out, enum gpup_engine role,
                                  uint64_t fence, uint64_t value) {
   if (!arl_umd(role)) return 0;
   struct arl_header header;
   _Static_assert(sizeof header <= sizeof out->bytes, "submission record too large");
   arl_pack_header(&header, role, fence, value);
   memcpy(out->bytes, &header, sizeof header);
   return sizeof header;
}

// Mesa supplies complete batches. Only the native command builders need
// PIPE_CONTROL (render/compute) or MI_FLUSH_DW (video/copy) and a guard.
static unsigned arl_finish(uint8_t *mem, unsigned words, enum gpup_engine role,
                           unsigned marker, uint64_t value) {
   if (marker < 64 || words > marker / 4 - 16) return 0;
   uint64_t target = (uintptr_t)mem + marker;
   const uint32_t flush[8] = {
      0x13004003u, (uint32_t)target, (uint32_t)(target >> 32),
      (uint32_t)value, 0x13579bdfu, 0x05000000u, 0, 0};
   const uint32_t render_flush[8] = {
      0x7a000004u, (1u << 20) | (1u << 14) | (role == GPUP_COMPUTE ? 0 : (1u << 12)),
      (uint32_t)target, (uint32_t)(target >> 32),
      (uint32_t)value, 0x13579bdfu, 0x05000000u, 0};
   memcpy(mem + 4 * words, role == GPUP_RENDER || role == GPUP_COMPUTE ? render_flush : flush, sizeof flush);
   return ((words + 9u) & ~1u) * 4;
}

static bool arl_completed(const volatile uint32_t *r, uint64_t value) {
   return !r[-1] && r[0] == (uint32_t)value && r[1] == 0x13579bdfu && !r[2];
}
