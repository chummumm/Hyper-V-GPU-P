#include <dlfcn.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#define LOCAL_DXG_NV12_MOD UINT64_C(0x7e00004458470001)
static inline void *gpup_sym(const char *name)
{
   static void *cached;
   void *lib=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
   if(!lib){
      lib=dlopen("libgpup-link.so.1",RTLD_NOW|RTLD_LOCAL|RTLD_NODELETE);
      if(!lib)return NULL;
      void *empty=NULL;
      if(!__atomic_compare_exchange_n(&cached,&empty,lib,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED)){
         dlclose(lib);
         lib=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
      }
   }
   return dlsym(lib,name);
}
static inline int gpup_on(void) {
   const char *v=getenv("LOCAL_DXG_NV12");
   return v && v[0]=='1' && !v[1];
}


#define LOCAL_DXG_P010_MOD UINT64_C(0x7e00004458470003)
#define DXG_RGBA_MOD UINT64_C(0x7e00004458470002)
static inline int dxg_window(void) {
   const char *p=getenv("LOCAL_DXG_WINDOW");
   return p && (*p=='r'||*p=='w') && !p[1] ? *p : 0;
}
