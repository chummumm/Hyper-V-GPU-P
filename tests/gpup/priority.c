// SPDX-License-Identifier: MIT
// Verify scheduling on two guest contexts without submitting GPU commands.
#include "device.h"

static int get_priority(struct gpu *g, int *out)
{
   struct d3dkmt_getcontextschedulingpriority q = {.context = g->context};
   int rc = GPUP_CALL(g->fd, GETCONTEXTSCHEDULINGPRIORITY, &q);
   if (!rc) *out = q.priority;
   return rc;
}

static int set_priority(struct gpu *g, int priority)
{
   struct d3dkmt_setcontextschedulingpriority q = {.context = g->context, .priority = priority};
   return GPUP_CALL(g->fd, SETCONTEXTSCHEDULINGPRIORITY, &q);
}

int main(void)
{
   int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   if (fd < 0) return 1;
   struct device_group group = {0};
   struct gpu a = {0}, b = {0};
   int ret = 1, v = 0, sibling = 0;
   if (init_queue(&a, fd, UNIT, GPUP_RENDER, &group)) goto done;
   if (init_queue(&b, fd, UNIT, GPUP_RENDER, &group)) goto first;
   if (get_priority(&a, &v) || v || get_priority(&b, &sibling) || sibling) goto both;
   if (set_priority(&a, -1) || get_priority(&a, &v) || v != -1 ||
       get_priority(&b, &sibling) || sibling) goto both;
   if (set_priority(&a, 0) || get_priority(&a, &v) || v) goto both;
   puts("WDDM context priority 0 -> -1 -> 0, peer remained at 0");
   ret = 0;
both:
   if (ret) fprintf(stderr, "context priority failed, errno=%d values=%d/%d\n", errno, v, sibling);
   if (shutdown_hw(&b)) ret = 1;
first:
   if (shutdown_hw(&a)) ret = 1;
done:
   close(fd);
   return ret;
}
