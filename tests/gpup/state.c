// SPDX-License-Identifier: MIT
// Exercise the optional WDDM device-state query on a healthy, idle queue.
#include "device.h"

int main(void) {
   int fd=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
   struct gpu g={.fd=-1};
   if (fd<0 || init_hw(&g,fd,4*UNIT,GPUP_ENCODE)) return 1;
   int rc=0;
   if (g.can_query_state) {
      struct d3dkmt_getdevicestate s={.device=g.dev,.state_type=_D3DKMT_DEVICESTATE_EXECUTION};
      rc=GPUP_CALL(g.fd,GETDEVICESTATE,&s);
      printf("state query=%d execution=%d\n",rc,(int)s.execution_state);
      if (!rc && s.execution_state!=_D3DKMT_DEVICEEXECUTION_ACTIVE) rc=1;
   } else puts("state unavailable on this kernel");
   rc|=shutdown_hw(&g);
   close(fd);
   return rc!=0;
}
