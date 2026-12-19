// SPDX-License-Identifier: MIT
// Small direct 3D smoke test for 7D67. IGT supplies the shaders and state;
// our driver supplies memory, queues, completion and the DRM transport.
#include "device.h"
#include "shared.h"
#include "copy.h"
#include "compute_packet.h"
#include "transfer.h"
#include "video_scale.h"
#include <va/va.h>
#include <i915_drm.h>
#include "gen9_render.h"
#include "xe2_render.h"

enum { WIDTH=128, HEIGHT=96, ROW=WIDTH*4, VERTEX_PAGE=24576, SOURCE=UNIT, DEST=2*UNIT };
struct intel_buf {
   unsigned width,height,bpp,depth,handle,tiling,compression,mocs_index,format;
   struct { uint64_t offset; } addr;
   struct { unsigned stride,offset; } surface[1], ccs[1];
   struct { unsigned offset; bool disable; } cc;
};
struct intel_bb {
   unsigned pos,handle,devid;
   uint64_t batch_offset, source, dest;
   uint8_t *mem;
   unsigned vertex_count;
   bool triangle;
   bool scale, linear, p010_filter, vpp;
   const struct intel_buf *uv, *caption;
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
          (handle==3 && addr==b->dest) ||
          (handle==4 && b->uv && addr==b->uv->addr.offset) ||
          (handle==5 && b->caption && addr==b->caption->addr.offset));
   return addr;
}
static void intel_bb_emit_reloc(struct intel_bb *b,unsigned h,unsigned r,unsigned w,
          unsigned delta,uint64_t addr) {
   assert(h==b->handle && addr==b->batch_offset && (delta<4096 || (b->vertex_count && delta==VERTEX_PAGE)));
   uint64_t va=addr+delta;
   intel_bb_out(b,va);
   intel_bb_out(b,va>>32);
}
enum { PQ_PROGRAM = 16384 };
struct vpp_program {
   const uint32_t (*code)[4];
   unsigned size;
   uint8_t constants[20];
};
#include "pq-state.inc"
#include "igt-state.inc"


enum { FIRST_STATE = 8192, SECOND_STATE = 12288 };
struct caption_texture {
   struct gpup_frame frame;
   uint64_t serial;
   unsigned stride, height, first, end;
   float alpha;
   bool premultiplied;
};
struct render_context {
   struct gpu gpu;
   struct import_cache cache;
   uint64_t submitted, completions;
   // Allocate the second texture only on a change with a reader in flight.
   struct caption_texture atlas[2];
   unsigned recent;
   bool sampled, scale;
};

void gpup_3d_counters(struct gpu *g, struct gpup_3d_stats *out) {
   const struct render_context *ctx = (struct render_context *)g;
   *out = (struct gpup_3d_stats){ctx->cache.imports, ctx->cache.reuse, ctx->cache.evictions,
                                ctx->submitted, ctx->completions};
}

static struct gpu *open_render(int fd, uint32_t output_bytes, struct device_group *group,
                               enum gpup_engine engine) {
   if (output_bytes > 32 * 1024 * 1024)
      return NULL;
   struct gpu *g = calloc(1, sizeof(struct render_context));
   if (!g)
      return NULL;
   g->fd = -1;
   ((struct render_context *)g)->cache.limit = CACHE_SLOTS;
   unsigned overhead = engine == GPUP_COMPUTE ? 2*CS_SLOT : output_bytes ? CS_SLOT : DEST;
   unsigned span = overhead + ((output_bytes + UNIT - 1) & ~(UNIT - 1));
   if (init_queue(g,fd,span,engine,group)) {
      free(g);
      return NULL;
   }
   return g;
}
struct gpu *gpup_3d_open(int fd, uint32_t output_bytes) {
   return open_render(fd,output_bytes?output_bytes:1,NULL,GPUP_RENDER);
}
// A decoder's reference pool may exceed the small external-import cache.
// Reuse the bindings for its active slots without preallocating any surfaces.
struct gpu *gpup_scale_open(int fd, struct device_group *group, bool compute) {
   struct gpu *g = open_render(fd,0,group,compute ? GPUP_COMPUTE : GPUP_RENDER);
   if (g && !compute && !gpup_has_lpg_shaders(g->hw)) {
      gpup_3d_close(g);
      return NULL;
   }
   if (g) {
      struct render_context *ctx=(void *)g;
      ctx->cache.limit=MAX_SURFACES;
      ctx->scale=true;
   }
   return g;
}

int gpup_3d_close(struct gpu *g) {
   struct render_context *ctx = (struct render_context *)g;
   int rc = 0;
   while (ctx->scale && g->pending && ctx->completions<ctx->submitted && !rc)
      rc=gpup_finish_planes(g);
   if (!rc && g->pending) rc=complete_hw(g);
   rc |= clear_imports(g, &ctx->cache);
   for (unsigned i = 0; i < 2; i++) rc |= release_frame(g, &ctx->atlas[i].frame);
   rc |= shutdown_hw(g);
   free(g);
   return rc;
}
int gpup_3d_queue(struct gpu *g) {
   return g->failed ? -1 : run_hw(g, 0);
}
enum source_layout { SHAPE, TILE_INPUT, LINEAR_INPUT };
static unsigned emit_blit(const struct gpu *g, uint8_t *state, uintptr_t src, uintptr_t dst, unsigned pitch, unsigned bpp,
                unsigned w, unsigned h, enum source_layout layout, bool triangle) {
   bool shape = layout == SHAPE;
   memset(state, 0, 4096);
   struct intel_bb b = {.handle=1, .devid=g->hw->device, .batch_offset=(uintptr_t)state,
                         .source=src, .dest=dst, .mem=state, .triangle=triangle};
   struct intel_buf in = {.width=w, .height=h, .handle=2, .bpp=bpp, .depth=bpp, .mocs_index=5,
                          .addr.offset=src, .surface[0].stride=pitch};
   struct intel_buf out = in;
   if (layout == TILE_INPUT)
      in.tiling = I915_TILING_Y; // On this platform IGT selects Tile4 for tiled mode 3.
   out.handle = 3;
   out.addr.offset = dst;
   unsigned from = shape ? 8 : 0, to = shape ? 16 : 0;
   _gen9_render_op(&b, &in, from, from, shape ? 96 : w, shape ? 64 : h, &out, to, to,
                   NULL, NULL, gen12p71_render_copy, sizeof(gen12p71_render_copy));
   return b.pos;
}
const uint32_t *gpup_3d_shape(struct gpu *g, const uint32_t *texture, uint32_t bg, bool triangle) {
   if (!g || !gpup_has_lpg_shaders(g->hw) || !texture || g->failed || g->pending || g->span < DEST + HEIGHT * ROW)
      return NULL;
   uint32_t *src = (void *)(g->mem + SOURCE), *dst = (void *)(g->mem + DEST);
   memcpy(src, texture, HEIGHT * ROW);
   for (unsigned i = 0; i < WIDTH * HEIGHT; i++)
      dst[i] = bg;
   unsigned bytes = emit_blit(g, g->mem, (uintptr_t)src, (uintptr_t)dst,
                              ROW, 32, WIDTH, HEIGHT, SHAPE, triangle);
   return run_hw(g, bytes / 4) ? NULL : dst;
}

const uint32_t *gpup_3d_draw(struct gpu *g, unsigned width, unsigned height,
                            const uint32_t *texture, unsigned tex_w, unsigned tex_h,
                            const struct gpup_vertex *vertices, unsigned count,
                            uint32_t background, unsigned *stride) {
   _Static_assert(sizeof(struct gpup_vertex)==VERTEX_SIZE && VERTEX_PAGE+4096<=SOURCE,
                  "R16G16_SSCALED + R32G32_FLOAT");
   if (!g || !gpup_has_lpg_shaders(g->hw) || g->failed || g->pending || !vertices || !texture || !stride ||
       !width || !height || width>3840 || height>2160 ||
       !tex_w || tex_w>128 || !tex_h || tex_h>128 ||
       !count || count%3 || count>4096/VERTEX_SIZE) return NULL;
   unsigned pitch=(width*4+127)&~127u, tp=(tex_w*4+127)&~127u;
   if (DEST+pitch*height>g->span) return NULL;
   for (unsigned i=0;i<count;i++) {
      const struct gpup_vertex *v=vertices+i;
      if (v->x>width || v->y>height ||
          !(v->u>=0 && v->u<=1 && v->v>=0 && v->v<=1)) return NULL;
   }
   uint8_t *base=g->mem;
   uint32_t *dst=(void *)(base+DEST);
   memcpy(base+VERTEX_PAGE,vertices,count*VERTEX_SIZE);
   for (unsigned y=0;y<tex_h;y++)
      memcpy(base+SOURCE+tp*y,texture+tex_w*y,tex_w*4);
   for (unsigned i=0;i<pitch*height/4;i++) dst[i]=background;
   memset(base,0,4096);
   struct intel_bb b={.handle=1,.devid=g->hw->device,.mem=base,.batch_offset=(uintptr_t)base,
                      .source=(uintptr_t)base+SOURCE,.dest=(uintptr_t)dst,
                      .triangle=true,.vertex_count=count};
   struct intel_buf in={.width=tex_w,.height=tex_h,.handle=2,.bpp=32,.depth=32,.mocs_index=5,
                        .addr.offset=b.source,.surface[0].stride=tp};
   struct intel_buf out={.width=width,.height=height,.handle=3,.bpp=32,.depth=32,.mocs_index=5,
                         .addr.offset=b.dest,.surface[0].stride=pitch};
   _gen9_render_op(&b,&in,0,0,width,height,&out,0,0,NULL,NULL,
                   gen12p71_render_copy,sizeof(gen12p71_render_copy));
   if (run_hw(g,b.pos/4)) return NULL;
   *stride=pitch;
   return dst;
}

static int submit_planes(struct gpu *g, unsigned y, unsigned c, unsigned offset, unsigned ahead) {
   uint8_t *batch = g->mem + offset;
   const uint8_t *luma = batch + FIRST_STATE, *chroma = batch + SECOND_STATE;
   const uint32_t stall[] = {0x7a000004u, (1u << 20) | (1u << 12), 0, 0, 0, 0};
   unsigned len = y + sizeof stall + c;
   if (len > 4000 || len % 4)
      return -1;
   memset(batch, 0, 4096);
   memcpy(batch, luma, y);
   memcpy(batch + y, stall, sizeof stall);
   memcpy(batch + y + sizeof stall, chroma, c);
   if (submit_slot(g, len / 4, GPUP_RENDER, offset, ahead))
      return -1;
   ((struct render_context *)g)->submitted++;
   return 0;
}

static bool valid_view(const struct video_view *v) {
   const struct video_layout *l = &v->layout;
   return v->width && v->height && !((v->width | v->height) & 1) &&
          v->width <= l->width && v->height <= l->height && l->width <= 3840 && l->height <= 2160 &&
          l->pitch == ((l->width * (l->tenbit ? 2 : 1) + 127) & ~127u) &&
          l->uv == l->pitch * ((l->height + 31) & ~31u) &&
          l->size >= l->uv + l->pitch * ((l->height / 2 + 31) & ~31u);
}

static struct intel_buf plane(const struct video_view *v, uintptr_t base, unsigned index, unsigned handle) {
   unsigned bits = (v->layout.tenbit ? 16 : 8) << index;
   unsigned format = v->layout.tenbit ? (index ? SURFACEFORMAT_R16G16_UNORM : SURFACEFORMAT_R16_UNORM) : 0;
   return (struct intel_buf){.width=v->width >> index, .height=v->height >> index,
                             .handle=handle, .bpp=bits, .depth=bits, .format=format,
                             .tiling=I915_TILING_Y, .mocs_index=5,
                             .addr.offset=base + (index ? v->layout.uv : 0),
                             .surface[0].stride=v->layout.pitch};
}

// Upload only the subtitle texture. A retained subtitle stays resident
// across video frames. Filtering premultiplied pixels avoids colored halos.
static bool caption_matches(const struct caption_texture *t, const struct caption *c) {
   return t->serial == c->serial && t->alpha == c->alpha && t->premultiplied == c->premultiplied;
}

static int caption_texture(struct render_context *ctx, const struct caption *c, struct intel_buf *out,
                           unsigned *index, bool busy) {
   if (!c->width || !c->height || c->width > 3840 || c->height > 2160 || !c->serial ||
       c->end>c->height || c->first>c->end || !(c->alpha>=0.f && c->alpha<=1.f))
      return -1;
   unsigned stride = (c->width*4 + 127) & ~127u;
   unsigned size = (stride*c->height + UNIT-1) & ~(UNIT-1);
   unsigned i = ctx->recent;
   if (!caption_matches(&ctx->atlas[i], c) &&
       ((busy && ctx->sampled) || caption_matches(&ctx->atlas[i ^ 1], c)))
      i ^= 1;
   struct caption_texture *t = &ctx->atlas[i];
   struct gpup_frame *f = &t->frame;
   *index = i;
   if (f->size != size) {
      t->serial = 0;
      t->stride = 0;
      if (release_frame(&ctx->gpu, f)) return -1;
      if (acquire_frame(&ctx->gpu, f, size, -1))
         return busy && ctx->sampled && !ctx->gpu.failed ? -EAGAIN : -1;
   }
   if (!caption_matches(t,c)) {
      struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
      uint8_t *base = mmap(NULL, size, PROT_WRITE | PROT_READ, MAP_SHARED, f->prime, 0);
      if (base == MAP_FAILED)
         return -1;
      if (ioctl(f->prime, DMA_BUF_IOCTL_SYNC, &sync)) {
         munmap(base, size);
         return -1;
      }
      t->serial = 0;
      // Clear only rows left behind by the previous caption. A new atlas
      // or a changed layout has no valid row history.
      if (t->stride != stride || t->height != c->height) {
         memset(base, 0, size);
      } else {
         unsigned top = c->first < t->end ? c->first : t->end;
         unsigned bottom = c->end > t->first ? c->end : t->first;
         if (t->first < top)
            memset(base + t->first*stride, 0, (top-t->first)*stride);
         if (bottom < t->end)
            memset(base + bottom*stride, 0, (t->end-bottom)*stride);
      }
      t->stride = 0;
      for (unsigned y = c->first; y < c->end; y++) {
         const uint8_t *in = c->pixels + y*c->width*4;
         uint8_t *row = base + y*stride;
         if (c->premultiplied && c->alpha == 1.0f) {
            memcpy(row, in, c->width*4);
            continue;
         }
         for (unsigned x = 0; x < c->width*4; x += 4) {
            float scale = c->alpha * (c->premultiplied ? 1.0f : in[x+3] / 255.0f);
            for (unsigned k = 0; k < 3; k++)
               row[x+k] = in[x+k] * scale + .5f;
            row[x+3] = in[x+3] * c->alpha + .5f;
         }
      }
      sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
      int err = ioctl(f->prime, DMA_BUF_IOCTL_SYNC, &sync);
      munmap(base, size);
      if (err) return -1;
      t->stride = stride;
      t->height = c->height;
      t->first = c->first;
      t->end = c->end;
      t->serial = c->serial;
      t->alpha = c->alpha;
      t->premultiplied = c->premultiplied;
   }
   *out = (struct intel_buf){.width=c->width, .height=c->height, .handle=4,
                             .bpp=32, .depth=32, .mocs_index=5, .tiling=I915_TILING_NONE,
                             .addr.offset=f->addr, .surface[0].stride=stride};
   return 0;
}

// Substitute only the immediate words verified by the shader generator.
// Map output to source by undoing mirroring first, then clockwise rotation.
// Saturate before scaling into the crop so bilinear taps cannot bleed in
// from outside it. Luma and chroma have different half-texel margins.
static void set_coordinates(uint32_t code[][4], const uint8_t *slots,
                            const struct video_plan *p, const struct video_view *src,
                            unsigned plane) {
   for (unsigned axis = 0; axis < 2; axis++) {
      unsigned input = axis ^ (p->rotation & 1);
      bool reverse = p->rotation == VA_ROTATION_180 ||
                     p->rotation == (axis ? VA_ROTATION_90 : VA_ROTATION_270);
      reverse ^= p->mirror == (input ? VA_MIRROR_VERTICAL : VA_MIRROR_HORIZONTAL);
      unsigned count = (axis ? p->height : p->width) >> plane;
      unsigned start = (axis ? p->y : p->x) >> plane;
      float full = (axis ? src->height : src->width) >> plane;
      float slope = count > 1 ? (float)count / (count - 1) : 0;
      if (reverse) slope = -slope;
      const float values[] = {input ? 0 : slope, input ? slope : 0, (1 - slope) * .5f,
                              (count - 1) / full, (start + .5f + (p->linear ? 1.0f/512 : 0)) / full};
      for (unsigned j = 0; j < 5; j++)
         memcpy(&code[*slots++][3], &values[j], sizeof(float));
   }
}

// The VA path orders local input dependencies before this batch. The two
// slots of a scale context have independent state, instructions and guard words.
static int process_planes(struct gpu *g, bool extend, int prime, uintptr_t source,
                          const struct video_view *src, uintptr_t target,
                          const struct video_view *dst, const struct video_plan *plan, const struct caption *overlay) {
   struct render_context *ctx = (struct render_context *)g;
   uint64_t ahead = ctx->submitted - ctx->completions;
   bool compute=g->purpose==GPUP_COMPUTE;
   unsigned slot=compute ? CS_SLOT : UNIT;
   unsigned offset = ((g->done + ahead) & 1) * slot;
   if (g->failed || ahead > 1 || g->pending != !!ahead || (ahead && (!source || extend)) ||
       g->span < offset + slot || (!compute && !gpup_has_lpg_shaders(g->hw)) ||
       (unsigned)plan->color>=VIDEO_COLORS || (unsigned)plan->caption>=SUB_COLORS ||
       (!extend && (!plan->width || !plan->height || ((plan->x|plan->y|plan->width|plan->height)&1) ||
       plan->x>src->width || plan->y>src->height || plan->width>src->width-plan->x ||
       plan->height>src->height-plan->y || plan->rotation>VA_ROTATION_270 || plan->mirror>VA_MIRROR_VERTICAL)) ||
       !target || !valid_view(src) || !valid_view(dst))
      return -1;
   if (!source) {
      struct gpup_frame *frame = get_image(g, &ctx->cache, prime, src->layout.size);
      if (!frame) return -1;
      source = frame->addr;
   }
   if (source == target) return -1;
   struct intel_buf layer = {0};
   // Keep the NV12 shader's subpixel offset even for an empty canvas.
   bool blend = overlay->pixels && (!dst->layout.tenbit ||
                                    (overlay->first < overlay->end && overlay->alpha > 0.0f));
   bool dual = plan->color != VIDEO_KEEP;
   bool transform = !extend && (plan->rotation || plan->mirror ||
                               plan->width != src->width || plan->height != src->height);
   unsigned atlas = ctx->recent;
   if (blend) {
      if (!plan->caption) return -1;
      int rc = caption_texture(ctx, overlay, &layer, &atlas, ahead != 0);
      if (rc) return rc;
   }
   if (compute) {
      struct gpup_vpp v={
         .in_pitch=src->layout.pitch, .in_uv=src->layout.uv, .in_10=src->layout.tenbit,
         .out_pitch=dst->layout.pitch, .out_uv=dst->layout.uv, .out_10=dst->layout.tenbit,
         .x=plan->x, .y=plan->y, .width=extend?src->width:plan->width,
         .height=extend?src->height:plan->height, .rotation=plan->rotation, .mirror=plan->mirror,
         .linear=plan->linear, .extend=extend, .conversion=plan->color,
         .caption=blend ? plan->caption : SUB_NONE, .atlas_lo=layer.addr.offset,
         .atlas_hi=layer.addr.offset>>32, .caption_pitch=layer.surface[0].stride,
         .caption_width=layer.width, .caption_height=layer.height,
         .first=overlay->first, .end=overlay->end
      };
      uint8_t *batch=g->mem+offset;
      uintptr_t params=(uintptr_t)batch+SRC;
      _Static_assert(sizeof v==23*4, "OpenCL VPP payload");
      memcpy(batch+SRC,&v,sizeof v);
      const uint32_t args[4]={dst->width,dst->height,params,params>>32};
      unsigned groups=(dst->width*dst->height*5/4+255)/256;
      const struct gpup_family *f=g->hw->family;
      unsigned words=gpup_build_kernel(f->binary,f->verx10,GPUP_CS_VPP,
                                       batch,CS_SLOT,source,target,args,groups);
      if (!words || submit_slot(g,words,GPUP_COMPUTE,offset,ahead)) return -1;
      ctx->submitted++;
      ctx->recent = atlas;
      ctx->sampled = blend;
      return extend ? gpup_finish_planes(g) : 0;
   }
   _Static_assert(SECOND_STATE+PQ_PROGRAM+4096<=UNIT, "render state fits one slot");
   if (dual) layer.handle = 5;
   bool custom = !extend && (dual || transform || blend || src->layout.tenbit != dst->layout.tenbit ||
                              (plan->linear && dst->layout.tenbit));
   unsigned len[2];
   for (unsigned i = 0; i < 2; i++) {
      struct intel_buf in = plane(src, source, dual ? 0 : i, 2), out = plane(dst, target, i, 3);
      struct intel_buf uv = plane(src, source, 1, 4);
      uint8_t *state = g->mem + offset + (i ? SECOND_STATE : FIRST_STATE);
      memset(state, 0, 4096);
      struct intel_bb b = {.handle=1, .devid=g->hw->device, .batch_offset=(uintptr_t)state,
                           .source=in.addr.offset, .dest=out.addr.offset, .mem=state,
                           .scale=!extend, .linear=plan->linear, .vpp=custom,
                           .p010_filter=plan->linear && dst->layout.tenbit && !transform,
                           .uv=dual ? &uv : blend ? &layer : NULL,
                           .caption=dual && blend ? &layer : NULL};
      const uint32_t (*kernel)[4] = gen12p71_render_copy;
      unsigned bytes = sizeof gen12p71_render_copy;
      uint32_t patched[256][4];
      if (custom) {
         const struct vpp_program *prog = &programs[plan->color][src->layout.tenbit][dst->layout.tenbit]
                                                  [blend ? plan->caption : SUB_NONE][transform][i];
         if (!prog->code || prog->size > sizeof patched) return -1;
         kernel = prog->code;
         bytes = prog->size;
         if (transform) {
            memcpy(patched, kernel, bytes);
            set_coordinates(patched, prog->constants, plan, src, dual ? 0 : i);
            if (dual) set_coordinates(patched, prog->constants + 10, plan, src, 1);
            kernel = patched;
         }
      }
      _gen9_render_op(&b, &in, 0, 0, out.width, out.height, &out, 0, 0,
                      NULL, NULL, kernel, bytes);
      len[i] = b.pos;
   }
   if (submit_planes(g, len[0], len[1], offset, ahead)) return -1;
   ctx->recent = atlas;
   ctx->sampled = blend;
   // The padding scratch image is consumed immediately by the encoder.
   return extend ? gpup_finish_planes(g) : 0;
}

int gpup_finish_planes(struct gpu *g) {
   struct render_context *ctx = (struct render_context *)g;
   unsigned slot=g->purpose==GPUP_COMPUTE ? CS_SLOT : UNIT;
   if (complete_slot(g,(g->done & 1)*slot,ctx->submitted>ctx->completions+1)) return -1;
   ctx->completions++;
   return 0;
}

int gpup_extend_planes(struct gpu *g, int prime, const struct video_view *src, uintptr_t target,
                       const struct video_view *dst) {
   // Non-scaled coordinates continue beyond the input. Clamp the sampler
   // to the final row instead of stretching the visible image.
   if (dst->width < src->width || dst->height < src->height ||
       dst->layout.tenbit != src->layout.tenbit) return -1;
   return process_planes(g, true, prime, 0, src, target, dst, &(struct video_plan){0}, &(struct caption){0});
}

int gpup_scale_planes(struct gpu *g, const struct gpup_frame *input, bool resident,
                      const struct video_view *src, uintptr_t target,
                      const struct video_view *dst, const struct video_plan *plan, const struct caption *overlay) {
   // Reuse addresses within one device only. Frames outliving their
   // original mapping use PRIME after a synchronous handoff.
   resident |= local_picture(g,input);
   if (input->size != src->layout.size || (resident && (!input->alloc.v || !input->addr))) return -1;
   return process_planes(g, false, input->prime, resident ? input->addr : 0,
                         src, target, dst, plan, overlay);
}

// Sample the same Tile4 GEM object from both planes. Only the separate
// 3D render target is read by the CPU for verification, never the input.
static unsigned render_base(const struct gpu *g) {
   return gpup_has_lpg_shaders(g->hw) ? DEST : CS_SLOT;
}

int gpup_3d_begin(struct gpu *g, int prime, unsigned size, unsigned pitch,
                               unsigned uv, unsigned width, unsigned height, bool p010) {
   // For P010 each 16-bit component is sampled as two UNORM bytes.
   // No color conversion or interpolation, so all ten bits survive.
   unsigned bytes = p010 ? 2 : 1;
   if (g->failed || g->pending || prime < 0 || !width || !height || width > 3840 || height > 2160 || (width | height) & 1 ||
       pitch != ((width * bytes + 127) & ~127u) || uv != pitch * ((height + 31) & ~31u) ||
       size < uv + pitch * ((height / 2 + 31) & ~31u) || g->span<render_base(g) || size > g->span-render_base(g))
      return -1;
   struct render_context *ctx = (struct render_context *)g;
   struct gpup_frame *frame = get_image(g, &ctx->cache, prime, size);
   if (!frame)
      return -1;

   if (!gpup_has_lpg_shaders(g->hw)) {
      // The two planes share a tile-aligned origin. Preserve row padding
      // and skip the allocation tail, including unmapped guard pages.
      const struct gpup_family *f=g->hw->family;
      const uint32_t args[4]={pitch/4,pitch,0,0};
      unsigned groups=2*(uv/pitch+height/2);
      unsigned words=gpup_build_kernel(f->binary,f->verx10,GPUP_CS_TILE,g->mem,
                                       CS_SLOT,frame->addr,(uintptr_t)gpup_transfer_base(g),args,groups);
      if (!words || submit_hw(g,words)) return -1;
      ctx->submitted++;
      return 0;
   }

   // Two independent state heaps. IGT encodes the heap base into SBA,
   // binding table and vertex addresses. Copy command words only, never
   // image bytes. Stall and flush the render target before the SBA change.
   uint8_t *luma = g->mem + FIRST_STATE, *chroma = g->mem + SECOND_STATE;
   uintptr_t dst = (uintptr_t)g->mem + DEST;
   unsigned y = emit_blit(g, luma, frame->addr, dst, pitch, 8 * bytes, width, height, TILE_INPUT, false);
   unsigned c = emit_blit(g, chroma, frame->addr + uv, dst + uv, pitch, 16 * bytes,
                          width / 2, height / 2, TILE_INPUT, false);
   return submit_planes(g, y, c, 0, 0);
}

const uint8_t *gpup_3d_finish(struct gpu *g) {
   if (complete_hw(g))
      return NULL;
   ((struct render_context *)g)->completions++;
   return gpup_transfer_base(g);
}

const uint8_t *gpup_3d_sample(struct gpu *g, int prime, unsigned size, unsigned pitch,
                               unsigned uv, unsigned width, unsigned height, bool p010) {
   if (gpup_3d_begin(g, prime, size, pitch, uv, width, height, p010))
      return NULL;
   return gpup_3d_finish(g);
}

// Use only the allocation after the batch, states, marker and scratch.
uint8_t *gpup_transfer_base(struct gpu *g) { return g->mem + render_base(g); }
uint64_t gpup_transfer_completed(struct gpu *g) { return g->done; }

// A linear BGRA sample followed by the same BGRA store preserves the bytes.
// Bound each dispatch to a 1024-pixel row and at most 256 rows.
int gpup_transfer(struct gpu *g, uint32_t from, uint32_t to, uint32_t size) {
   if (g->span<render_base(g)) return -1;
   uint32_t capacity = g->span - render_base(g);
   if (g->failed || g->pending || !size || (from | to | size) & 63 ||
       size > capacity || from > capacity - size || to > capacity - size ||
       (from < to + size && to < from + size))
      return -1;
   uintptr_t base = (uintptr_t)gpup_transfer_base(g);
   if (!gpup_has_lpg_shaders(g->hw)) {
      const struct gpup_family *f=g->hw->family;
      const uint32_t args[4]={size/4,0,0,0};
      unsigned words=gpup_build_kernel(f->binary,f->verx10,GPUP_CS_PLANE,g->mem,
                                       CS_SLOT,base+from,base+to,args,(size+4095)/4096);
      return words ? run_hw(g,words) : -1;
   }
   // Both queues use the same device and heap. Each operation completes
   // before this synchronous Vulkan queue can issue its next operation.
   if (!g->blt.v && !create_queue(g, GPUP_COPY, &g->blt, &g->blt_node))
      fprintf(stderr, "native-vk copy node=%u\n",g->blt_node);
   if (g->blt.v)
      return linear_copy(g, base + from, base + to, size);
   while (size) {
      unsigned pitch = size < 4096 ? size : 4096;
      unsigned rows = size / pitch < 256 ? size / pitch : 256;
      unsigned bytes = emit_blit(g, g->mem, base + from, base + to, pitch, 32,
                                 pitch / 4, rows, LINEAR_INPUT, false);
      if (run_hw(g, bytes / 4))
         return -1;
      size -= pitch * rows;
      from += pitch * rows;
      to += pitch * rows;
   }
   return 0;
}

int gpup_3d_sync_file(struct gpu *g) {
   if (!g || !g->pending || g->failed) {
      errno = EINVAL;
      return -1;
   }
   struct d3dkmt_createsyncfile file = {
      .device = g->dev, .monitored_fence = g->fence.sync_object, .fence_value = g->done + 1,
   };
   if (GPUP_CALL(g->fd, CREATESYNCFILE, &file) < 0)
      return -1;
   return (int)file.sync_file_handle;
}

// BGRA8 rectangle with nearest sampling. For solid fills upload a single
// cache line to the context scratch space and stretch it across the target.
int gpup_draw_rect(struct gpu *g, const struct gpup_rect *r) {
   if (!gpup_has_lpg_shaders(g->hw)) return -1;
   uint32_t capacity = g->span - DEST;
   uint32_t sw = r->clear ? 16 : r->src_width, sh = r->clear ? 1 : r->src_height;
   uint32_t dw = r->dst_width, dh = r->dst_height;
   if (g->failed || g->pending || !sw || !sh || !dw || !dh || !r->width || !r->height ||
       sw > 2048 || sh > 2048 || dw > 2048 || dh > 2048 ||
       r->x >= dw || r->y >= dh || r->width > dw-r->x || r->height > dh-r->y ||
       r->src > capacity || r->dst > capacity || (r->dst | r->src) % 64 ||
       ((dw+15)&~15u)*dh*4 > capacity-r->dst || (!r->clear && (((sw+15)&~15u)*sh*4 > capacity-r->src ||
       (r->src < r->dst + ((dw+15)&~15u)*dh*4 && r->dst < r->src + ((sw+15)&~15u)*sh*4))))
      return -1;
   uintptr_t base = (uintptr_t)gpup_transfer_base(g);
   uintptr_t src = r->clear ? (uintptr_t)g->mem + SOURCE : base + r->src;
   if (r->clear)
      for (unsigned i = 0; i < 16; i++) ((uint32_t *)src)[i] = r->color;
   memset(g->mem, 0, 4096);
   struct intel_bb b = {.handle=1, .devid=g->hw->device, .batch_offset=(uintptr_t)g->mem,
                        .source=src, .dest=base + r->dst, .mem=g->mem, .scale=true};
   struct intel_buf in = {.width=sw, .height=sh, .handle=2, .bpp=32, .depth=32, .mocs_index=5,
                          .addr.offset=src, .surface[0].stride=((sw+15)&~15u)*4};
   struct intel_buf out = {.width=dw, .height=dh, .handle=3, .bpp=32, .depth=32, .mocs_index=5,
                           .addr.offset=b.dest, .surface[0].stride=((dw+15)&~15u)*4};
   _gen9_render_op(&b, &in, 0, 0, r->width, r->height, &out, r->x, r->y,
                   NULL, NULL, gen12p71_render_copy, sizeof(gen12p71_render_copy));
   return run_hw(g, b.pos / 4);
}
