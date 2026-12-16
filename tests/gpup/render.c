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

int main(int argc, char **argv) {
   bool p010 = argc == 9 && !strcmp(argv[2], "p010");
   bool video = p010 || (argc == 9 && !strcmp(argv[2], "nv12"));
   if (argc != 3 && !video)
      return 2;
   unsigned size = video ? strtoul(argv[4], NULL, 10) : WIDTH * HEIGHT * 4;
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
