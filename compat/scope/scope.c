/* Local DXCore dependency of the Linux x86-64 D3D12 Gallium driver.
 * Only an ARL video submission on this thread owns the extra Lock2 refs.
 * Match the DXG ABI of the deployed guest. Never substitute a CPU pointer. */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <stdatomic.h>
struct map_record { unsigned dev,alloc,flags,pad; uint64_t cpu; };
struct unmap_record { unsigned dev,alloc; };
#define LOCK2 _IOWR(0x47,0x25,struct map_record)
#define UNLOCK2 _IOWR(0x47,0x37,struct unmap_record)

_Static_assert(sizeof(struct map_record) == 24 && sizeof(struct unmap_record) == 8,
               "Unexpected dxg lock ABI");
static atomic_bool dxg_active;
static _Thread_local unsigned depth, count;
static _Thread_local int failed;
static _Thread_local unsigned long frames, acquired, released, errors;
struct hold {
   int fd;
   struct unmap_record key;
};
static _Thread_local struct hold held[512];

static void
record_error(const char *where)
{
   ++errors;
   failed = 1;
   if (errors == 1)
      fprintf(stderr, "BR failed DXG submission mapping: %s\n", where);
}

/* This object is dlopened locally. Refuse video submission if DXCore had
 * already been loaded elsewhere and did not bind through this object. */
int
gpup_submit(int begin)
{
   if (begin) {
      if (!atomic_load_explicit(&dxg_active, memory_order_relaxed) || failed)
         return 0;
      ++depth;
      return 1;
   }
   if (!depth)
      return 0;
   if (--depth)
      return !failed;
   int saved = errno;
   while (count) {
      struct hold *h = &held[--count];
      if (syscall(SYS_ioctl, h->fd, UNLOCK2, &h->key))
         record_error("unlock");
      else
         ++released;
   }
   ++frames;
   if ((frames == 1 || frames % 60 == 0) && getenv("BR_AUDIT"))
      fprintf(stderr, "BR locks closed frame=%lu held=%lu released=%lu errors=%lu\n",
              frames, acquired, released, errors);
   errno = saved;
   return !failed;
}

static void
retain(int fd, struct map_record x)
{
   for (unsigned i = 0; i < count; ++i)
      if (held[i].fd == fd && held[i].key.dev == x.dev && held[i].key.alloc == x.alloc)
         return;
   if (count == sizeof(held) / sizeof(held[0])) {
      record_error("capacity");
      return;
   }
   uint64_t expected = x.cpu;
   if (syscall(SYS_ioctl, fd, LOCK2, &x)) {
      record_error("lock");
      return;
   }
   held[count++] = (struct hold){ fd, { x.dev, x.alloc } };
   ++acquired;
   if (!expected || expected != x.cpu)
      record_error("mapping changed");
}

int
ioctl(int fd, unsigned long op, ...)
{
   va_list ap;
   va_start(ap, op);
   void *ptr = va_arg(ap, void *);
   va_end(ap);
   int rc = syscall(SYS_ioctl, fd, op, ptr);
   if (!rc && _IOC_TYPE(op) == 0x47) {
      if (!atomic_load_explicit(&dxg_active, memory_order_relaxed))
         atomic_store_explicit(&dxg_active, 1, memory_order_relaxed);
      if (op == LOCK2 && ptr && depth) {
         int saved = errno;
         retain(fd, *(struct map_record *)ptr);
         errno = saved;
      }
   }
   return rc;
}
