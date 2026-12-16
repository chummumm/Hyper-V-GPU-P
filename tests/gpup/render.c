// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include "render.h"

enum { WIDTH=128, HEIGHT=96 };
static uint32_t color(int x,int y) {
   return 0xff000000u | (x<<16) | (y<<8) | ((13*x+19*y)&255);
}
static int draw(struct gpu *g, bool triangle) {
   uint32_t src[WIDTH * HEIGHT];
   const uint32_t bg = 0xffbf298b;
   for (unsigned y = 0; y < HEIGHT; y++)
      for (unsigned x = 0; x < WIDTH; x++)
         src[y * WIDTH + x] = color(x, y);
   const uint32_t *dst = gpup_3d_shape(g, src, bg, triangle);
   if (!dst)
      return 1;
   printf("3DPRIMITIVE %s ", triangle ? "triangle" : "rectangle");
   unsigned mismatches=0, changed=0, expected=0;
   for(int y=0;y<HEIGHT;y++)
      for(int x=0;x<WIDTH;x++){
         int u=x-16,v=y-16;
         bool covered=u>=0 && v>=0 && u<96 && v<64 &&
             (!triangle || (2*u+1)*64 < (2*v+1)*96);
         uint32_t value=dst[y*WIDTH+x];
         changed+=value!=bg;
         expected+=covered;
         mismatches+=value!=(covered?color(u+8,v+8):bg);
      }
   printf("pixels=%d written=%u expected=%u mismatches=%u\n",
          WIDTH*HEIGHT,changed,expected,mismatches);
   return mismatches!=0;
}

static int draw_list(struct gpu *g, unsigned w, unsigned h) {
   const uint32_t bg=0x12345678;
   uint32_t pixels[64*64];
   for (int y=0;y<64;y++)
      for (int x=0;x<64;x++) pixels[y*64+x]=color(x,y);
   unsigned stride=0;
   // Two triangles share a diagonal. A third overlaps them with a
   // mirrored, 1:1 sampled texture. Use even triangle dimensions whose
   // reduced ratio has one even term so no sample lies on its hypotenuse.
   unsigned x0=w/4,y0=h/4;
   struct gpup_vertex verts[]={
      {w-1,h-1,.25f,.25f},{1,h-1,.25f,.25f},{1,1,.25f,.25f},
      {1,1,.25f,.25f},{w-1,1,.25f,.25f},{w-1,h-1,.25f,.25f},
      {x0+64,y0+48,0,.75f},{x0,y0+48,1,.75f},{x0,y0,1,0},
   };
   if (gpup_3d_draw(g,w,h,pixels,64,64,verts,10,bg,&stride) ||
       gpup_3d_draw(g,w,h,pixels,64,64,verts,342,bg,&stride) ||
       gpup_3d_draw(g,w,h,pixels,129,64,verts,9,bg,&stride)) return 1;
   const uint32_t *p=gpup_3d_draw(g,w,h,pixels,64,64,verts,9,bg,&stride);
   if (!p || stride!=((w*4+127)&~127u)) return 1;
   unsigned bad=0, guard=0, overlap=0;
   for (unsigned y=0;y<h;y++)
      for (unsigned x=0;x<stride/4;x++) {
         uint32_t want=x>=1 && x<w-1 && y>=1 && y<h-1 ? color(16,16) : bg;
         unsigned u=x-x0, v=y-y0;
         if (u<64 && v<48 && (u*2+1)*48 < (v*2+1)*64) {
            want=color(63-u,v);
            overlap++;
         }
         if (p[y*(stride/4)+x]!=want) {
            if (x>=w) guard++;
            else bad++;
         }
      }
   printf("3D list %ux%u pixels=%u overlap=%u bad=%u guard=%u\n",w,h,w*h,overlap,bad,guard);
   return bad || guard || overlap!=1536;
}

int main(int argc, char **argv) {
   bool p010 = argc == 9 && !strcmp(argv[2], "p010");
   bool video = p010 || (argc == 9 && !strcmp(argv[2], "nv12"));
   if (argc != 3 && !video)
      return 2;
   unsigned size = video ? strtoul(argv[4], NULL, 10) : WIDTH * HEIGHT * 4;
   if (!strcmp(argv[2],"list")) size=3840*2160*4;
   int fd = open(argv[1], O_RDWR | O_CLOEXEC);
   if (fd < 0)
      return 3;
   struct gpu *g = gpup_3d_open(fd, size);
   close(fd);
   if (!g)
      return 4;
   int rc = 2;
   if (video) {
      unsigned pitch = strtoul(argv[5], NULL, 10), uv = strtoul(argv[6], NULL, 10);
      unsigned w = strtoul(argv[7], NULL, 10), h = strtoul(argv[8], NULL, 10);
      const uint8_t *dst = gpup_3d_sample(g, atoi(argv[3]), size, pitch, uv, w, h, p010);
      if (dst) {
         unsigned row_bytes = w * (p010 ? 2 : 1);
         rc = 0;
         for (unsigned i = 0; i < h + h / 2; i++) {
            unsigned off = i < h ? i * pitch : uv + (i - h) * pitch;
            if (fwrite(dst + off, 1, row_bytes, stdout) != row_bytes)
               rc = 5;
         }
      }
   } else if (!strcmp(argv[2],"list")) {
      static const unsigned sizes[][2]={{128,96},{854,480},{1366,768},{1920,1080},{3840,2160}};
      rc=0;
      for (unsigned i=0;!rc && i<sizeof sizes/sizeof *sizes;i++)
         rc=draw_list(g,sizes[i][0],sizes[i][1]);
   } else if (!strcmp(argv[2], "queue")) {
      rc = gpup_3d_queue(g);
      if (!rc)
         puts("render fence and PIPE_CONTROL marker exact");
   } else if (!strcmp(argv[2], "rect") || !strcmp(argv[2], "tri"))
      rc = draw(g, !strcmp(argv[2], "tri"));
   if (gpup_3d_close(g))
      rc = 6;
   return rc;
}
