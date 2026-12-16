// SPDX-License-Identifier: MIT
// Small direct 3D smoke test for 7D67. IGT supplies the shaders and state;
// our driver supplies memory, queues, completion and the DRM transport.
#include "device.h"
#include "shared.h"
#include "render.h"
#include <i915_drm.h>
#include "gen9_render.h"
#include "xe2_render.h"

enum { WIDTH=128, HEIGHT=96, ROW=WIDTH*4, SOURCE=UNIT, DEST=2*UNIT };
struct intel_buf {
   unsigned width,height,bpp,depth,handle,tiling,compression,mocs_index;
   struct { uint64_t offset; } addr;
   struct { unsigned stride,offset; } surface[1], ccs[1];
   struct { unsigned offset; bool disable; } cc;
};
struct intel_bb {
   unsigned pos,handle,devid;
   uint64_t batch_offset, source, dest;
   uint8_t *mem;
   bool triangle;
};

#define igt_assert assert
#define igt_assert_lte(a,b) assert((a)<=(b))
#define HAS_4TILE(d) true
#define intel_gen(d) 12
#define intel_buf_pxp(b) false
#define intel_buf_width(b) ((b)->width)
#define intel_buf_height(b) ((b)->height)
#define intel_bb_flush_render(b) ((void)0)
#define intel_bb_add_intel_buf(b,s,w) ((void)0)
#define DIV_ROUND_UP(a,b) (((a)+(b)-1)/(b))
#define I915_TILING_64 5
#define I915_TILING_Yf 3
#define I915_TILING_Ys 4
#define I915_COMPRESSION_MEDIA 1
#define I915_COMPRESSION_RENDER 2
#define BASE_ADDRESS_MODIFY 1
static unsigned intel_bb_offset(struct intel_bb *b) {return b->pos;}
static void intel_bb_ptr_set(struct intel_bb *b,unsigned pos) {
   assert(pos==0 || pos==2048);
   b->pos=pos;
}
static void *intel_bb_ptr_align(struct intel_bb *b,unsigned a) {
   b->pos=(b->pos+a-1)&~(a-1);
   assert(b->pos>=2048 && b->pos<=4096-128);
   return b->mem+b->pos;
}
static unsigned intel_bb_ptr_add_return_prev_offset(struct intel_bb *b,unsigned n) {
   unsigned p=b->pos;
   assert(n<=4096-p);
   b->pos+=n;
   return p;
}
static void intel_bb_out(struct intel_bb *b,uint32_t v) {
   memcpy(b->mem+intel_bb_ptr_add_return_prev_offset(b,4),&v,4);
}
static unsigned intel_bb_copy_data(struct intel_bb *b,const void *p,size_t n,unsigned a) {
   void *dst=intel_bb_ptr_align(b,a);
   unsigned pos=intel_bb_ptr_add_return_prev_offset(b,n);
   memcpy(dst,p,n);
   return pos;
}
static uint64_t intel_bb_offset_reloc_with_delta(struct intel_bb *b,unsigned handle,
          unsigned r,unsigned w,unsigned delta,unsigned pos,uint64_t addr) {
   assert(delta==0 && pos>=2048 && pos+8<=4096);
   assert((handle==2 && addr==b->source) ||
          (handle==3 && addr==b->dest));
   return addr;
}
static void intel_bb_emit_reloc(struct intel_bb *b,unsigned h,unsigned r,unsigned w,
          unsigned delta,uint64_t addr) {
   assert(h==b->handle && addr==b->batch_offset && delta<4096);
   uint64_t va=addr+delta;
   intel_bb_out(b,va);
   intel_bb_out(b,va>>32);
}
#include "igt-state.inc"


struct gpu *gpup_3d_open(int fd, uint32_t output_bytes) {
   if (output_bytes > 32 * 1024 * 1024)
      return NULL;
   struct gpu *g = calloc(1, sizeof *g);
   if (!g)
      return NULL;
   g->fd = -1;
   unsigned span = DEST + ((output_bytes + UNIT - 1) & ~(UNIT - 1));
   if (init_hw(g, fd, span, 0)) {
      free(g);
      return NULL;
   }
   return g;
}
int gpup_3d_close(struct gpu *g) {
   int rc = shutdown_hw(g);
   free(g);
   return rc;
}
int gpup_3d_queue(struct gpu *g) {
   return g->failed ? -1 : run_hw(g, 0);
}
static int blit(struct gpu *g, uintptr_t src, uintptr_t dst, unsigned pitch, unsigned bpp,
                unsigned w, unsigned h, bool shape, bool triangle) {
   memset(g->mem, 0, 4096);
   struct intel_bb b = {.handle=1, .devid=0x7d67, .batch_offset=(uintptr_t)g->mem,
                         .source=src, .dest=dst, .mem=g->mem, .triangle=triangle};
   struct intel_buf in = {.width=w, .height=h, .handle=2, .bpp=bpp, .depth=bpp, .mocs_index=5,
                          .addr.offset=src, .surface[0].stride=pitch};
   struct intel_buf out = in;
   if (!shape)
      in.tiling = I915_TILING_Y; // On this platform IGT selects Tile4 for tiled mode 3.
   out.handle = 3;
   out.addr.offset = dst;
   unsigned from = shape ? 8 : 0, to = shape ? 16 : 0;
   _gen9_render_op(&b, &in, from, from, shape ? 96 : w, shape ? 64 : h, &out, to, to,
                   NULL, NULL, gen12p71_render_copy, sizeof(gen12p71_render_copy));
   return run_hw(g, b.pos / 4);
}
const uint32_t *gpup_3d_shape(struct gpu *g, const uint32_t *texture, uint32_t bg, bool triangle) {
   if (!texture || g->failed || g->span < DEST + HEIGHT * ROW)
      return NULL;
   uint32_t *src = (void *)(g->mem + SOURCE), *dst = (void *)(g->mem + DEST);
   memcpy(src, texture, HEIGHT * ROW);
   for (unsigned i = 0; i < WIDTH * HEIGHT; i++)
      dst[i] = bg;
   return blit(g, (uintptr_t)src, (uintptr_t)dst, ROW, 32, WIDTH, HEIGHT, true, triangle) ? NULL : dst;
}

// Sample the same Tile4 GEM object from both planes. Only the separate
// 3D render target is read by the CPU for verification, never the input.
const uint8_t *gpup_3d_sample(struct gpu *g, int prime, unsigned size, unsigned pitch,
                               unsigned uv, unsigned width, unsigned height, bool p010) {
   // For P010 each 16-bit component is sampled as two UNORM bytes.
   // No color conversion or interpolation, so all ten bits survive.
   unsigned bytes = p010 ? 2 : 1;
   if (prime < 0 || !width || !height || width > 3840 || height > 2160 || (width | height) & 1 ||
       pitch != ((width * bytes + 127) & ~127u) || uv != pitch * ((height + 31) & ~31u) ||
       size < uv + pitch * ((height / 2 + 31) & ~31u) || size > g->span - DEST)
      return NULL;
   struct gpup_frame frame = {0};
   if (acquire_frame(g, &frame, size, prime))
      return NULL;
   uintptr_t dst = (uintptr_t)g->mem + DEST;
   int rc = blit(g, frame.addr, dst, pitch, 8 * bytes, width, height, false, false);
   if (!rc)
      rc = blit(g, frame.addr + uv, dst + uv, pitch, 16 * bytes, width / 2, height / 2, false, false);
   rc |= release_frame(g, &frame);
   return rc ? NULL : (void *)dst;
}
