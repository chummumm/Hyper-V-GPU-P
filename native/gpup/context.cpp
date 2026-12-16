// SPDX-License-Identifier: MIT
#include <dlfcn.h>
#include <unistd.h>
#include <cstdint>
#include <new>
#include "wsl_compute_helper.h"
#include "wsl_compute_helper_types_tokens_structs.h"
#include "UmKmEnum.h"

struct Converter {
   bool media;
   void *handle;
   getSizeRequiredForStructFPT sizeOf;
   tokensToStructFPT translate;
};

extern "C" void release_converter(Converter *c) {
   if (!c)
      return;
   dlclose(c->handle);
   delete c;
}

extern "C" Converter *create_converter(unsigned node) {
   void *handle = dlopen("libwsl_compute_helper.so", RTLD_NOW | RTLD_LOCAL);
   if (!handle)
      return nullptr;
   auto sizeOf =
       reinterpret_cast<getSizeRequiredForStructFPT>(dlsym(handle, getSizeRequiredForStructName));
   auto convert = reinterpret_cast<tokensToStructFPT>(dlsym(handle, tokensToStructName));
   if (sizeOf && convert) {
      if (auto *c = new (std::nothrow) Converter{node == 1, handle, sizeOf, convert})
         return c;
   }
   dlclose(handle);
   return nullptr;
}

template <class T> static int translate(Converter *c, TOK kind, T &args, void *out, size_t maxSize) {
   auto size = c->sizeOf(kind);
   if (!size || size > maxSize)
      return -1;
   bool ok =
       c->translate(kind, out, size, &args.base.header, reinterpret_cast<TokenHeader *>(&args + 1));
   return ok ? static_cast<int>(size) : -1;
}
extern "C" int make_context(Converter *c, void *data, size_t maxSize, uint32_t *hwid) {
   TOKSTR__CREATECONTEXT_PVTDATA args{};
   args.ProcessID.setValue(getpid());
   args.GpuVAContext.setValue(1);
   args.IsMediaUsage.setValue(c->media);
   args.UmdContextType.setValue(c->media ? UMD_MEDIA : UMD_OGL);
   args.pHwContextId.setValue(hwid);
   return translate(c, TOK_S_CREATECONTEXT_PVTDATA, args, data, maxSize);
}
extern "C" int make_header(Converter *c, void *data, size_t maxSize, uint64_t gpuFence, uint64_t value) {
   TOKSTR_COMMAND_BUFFER_HEADER_REC args{};
   args.UmdContextType.setValue(c->media ? UMD_MEDIA : UMD_OGL);
   args.MonitorFenceVA.setValue(gpuFence);
   args.MonitorFenceValue.setValue(value);
   args.RequiresCoherency.setValue(1);
   return translate(c, TOK_S_COMMAND_BUFFER_HEADER_REC, args, data, maxSize);
}
