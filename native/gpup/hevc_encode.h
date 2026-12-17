// SPDX-License-Identifier: MIT
// HEVC Main / Main 10, one slice, packed VPS/SPS/PPS and slice from the VA client.
#pragma once
static Status hevc_params(struct session *s, VABufferID *ids, int n) {
   struct hevc_request *r = &s->enc.req;
   REQ(s->enc.input && n > 0);
   for (int i=0; i<n; i++) {
      unsigned id=ids[i];
      REQ(id && id<SLOTS && s->b[id].data);
      const struct buffer *b=&s->b[id];
      switch (b->type) {
      case VAEncSequenceParameterBufferType:
         REQ(b->bytes == sizeof r->seq);
         memcpy(&r->seq,b->data,sizeof r->seq);
         break;
      case VAEncPictureParameterBufferType:
         REQ(!s->enc.have_picture && b->bytes == sizeof r->pic);
         memcpy(&r->pic,b->data,sizeof r->pic);
         s->enc.have_picture=true;
         break;
      case VAEncSliceParameterBufferType:
         REQ(!s->enc.have_slice && b->bytes == sizeof r->slice);
         memcpy(&r->slice,b->data,sizeof r->slice);
         s->enc.have_slice=true;
         break;
      case VAEncPackedHeaderParameterBufferType:
         REQ(b->bytes==sizeof r->pending && !r->pending.bit_length);
         memcpy(&r->pending,b->data,sizeof r->pending);
         REQ(r->pending.bit_length && r->pending.bit_length <= 8*sizeof r->prefix);
         break;
      case VAEncPackedHeaderDataBufferType: {
         unsigned len=(r->pending.bit_length+7)/8;
         REQ(len && len<=b->bytes);
         if (r->pending.type == VAEncPackedHeaderSlice) {
            REQ(!r->slice_bits && len <= sizeof r->header);
            r->slice_bits=r->pending.bit_length;
            memcpy(r->header,b->data,len);
         } else {
            REQ((r->pending.type == VAEncPackedHeaderSequence || r->pending.type == VAEncPackedHeaderRawData) &&
                !(r->pending.bit_length%8) &&
                len<=sizeof r->prefix-r->prefix_len);
            memcpy(r->prefix+r->prefix_len,b->data,len);
            r->prefix_len+=len;
         }
         r->pending.bit_length=0;
         break;
      }
      case VAEncMiscParameterBufferType:
         REQ(rate_misc(&s->enc.rate,b));
         break;
      default: return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
      }
   }
   return 0;
}

#include "hevc_crop.h"
#include "hevc_rate.h"
#include "hevc_batch.h"
static Status hevc_result(struct session *s, struct buffer *out);
static Status hevc_end(V c, struct session *s) {
   struct hevc_request *r=&s->enc.req;
   VAEncSequenceParameterBufferHEVC *q=&r->seq;
   VAEncPictureParameterBufferHEVC *p=&r->pic;
   VAEncSliceParameterBufferHEVC *sl=&r->slice;
   REQ(s->enc.input && s->enc.have_picture && s->enc.have_slice &&
       !r->pending.bit_length && r->slice_bits>=48 && !(r->slice_bits%8) && !memcmp(r->header,"\0\0\0\1",4));
   unsigned w=q->pic_width_in_luma_samples, h=q->pic_height_in_luma_samples;
   unsigned qp=(int)p->pic_init_qp+sl->slice_qp_delta;
   bool key=p->pic_fields.bits.idr_pic_flag;
   unsigned depth=s->enc.tenbit?2:0;
   REQ(w>=HEVC_MIN_W && h>=HEVC_MIN_H && !(w%8) && !(h%8) && align_to(w,16)==s->enc.width &&
       align_to(h,16)==align_to(s->enc.height,16) && qp>=10 && qp<=51);
   REQ(q->seq_fields.bits.chroma_format_idc==1 && q->seq_fields.bits.bit_depth_luma_minus8==depth &&
       q->seq_fields.bits.bit_depth_chroma_minus8==depth && !q->log2_min_luma_coding_block_size_minus3 &&
       q->log2_diff_max_min_luma_coding_block_size==3 && !q->seq_fields.bits.sample_adaptive_offset_enabled_flag);
   REQ(!q->seq_fields.bits.scaling_list_enabled_flag && !q->seq_fields.bits.pcm_enabled_flag &&
       !q->log2_min_transform_block_size_minus2 && q->log2_diff_max_min_transform_block_size==3 &&
       q->max_transform_hierarchy_depth_intra<=2 && q->max_transform_hierarchy_depth_inter<=2);
   REQ(p->pic_init_qp<=51 && !p->pic_fields.bits.weighted_pred_flag && !p->pic_fields.bits.weighted_bipred_flag &&
       !p->pic_fields.bits.transform_skip_enabled_flag && !p->pic_fields.bits.cu_qp_delta_enabled_flag &&
       !p->pic_fields.bits.entropy_coding_sync_enabled_flag && !p->pic_fields.bits.transquant_bypass_enabled_flag);
   REQ(!sl->slice_fields.bits.slice_temporal_mvp_enabled_flag && !sl->slice_fields.bits.dependent_slice_segment_flag &&
       !sl->slice_fields.bits.cabac_init_flag && !sl->slice_cb_qp_offset && !sl->slice_cr_qp_offset &&
       !sl->slice_beta_offset_div2 && !sl->slice_tc_offset_div2);
   REQ(!sl->slice_segment_address && sl->num_ctu_in_slice==((w+63)/64)*((h+63)/64) &&
       sl->max_num_merge_cand && sl->max_num_merge_cand<=5 && !p->pic_fields.bits.tiles_enabled_flag);
   REQ(key ? (sl->slice_type==2 && r->prefix_len) :
       (s->enc.count && sl->slice_type==0 && !sl->num_ref_idx_l0_active_minus1 &&
        !sl->num_ref_idx_l1_active_minus1 && sl->ref_pic_list0[0].picture_id==s->enc.previous &&
        sl->ref_pic_list1[0].picture_id==s->enc.previous));
   if (s->enc.rate.active) {
      REQ(s->enc.rate.bps && s->enc.rate.num && s->enc.rate.den);
      if (key) REQ(rate_pps(r));
      qp=rate_target_qp(&s->enc.rate,w,h);
      REQ(qp>=10 && qp<=51 && rate_slice(r,qp));
   }
   bool extend=h==64;
   if (extend && key) REQ(extend_sps(r,w,h,8));
   REQ(p->coded_buf && p->coded_buf<SLOTS);
   struct buffer *out=&s->b[p->coded_buf];
   REQ(out->data && out->type==VAEncCodedBufferType);
   if (!s->enc.hw) {
      const struct drm_state *drm=c->drm_state;
      REQ(drm && drm->fd>=0);
      s->enc.hw=open_encoder(drm->fd,s->enc.width,extend?72:s->enc.height,qp,120,ENC_HEVC,s->enc.tenbit);
      REQ(s->enc.hw);
   }
   struct gpup_encoder *e=s->enc.hw;
   const struct gpup_frame *f=&s->frames[s->enc.input];
   const struct video_view *view=&s->views[s->enc.input];
   const struct video_layout *layout=&view->layout;
   struct video_view larger;
   if (extend) {
      // Decoder surfaces can report their 16-pixel allocation. Clamp
      // only for the extra border pass. Ordinary encodes use the SPS.
      struct video_view visible=*view;
      if (visible.width>w) visible.width=w;
      REQ(w-visible.width<8 && visible.height==h);
      if (!e->pad_hw) {
         e->pad_hw=gpup_scale_open(((const struct drm_state *)c->drm_state)->fd);
         REQ(e->pad_hw);
      }
      if (!e->padded.size)
         REQ(!acquire_frame(e->pad_hw,&e->padded,e->surface,-1));
      larger=(struct video_view){{e->w,80,e->pitch,e->uv*e->pitch,e->surface,s->enc.tenbit},
                                 w,72};
      REQ(!gpup_extend_planes(e->pad_hw,f->prime,&visible,e->padded.addr,&larger));
      f=&e->padded;
      layout=&larger.layout;
   }
   REQ(!e->gpu.failed && f->size==e->surface && layout->pitch==e->pitch && layout->uv==e->uv*e->pitch);
   struct gpup_frame *input=get_image(&e->gpu,&e->cache,f->prime,f->size);
   REQ(input);
   if (key) e->frame=0;
   e->qp=qp;
   *(uint32_t *)(e->gpu.mem+ENC_COUNT)=0;
   unsigned words=hevc_batch(e,input->addr,r);
   REQ(words && !submit_hw(&e->gpu,words));
   unsigned src=s->enc.input;
   // Only overlap independent VPP and VDEnc work on private surfaces.
   bool defer=s->scaled[src] && !s->exported[src] && !s->enc.rate.active && !extend &&
              (src>MAX_SURFACES || s->destinations[src].fd<0);
   if (!defer)
      return hevc_result(s,out);
   pthread_mutex_lock(&s->lock);
   s->enc.pending_input=src;
   s->enc.pending_buffer=p->coded_buf;
   pthread_mutex_unlock(&s->lock);
   return 0;
}

static Status hevc_result(struct session *s, struct buffer *out) {
   struct gpup_encoder *e=s->enc.hw;
   struct hevc_request *r=&s->enc.req;
   VAEncPictureParameterBufferHEVC *p=&r->pic;
   if (complete_hw(&e->gpu)) return VA_STATUS_ERROR_OPERATION_FAILED;
   unsigned n=*(uint32_t *)(e->gpu.mem+ENC_COUNT), qp=e->qp;
   bool key=p->pic_fields.bits.idr_pic_flag;
   uint8_t *bytes=e->gpu.mem+e->gpu.span-ENC_OUTPUT;
   if (n<6 || n>ENC_OUTPUT-UNIT || memcmp(bytes,"\0\0\0\1",4)) {
      fprintf(stderr,"HEVC VDEnc invalid n=%u prefix=%02x%02x%02x%02x\n",n,bytes[0],bytes[1],bytes[2],bytes[3]);
      e->gpu.failed=true;
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   VACodedBufferSegment *segment=(void *)out->data;
   if (n+r->prefix_len>out->bytes-sizeof *segment) {
      e->gpu.failed=true;
      return VA_STATUS_ERROR_NOT_ENOUGH_BUFFER;
   }
   *segment=(VACodedBufferSegment){.size=n+r->prefix_len,.buf=segment+1,.status=qp};
   memcpy(segment->buf,r->prefix,r->prefix_len);
   memcpy((uint8_t *)segment->buf+r->prefix_len,bytes,n);
   rate_finish(&s->enc.rate,qp,key,segment,out->bytes-sizeof *segment);
   e->frame++;
   s->enc.previous=p->decoded_curr_pic.picture_id;
   s->enc.count++;
   s->enc.keys+=key;
   return 0;
}

// Called with the session lock held. There is at most one outstanding
// encode. Keep its input, packet and request intact until the fence passes.
static Status retire_hevc(struct session *s, uint64_t timeout) {
   if (!s->enc.pending_buffer) return 0;
   struct gpu *g=&s->enc.hw->gpu;
   if (timeout < 1500000000ull) {
      uint64_t start=monotonic_us();
      while (__atomic_load_n(g->fence.info.monitored_fence.fence_cpu_virtual_address,
                             __ATOMIC_ACQUIRE) < g->done+1) {
         if ((monotonic_us()-start)*1000 >= timeout) return VA_STATUS_ERROR_TIMEDOUT;
         usleep(20);
      }
   }
   struct buffer *out=&s->b[s->enc.pending_buffer];
   out->error=hevc_result(s,out);
   s->enc.pending_input=s->enc.pending_buffer=0;
   if (out->error) s->enc.previous=VA_INVALID_ID;
   return out->error;
}
