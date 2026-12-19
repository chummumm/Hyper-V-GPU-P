// SPDX-License-Identifier: MIT
#pragma once
#include "encode.h"
enum { ENC_COUNT = UNIT, ENC_STATUS = 16 * UNIT, ENC_SOURCE = ENC_STATUS + 3 * 64 * UNIT, ENC_OUTPUT = 16 * 1024 * 1024 };
struct gpup_encoder {
   const struct gpup_packets *packets;
   struct gpu gpu;
   unsigned w, h, pitch, uv, surface, ds_w, ds_h, ds_pitch, ds_size, mv_size;
   unsigned ds8_pitch, ds8_size;
   unsigned qp, gop, frame, idr, crop_right;
   bool bt709, linear_input;
   unsigned resident_inputs;
   unsigned batch_offset, scratch_offset, source_size, ahead;
   unsigned fps_num, fps_den;
   const struct avc_request *avc;
   struct import_cache cache;
   struct gpu *pad_hw;
   struct gpup_frame padded;
};
struct rbsp { unsigned bits; uint8_t data[128]; };

static void bits(struct rbsp *p, unsigned n, uint32_t value) {
   assert(n <= 32 && p->bits + n <= 8 * sizeof p->data);
   while (n--) {
      unsigned i = p->bits++;
      p->data[i/8] |= ((value >> n) & 1u) << (7 - i%8);
   }
}
static void ue(struct rbsp *p, unsigned v) {
   unsigned n = 31 - __builtin_clz(v + 1);
   bits(p, 2*n+1, v+1);
}
static void se(struct rbsp *p, int v) { ue(p, v > 0 ? 2*v-1 : -2*v); }

static unsigned nal(uint8_t *dst, uint8_t type, struct rbsp *p) {
   bits(p, 1, 1);
   bits(p, (8-p->bits%8)%8, 0);
   memcpy(dst, "\0\0\0\1", 4);
   dst[4] = type;
   unsigned n = 5;
   for (unsigned i=0; i<p->bits/8; i++) {
      if (!dst[n-1] && !dst[n-2] && p->data[i] <= 3) dst[n++] = 3;
      dst[n++] = p->data[i];
   }
   return n;
}
static unsigned headers(const struct gpup_encoder *e, uint8_t *out) {
   struct rbsp s = {0}, p = {0};
   bits(&s, 8, 100); bits(&s, 8, 0); bits(&s, 8, 51);
   ue(&s,0); ue(&s,1); ue(&s,0); ue(&s,0); bits(&s,2,0);
   ue(&s,4); ue(&s,0); ue(&s,4); ue(&s,1); bits(&s,1,0);
   ue(&s,(e->w-1)/16); ue(&s,(e->h-1)/16);
   bits(&s,2,3);
   // Progressive 4:2:0 crop units are two luma samples on each axis.
   unsigned crop_bottom = (align_to(e->h, 16) - e->h) / 2;
   bits(&s,1,!!(e->crop_right || crop_bottom));
   if (e->crop_right || crop_bottom) {
      ue(&s,0); ue(&s,e->crop_right); ue(&s,0); ue(&s,crop_bottom);
   }
   // A raw AVC stream has no container time base. Preserve fractional
   // frame rates too. For progressive pictures a frame spans two ticks.
   bool timing = e->fps_num && e->fps_den;
   bits(&s,1,e->bt709 || timing);
   if (e->bt709 || timing) {
      bits(&s,2,0); // no aspect ratio or overscan
      bits(&s,1,e->bt709);
      if (e->bt709) {
         bits(&s,3,5); // unspecified format
         bits(&s,1,0); bits(&s,1,1); // limited range, colour description
         bits(&s,8,1); bits(&s,8,1); bits(&s,8,1);
      }
      bits(&s,1,0); // chroma_loc_info_present_flag
      bits(&s,1,timing);
      if (timing) {
         bits(&s,32,e->fps_den);
         bits(&s,32,2*e->fps_num);
         bits(&s,1,1);
      }
      bits(&s,4,0); // no HRD, picture structure or bitstream restriction
   }
   unsigned n = nal(out,0x67,&s);
   ue(&p,0); ue(&p,0); bits(&p,2,2);
   ue(&p,0); ue(&p,0); ue(&p,0); bits(&p,3,0);
   se(&p,0); se(&p,0); se(&p,0);
   bits(&p,3,4); bits(&p,2,2); se(&p,0);
   return n + nal(out+n,0x68,&p);
}

static struct rbsp slice_bits(const struct gpup_encoder *e, unsigned index) {
   struct rbsp slice={0};
   bits(&slice,24,1);
   bits(&slice,8,index ? 0x41 : 0x65);
   ue(&slice,0); ue(&slice,index ? 0 : 2); ue(&slice,0);
   // VA clients can supply their own SPS/PPS. Their muxer sees the very
   // same bytes before encoding begins. Match the signalled slice syntax.
   const struct avc_request *a=e->avc;
   bits(&slice,a ? a->frame_bits : 8,index);
   if (!index) ue(&slice,(e->frame/e->gop + e->idr)&1);
   if (!a || a->poc_bits) bits(&slice,a ? a->poc_bits : 8,index*2);
   if (index) {
      bits(&slice,3,0); // one L0, default ordering, sliding window
      ue(&slice,0);
   } else bits(&slice,2,0);
   se(&slice,(int)e->qp-(a ? (int)a->base_qp : 26));
   if (!a || a->deblock) {
      ue(&slice,0); se(&slice,0); se(&slice,0);
   }
   return slice;
}

// Only the CPU upload API needs a source plane. VA binds a PRIME
// input directly. Spend that space on the second packet instead.
// All GPU-only scratch and reconstruction surfaces are ordered by the
// same engine context, even across IDR and command-slot wraparound.
enum { ENC_SLOT = 2*UNIT };
static uint8_t *enc_batch_mem(struct gpup_encoder *e) {
   return e->gpu.mem+e->batch_offset;
}
static uint8_t *enc_packet(struct gpup_encoder *e, unsigned slot) {
   return e->gpu.mem+e->gpu.span-(1+slot)*ENC_OUTPUT;
}
static struct bounds enc_bounds(struct gpup_encoder *e, uintptr_t input) {
   return (struct bounds){(uintptr_t)enc_batch_mem(e),e->gpu.span-e->batch_offset,NULL,input};
}
enum enc_codec { ENC_AVC, ENC_HEVC, ENC_AV1, ENC_VP9 };
