// SPDX-License-Identifier: MIT
// Private WDDM record layout measured on Arrow Lake 7D67. Only the two
// requests used by this driver. Compare with tests/gpup/check-abi.cpp
// before exercising another host driver. No C bitfields or implicit padding.
#pragma once
#include <stdint.h>
#include <string.h>
#if !defined(__x86_64__) || UINTPTR_MAX != UINT64_MAX || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "Only x86-64 little-endian GPU-P guests have been validated"
#endif

struct arl_context {
   uint8_t bytes[144];
};
struct arl_header {
   uint8_t bytes[184];
};

#include "hw.h"

// The private record encodes UMD purpose, never a WDDM ordinal.
static inline uint8_t arl_umd(enum gpup_engine role) {
   switch (role) {
   case GPUP_DECODE:
   case GPUP_ENCODE:
   case GPUP_PROCESS: return 1;
   case GPUP_RENDER:
   case GPUP_COPY: return 4;
   case GPUP_COMPUTE: return 5;
   default: return 0;
   }
}

static inline void arl_pack_context(struct arl_context *ctx, enum gpup_engine role, uint32_t pid,
                                    const uint32_t *hwid) {
   memset(ctx, 0, sizeof *ctx);
   uintptr_t address = (uintptr_t)hwid;
   memcpy(ctx->bytes, &address, sizeof address);
   memcpy(ctx->bytes + 12, &pid, sizeof pid);
   ctx->bytes[19] = arl_umd(role) == 1; // IsMediaUsage
   ctx->bytes[36] = 1;         // GpuVAContext
   ctx->bytes[80] = arl_umd(role);
}

static inline void arl_pack_header(struct arl_header *header, enum gpup_engine role, uint64_t fence,
                                   uint64_t value) {
   memset(header, 0, sizeof *header);
   header->bytes[2] = arl_umd(role);
   header->bytes[8] = 1u << 6; // RequiresCoherency
   memcpy(header->bytes + 48, &fence, sizeof fence);
   memcpy(header->bytes + 56, &value, sizeof value);
}
