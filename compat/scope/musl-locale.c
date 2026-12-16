/* x86_64. libstdc++ uses glibc's internal __newlocale and reads the
 * ctype planes at their GNU ABI offsets. The C/C.UTF-8 locales we use
 * have the same narrow case mapping as musl, but musl has no such ABI.
 * Preserve libc's plain newlocale() and all native clients. */
#define _GNU_SOURCE
#include <locale.h>
#include <ctype.h>
#include <errno.h>
#include <dlfcn.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
_Static_assert(offsetof(struct __locale_struct, __ctype_b) == 13*sizeof(void*),"GNU layout");
static locale_t locale_abi(locale_t loc) {
   loc->__ctype_b = *__ctype_b_loc();
   loc->__ctype_tolower = *__ctype_tolower_loc();
   loc->__ctype_toupper = *__ctype_toupper_loc();
   for (unsigned i=0; i<13;i++) loc->__names[i]="C";
   return loc;
}
locale_t __newlocale(int mask,const char *name,locale_t old) {
   /* Only the musl loader provides this already-loaded libc.so handle. */
   void *musl=dlopen("libc.so",RTLD_NOLOAD|RTLD_NOW);
   if (!musl) return newlocale(mask,name,old);
   locale_t (*create)(int,const char *,locale_t)=dlsym(musl,"newlocale");
   dlclose(musl);
   if(!create){errno=ENOSYS;return NULL;}
   locale_t loc=old?old:calloc(1,sizeof(*loc));
   if(!loc)return NULL;
   if(!create(old?mask:0x7fffffff,name,loc)){
      if(!old)free(loc);
      return NULL;
   }
   return locale_abi(loc);
}

