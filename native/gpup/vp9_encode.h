// SPDX-License-Identifier: MIT
// Profile 0, CQP or rate feedback. The driver emits both VP9 headers and keeps one forward reference.
#pragma once
#include "vp9_batch.h"

static Status vp9_enc_params(struct session *s, const VABufferID *ids, int n) {
   REQ(s->enc.input && n>0);
   for (int i=0;i<n;i++) {
      VABufferID id=ids[i];
      REQ(id && id<SLOTS && s->b[id].data);
      const struct buffer *b=&s->b[id];
      switch (b->type) {
      case VAEncSequenceParameterBufferType:
         REQ(b->bytes==sizeof(VAEncSequenceParameterBufferVP9));
         break;
      case VAEncPictureParameterBufferType:
         REQ(!s->enc.have_picture && b->bytes==sizeof s->enc.v9);
         memcpy(&s->enc.v9,b->data,b->bytes);
         s->enc.have_picture=true;
         break;
      case VAEncMiscParameterBufferType:
         REQ(rate_misc(&s->enc.rate,b));
         break;
      default: return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
      }
   }
   return VA_STATUS_SUCCESS;
}

static Status vp9_enc_end(V c, struct session *s) {
   VAEncPictureParameterBufferVP9 *p=&s->enc.v9;
   const __typeof__(p->pic_flags.bits) f=p->pic_flags.bits;
   const __typeof__(p->ref_flags.bits) refs=p->ref_flags.bits;
   bool key=!f.frame_type;
   unsigned w=p->frame_width_src,h=p->frame_height_src;
   unsigned id=s->enc.input;
   const struct video_layout *layout=&s->views[id].layout;
   REQ(w>=256 && w<=1920 && !(w%16) && h>=128 && h<=1088 && !(h%8));
   REQ(w==s->enc.width || align_to(w,64)==s->enc.width);
   REQ(align_to(h,16)==align_to(s->enc.height,16) || align_to(h,64)==s->enc.height);
   REQ(w==p->frame_width_dst && h==p->frame_height_dst && layout->width==w && layout->height==align_to(h,16));
   if (s->enc.rate.active) {
      REQ(s->enc.rate.bps && s->enc.rate.num && s->enc.rate.den);
      p->luma_ac_qindex=rate_target_qp(&s->enc.rate,w,h);
   }
   REQ(!layout->tenbit && f.show_frame && !f.intra_only && !f.segmentation_enabled &&
       !f.lossless_mode && !f.super_frame_flag && !p->skip_frame_flag && p->luma_ac_qindex &&
       !p->luma_dc_qindex_delta && !p->chroma_ac_qindex_delta && !p->chroma_dc_qindex_delta);
   REQ(p->reconstructed_frame && p->reconstructed_frame<=YUV_SLOTS && s->used[p->reconstructed_frame]);
   struct gpup_encoder *e=s->enc.hw;
   unsigned ref=refs.ref_last_idx;
   if (!key) {
      // Reused VA ids alone do not prove that a slot was refreshed by the previous frame.
      REQ((s->enc.vp9_ref_mask & (1u<<ref)) && e && e->frame && p->refresh_frame_flags && !refs.ref_frame_ctrl_l1 &&
          (refs.ref_frame_ctrl_l0 & 1) && s->enc.previous!=VA_INVALID_ID &&
          p->reference_frames[ref]==s->enc.previous);
   }
   if (!e) {
      const struct drm_state *drm=c->drm_state;
      REQ(drm && drm->fd>=0);
      e=s->enc.hw=open_encoder_layout(drm->fd,w,h,24,120,ENC_VP9,false,s);
      REQ(e);
   }
   REQ(e->w==w && e->h==h && layout->size==e->surface && layout->pitch==e->pitch &&
       layout->uv==e->uv*e->pitch);
   int fd=s->enc.external?s->destinations[id].fd:s->frames[id].prime;
   e->linear_input=s->enc.external && !s->destinations[id].tiled;
   const struct gpup_frame *input=encoder_source(e,&s->frames[id],fd,layout->size);
   REQ(input);
   Status dependency=order_encoder_input(s,false);
   if (dependency) return dependency;
   if (key) e->frame=0;
   *(uint32_t *)(e->gpu.mem+ENC_COUNT)=0;
   unsigned words=vp9_batch(e,input->addr,p,ref);
   return !words || submit_hw(&e->gpu,words) ? VA_STATUS_ERROR_OPERATION_FAILED : 0;
}

static Status vp9_result(struct session *s, struct buffer *out) {
   struct gpup_encoder *e=s->enc.hw;
   const VAEncPictureParameterBufferVP9 *p=&s->enc.v9;
   bool key=!p->pic_flags.bits.frame_type;
   uint32_t *count=(void *)(e->gpu.mem+ENC_COUNT);
   uint8_t *bytes=e->gpu.mem+e->gpu.span-ENC_OUTPUT;
   unsigned len=*count;
   if (len<20 || len>ENC_OUTPUT-UNIT || bytes[0]!=(key?0x82:0x86)) {
      e->gpu.failed=true;
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   VACodedBufferSegment *seg=(void *)out->data;
   if (len>out->bytes-sizeof *seg) {
      e->gpu.failed=true;
      return VA_STATUS_ERROR_NOT_ENOUGH_BUFFER;
   }
   *seg=(VACodedBufferSegment){.size=len,.buf=seg+1,.status=p->luma_ac_qindex};
   memcpy(seg->buf,bytes,len);
   rate_finish(&s->enc.rate,p->luma_ac_qindex,key,seg,out->bytes-sizeof *seg);
   e->frame++;
   s->enc.previous=p->reconstructed_frame;
   s->enc.vp9_ref_mask=key?0xff:p->refresh_frame_flags;
   s->enc.count++;
   s->enc.keys+=key;
   return VA_STATUS_SUCCESS;
}
