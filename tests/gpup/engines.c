// SPDX-License-Identifier: MIT
#include "device.h"
#include "copy.h"
#include "vebox.h"

#include "media_layout.h"

static int video_test(struct gpu *g, unsigned w, unsigned h, bool ten) {
   unsigned width = w * (ten ? 2 : 1), pitch = (width+127) & ~127u;
   unsigned uv = (h+31) & ~31u;
   unsigned size = pitch*(uv + ((h/2+31) & ~31u));
   uint8_t *src=g->mem+UNIT, *dst=src+size+UNIT;
   if (2*size + 3*UNIT > g->span) return 1;
   memset(src,0x31,size);
   memset(dst-UNIT,0x97,size+2*UNIT);
   for (unsigned r=0;r<h+h/2;r++) {
      unsigned y=r<h?r:r-h+uv;
      for (unsigned x=0;x<width;x++)
         src[gpup_tiled_byte(g->hw->family->verx10,pitch,x,y)]=(x*17+y*97+(x>>8)+r*7) & 255;
   }
   if (detile(g,(uintptr_t)src,(uintptr_t)dst,w,h,pitch,uv,ten)) return 2;
   for (unsigned r=0;r<h+h/2;r++) {
      unsigned y=r<h?r:r-h+uv;
      for (unsigned x=0;x<width;x++)
         if (dst[y*pitch+x] != src[gpup_tiled_byte(g->hw->family->verx10,pitch,x,y)]) {
            fprintf(stderr,"VE mismatch at (%u,%u) %u vs %u\n",x,y,dst[y*pitch+x],src[gpup_tiled_byte(g->hw->family->verx10,pitch,x,y)]);
            return 3;
         }
   }
   for (unsigned i=0;i<UNIT;i++)
      if ((dst-UNIT)[i]!=0x97 || dst[size+i]!=0x97) return 4;
   printf("node=%u %ux%u %s %s->linear exact guards=ok\n",g->node,w,h,
          ten?"P010":"NV12",g->hw->family->verx10==120?"Y":"Tile4");
   return 0;
}

int main(void) {
   int fd=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
   struct gpu g={.fd=-1};
   if (fd<0 || init_hw(&g,fd,4*UNIT,GPUP_COPY)) return 1;
   for (unsigned i=0;i<UNIT;i++) g.mem[UNIT+i]=(i*37+i/256)%251;
   unsigned copy_node=g.node;
   if (linear_copy(&g,(uintptr_t)g.mem+UNIT,(uintptr_t)g.mem+2*UNIT,UNIT) ||
       memcmp(g.mem+UNIT,g.mem+2*UNIT,UNIT) || shutdown_hw(&g)) return 2;
   printf("node=%u 64 KiB linear copy exact\n",copy_node);
   if (init_hw(&g,fd,52*1024*1024,GPUP_PROCESS)) return 3;
   unsigned sizes[][2]={{128,64},{854,480},{1920,1080},{3840,2160}};
   for (unsigned i=0;i<4;i++)
      for (unsigned j=0;j<2;j++)
         if (video_test(&g,sizes[i][0],sizes[i][1],j)) return 4;
   if (shutdown_hw(&g)) return 5;
   close(fd);
   return 0;
}
