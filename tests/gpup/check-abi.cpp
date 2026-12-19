// SPDX-License-Identifier: MIT
// Optional offline comparison with the vendor translator. Never open the
// GPU or submit work. The driver itself has no dependency on the translator.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include "wsl_compute_helper.h"
#include "wsl_compute_helper_types_tokens_structs.h"
#include "UmKmEnum.h"
#include "arl_abi.h"

template<class Record, class Args>
bool compare(const Record &packed, TOK kind, Args &args, getSizeRequiredForStructFPT size,
             tokensToStructFPT convert) {
   alignas(16) uint8_t expected[sizeof(Record)]{};
   if (size(kind) != sizeof(Record) ||
       !convert(kind, expected, sizeof expected, &args.base.header,
                reinterpret_cast<TokenHeader *>(&args + 1)))
      return false;
   return !memcmp(expected, &packed, sizeof packed);
}

int main() {
   void *lib = dlopen(wslComputeHelperLibName, RTLD_NOW | RTLD_LOCAL);
   if (!lib) {
      fputs("Intel reference library unavailable\n", stderr);
      return 2;
   }
   auto size = reinterpret_cast<getSizeRequiredForStructFPT>(dlsym(lib, getSizeRequiredForStructName));
   auto translate = reinterpret_cast<tokensToStructFPT>(dlsym(lib, tokensToStructName));
   if (!size || !translate)
      return 2;
   uint32_t ids[512]{};
   for (unsigned node = 0; node < 6; node++) {
      for (unsigned i = 0; i < 512; i++) {
         const uint32_t pid = i * 2654435761u;
         auto *id = i ? &ids[i] : nullptr;
         uint64_t address = i * 0x12345678000ull;
         uint64_t value = i < 64 ? (1ull << i) : (i == 64 ? 0 : UINT64_MAX - i + 65);
         TOKSTR__CREATECONTEXT_PVTDATA ctx{};
         ctx.ProcessID.setValue(pid);
         ctx.GpuVAContext.setValue(1);
         const bool media = node == 1 || node == 3 || node == 4;
         const auto kind = media ? UMD_MEDIA : node == 5 ? UMD_OCL : UMD_OGL;
         ctx.IsMediaUsage.setValue(media);
         ctx.UmdContextType.setValue(kind);
         ctx.pHwContextId.setValue(id);
         TOKSTR_COMMAND_BUFFER_HEADER_REC hdr{};
         hdr.UmdContextType.setValue(kind);
         hdr.MonitorFenceVA.setValue(address);
         hdr.MonitorFenceValue.setValue(value);
         hdr.RequiresCoherency.setValue(1);
         arl_context a;
         arl_header b;
         memset(&a, 0x55, sizeof a);
         memset(&b, 0xaa, sizeof b);
         static const gpup_engine roles[] = {GPUP_RENDER,GPUP_ENCODE,GPUP_COPY,GPUP_PROCESS,GPUP_DECODE,GPUP_COMPUTE};
         arl_pack_context(&a, roles[node], pid, id);
         arl_pack_header(&b, roles[node], address, value);
         if (!compare(a, TOK_S_CREATECONTEXT_PVTDATA, ctx, size, translate) ||
             !compare(b, TOK_S_COMMAND_BUFFER_HEADER_REC, hdr, size, translate)) {
            fprintf(stderr, "ABI mismatch node=%u case=%u. Do not submit.\n", node, i);
            return 1;
         }
      }
      printf("node=%u contexts=512 headers=512 context_bytes=%zu header_bytes=%zu exact\n",
             node, sizeof(arl_context), sizeof(arl_header));
   }
   dlclose(lib);
}
