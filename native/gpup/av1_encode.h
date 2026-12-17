// SPDX-License-Identifier: MIT
// AV1 Main, 64x64 SB, one tile, one or two previous references, packed sequence and frame OBUs.
#pragma once
static Status av1_enc_params(struct session *s, const VABufferID *ids, int n) {
   struct av1_enc_request *r = &s->enc.a1;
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
         if (r->pending.type == VAEncPackedHeaderPicture && (b->data[0] == 0x1a || b->data[0] == 0x32)) {
            REQ(!r->header_len && !(r->pending.bit_length%8) && len <= sizeof r->header);
            r->header_len=len;
            memcpy(r->header,b->data,len);
         } else {
            REQ((r->pending.type == VAEncPackedHeaderSequence || r->pending.type == VAEncPackedHeaderRawData ||
                 (r->pending.type == VAEncPackedHeaderPicture && (b->data[0] == 0x0a ||
                  (len == 2 && b->data[0] == 0x12 && !b->data[1])))) &&
                !(r->pending.bit_length%8) &&
                len<=sizeof r->prefix-r->prefix_len);
            memcpy(r->prefix+r->prefix_len,b->data,len);
            r->prefix_len+=len;
         }
         r->pending.bit_length=0;
         break;
      }
      case VAEncMacroblockMapBufferType: {
         VAEncSegMapBufferAV1 map;
         REQ(!r->seg_map_size && b->bytes == sizeof map);
         memcpy(&map,b->data,sizeof map);
         REQ(map.pSegmentMap && map.segmentMapDataSize);
         r->seg_map_size=map.segmentMapDataSize;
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

#include "av1_batch.h"

// Single tile group with a four-byte leb128 payload size, as advertised in Ext2.
static bool av1_finish_tile(uint8_t *bytes, unsigned n, const struct av1_enc_request *r) {
   unsigned h=r->header_len;
   if (!h || h>sizeof r->header || n<=h+5 || n>ENC_OUTPUT-UNIT ||
       memcmp(bytes,r->header,h) || bytes[h]!=0x22) return false;
   unsigned len=n-h-5;
   for (unsigned i=0;i<4;i++,len>>=7)
      bytes[h+1+i]=(len&127)|(i<3?128:0);
   return true;
}

// Apply the driver Q index to the packed frame header as well as AVP.
// base_q_idx is an eight-bit MSB-first field. Preserve both neighbouring
// fields and reject stale offsets or a zero (lossless) transition.
static bool av1_set_qindex(struct av1_enc_request *r, unsigned q) {
   unsigned bit=r->pic.bit_offset_qindex;
   if (!q || q>255 || !r->pic.base_qindex || r->header_len>sizeof r->header ||
       bit<16 || (uint64_t)bit+8>8*r->header_len) return false;
   uint8_t *p=r->header+bit/8;
   unsigned shift=8-(bit%8), v=(unsigned)p[0]<<8;
   if (shift!=8) v|=p[1];
   if (((v>>shift)&255)!=r->pic.base_qindex) return false;
   v=(v & ~(255u<<shift)) | (q<<shift);
   p[0]=v>>8;
   if (shift!=8) p[1]=v;
   r->pic.base_qindex=q;
   return true;
}

// Combined-OBU clients may submit a temporal delimiter, sequence and frame
// separately, all labelled Picture. Keep the sequence, but recode the
// single-tile frame header for the filters and transforms VDEnc uses.
// The bitstream uses the same reference as the reconstruction surface.
static bool av1_frame_obu(struct av1_enc_request *r) {
   VAEncPictureParameterBufferAV1 *p=&r->pic;
   bool key=p->picture_flags.bits.frame_type==0;
   // A single frame quantizer replaces per-region quality hints in this
   // path. Never discard segment reference, skip, or filter constraints.
   if (p->segments.seg_flags.bits.segmentation_enabled) {
      unsigned cols=p->frame_width_minus_1/16+1, rows=p->frame_height_minus_1/16+1;
      if (p->seg_id_block_size || (r->seg_map_size != cols*rows &&
          r->seg_map_size != align_to(cols,4)*align_to(rows,4)) ||
          !p->segments.seg_flags.bits.segmentation_update_map ||
          p->segments.seg_flags.bits.segmentation_temporal_update ||
          !p->segments.segment_number || p->segments.segment_number>VA_AV1_MAX_SEGMENTS)
         return false;
      for (unsigned i=0;i<p->segments.segment_number;i++)
         if (p->segments.feature_mask[i] & ~1u) return false;
   } else if (r->seg_map_size) return false;
   if (r->header_len<6 || !p->picture_flags.bits.enable_frame_obu || p->picture_flags.bits.frame_type>1 ||
       !p->base_qindex || p->temporal_id || !r->seq.seq_fields.bits.enable_cdef ||
       r->seq.seq_fields.bits.bit_depth_minus8 || p->tile_cols!=1 || p->tile_rows!=1 ||
       p->refresh_frame_flags!=(key?255:1) || (!key && p->primary_ref_frame)) return false;
   if (!key) for (unsigned i=0;i<7;i++) if (p->ref_frame_idx[i]) return false;
   struct rbsp b={0};
   bits(&b,4,key?1:3); // new, shown KEY or INTER
   if (!key) bits(&b,1,0);
   bits(&b,3,0); // CDF update enabled, no screen tools or size override
   bits(&b,8,p->order_hint);
   if (!key) {
      bits(&b,3,0); bits(&b,8,1); // primary LAST, refresh slot zero
      bits(&b,22,0); // long signalling and seven references to zero
   }
   bits(&b,1,0); // identical render size
   if (!key) bits(&b,5,0); // low precision MV, eight-tap, simple motion
   bits(&b,1,0); bits(&b,3,4); // update CDF, one uniform tile
   p->bit_offset_qindex=8*5+b.bits;
   bits(&b,8,p->base_qindex);
   bits(&b,7,0); // separate UV deltas, matrix, segments and delta-Q all zero
   bits(&b,16,0); // luma levels, sharpness, loop filter deltas
   bits(&b,16,0); // one zero-strength CDEF filter
   bits(&b,1,1); // select transform
   bits(&b,key?1:9,0); // single references, full transforms, no global motion
   unsigned n=(b.bits+7)/8;
   r->header_len=n+5;
   memcpy(r->header+5,b.data,n);
   p->picture_flags.value=0;
   p->picture_flags.bits.frame_type=!key;
   p->picture_flags.bits.error_resilient_mode=key;
   p->mode_control_flags.value=0;
   p->mode_control_flags.bits.tx_mode=2;
   p->cdef_bits=p->cdef_damping_minus_3=p->cdef_y_strengths[0]=p->cdef_uv_strengths[0]=0;
   p->filter_level[0]=p->filter_level[1]=p->filter_level_u=p->filter_level_v=0;
   p->loop_filter_flags.value=0;
   p->segments.seg_flags.value=0;
   return true;
}

static Status av1_end(V c, struct session *s) {
   struct av1_enc_request *r=&s->enc.a1;
   const VAEncSequenceParameterBufferAV1 *seq=&r->seq;
   const VAEncPictureParameterBufferAV1 *p=&r->pic;
   bool key=!p->picture_flags.bits.frame_type;
   unsigned w=p->frame_width_minus_1+1, h=p->frame_height_minus_1+1;
   REQ(s->enc.have_slice && !r->pending.bit_length && r->header_len>=3);
   bool combined=r->header[0]==0x32;
   s->enc.combined=combined;
   if (combined) {
      REQ(av1_frame_obu(r));
   } else REQ(!r->seg_map_size && r->header[0]==0x1a);
   REQ(!seq->seq_profile && seq->seq_fields.bits.enable_order_hint && seq->order_hint_bits_minus_1==7);
   VAEncSequenceParameterBufferAV1 expect={0};
   expect.seq_fields.bits.enable_order_hint=1;
   expect.seq_fields.bits.enable_cdef=seq->seq_fields.bits.enable_cdef;
   REQ(!p->cdef_bits && !p->cdef_damping_minus_3 && !p->cdef_y_strengths[0] && !p->cdef_uv_strengths[0]);
   expect.seq_fields.bits.bit_depth_minus8=seq->seq_fields.bits.bit_depth_minus8;
   expect.seq_fields.bits.subsampling_x=seq->seq_fields.bits.subsampling_x;
   expect.seq_fields.bits.subsampling_y=seq->seq_fields.bits.subsampling_y;
   REQ(seq->seq_fields.value==expect.seq_fields.value &&
       (!seq->seq_fields.bits.bit_depth_minus8 || (seq->seq_fields.bits.bit_depth_minus8==2 && s->enc.tenbit)));
   const struct video_layout *layout=&s->views[s->enc.input].layout;
   REQ(w>=128 && w<=3840 && !(w%2) && h>=128 && h<=2160 && !(h%2) &&
       align_to(w,64)==align_to(s->enc.width,64) && align_to(h,64)==align_to(s->enc.height,64));
   REQ(layout->width==align_to(w,16) && layout->height==align_to(h,16));
   REQ(p->tile_cols==1 && p->tile_rows==1 && !p->num_tile_groups_minus1 && !r->slice.tg_start &&
       !r->slice.tg_end && !p->tile_group_obu_hdr_info.bits.obu_extension_flag &&
       p->tile_group_obu_hdr_info.bits.obu_has_size_field);
   VAEncPictureParameterBufferAV1 frame={0};
   frame.picture_flags.bits.frame_type=!key;
   frame.picture_flags.bits.error_resilient_mode=key;
   frame.mode_control_flags.bits.tx_mode=2;
   REQ(p->picture_flags.value==frame.picture_flags.value && p->mode_control_flags.value==frame.mode_control_flags.value);
   REQ(!p->segments.seg_flags.value && !p->qmatrix_flags.value && !p->interpolation_filter &&
       !p->filter_level[0] && !p->filter_level[1] && !p->filter_level_u && !p->filter_level_v &&
       !p->loop_filter_flags.value && p->base_qindex && !p->y_dc_delta_q && !p->u_dc_delta_q &&
       !p->u_ac_delta_q && !p->v_dc_delta_q && !p->v_ac_delta_q);
   struct gpup_encoder *e=s->enc.hw;
   if (key) {
      REQ(p->primary_ref_frame==7 && p->refresh_frame_flags==255 && !p->order_hint && r->prefix_len);
   } else {
      unsigned prev=p->ref_frame_idx[0];
      REQ(e && e->frame && prev==(combined?0:((e->frame-1)&1)) && p->primary_ref_frame==prev &&
          p->refresh_frame_flags==(combined?1u:(1u<<(!prev))) && p->order_hint==(uint8_t)e->frame &&
          s->enc.previous!=VA_INVALID_ID && p->reference_frames[prev]==s->enc.previous);
      bool golden=p->ref_frame_ctrl_l0.fields.search_idx1==4;
      REQ(!p->ref_frame_ctrl_l1.value && p->ref_frame_ctrl_l0.value==(golden?0x21u:1u));
      if (golden) REQ(e->frame>=2 && r->older!=VA_INVALID_ID &&
                      p->reference_frames[!prev]==r->older && r->older!=s->enc.previous);
      for (unsigned i=1;i<7;i++) REQ(p->ref_frame_idx[i]==((golden && i==3)?!prev:prev));
   }
   if (s->enc.rate.active) {
      unsigned q=rate_target_qp(&s->enc.rate,w,h);
      if (!av1_set_qindex(r,q)) {
         fprintf(stderr,"AV1 invalid qindex offset=%u bits=%u q=%u target=%u\n",
                 p->bit_offset_qindex,r->header_len*8,p->base_qindex,q);
         return VA_STATUS_ERROR_INVALID_PARAMETER;
      }
   }
   if (!e) {
      const struct drm_state *drm=c->drm_state;
      REQ(drm && drm->fd>=0);
      // HEVC and AV1 use the same 64x64 downsample and motion vector pools.
      e=s->enc.hw=open_encoder_layout(drm->fd,align_to(w,16),h,24,120,ENC_AV1,s->enc.tenbit,s);
      REQ(e);
   }
   const struct gpup_frame *f=&s->frames[s->enc.input];
   REQ(!e->gpu.failed && e->w==align_to(w,16) && e->h==h && layout->size==e->surface &&
       layout->pitch==e->pitch && layout->uv==e->uv*e->pitch);
   int fd = s->enc.external ? s->destinations[s->enc.input].fd : f->prime;
   e->linear_input = s->enc.external && !s->destinations[s->enc.input].tiled;
   const struct gpup_frame *input=encoder_source(e,f,fd,layout->size);
   REQ(input);
   Status dependency=order_encoder_input(s,false);
   if (dependency) return dependency;
   if (key) e->frame=0;
   // Dword 2 of the AVP tile record is its byte count, including inserted headers.
   *((uint32_t *)(e->gpu.mem+8*UNIT)+2)=0;
   unsigned words=av1_batch(e,input->addr,r,s->enc.tenbit);
   return !words || submit_hw(&e->gpu,words) ? VA_STATUS_ERROR_OPERATION_FAILED : 0;
}

static Status av1_result(struct session *s, struct buffer *out) {
   struct av1_enc_request *r=&s->enc.a1;
   const VAEncPictureParameterBufferAV1 *p=&r->pic;
   bool key=!p->picture_flags.bits.frame_type;
   bool combined=s->enc.combined;
   struct gpup_encoder *e=s->enc.hw;
   uint32_t *count=(uint32_t *)(e->gpu.mem+8*UNIT)+2;
   uint8_t *bytes=e->gpu.mem+e->gpu.span-ENC_OUTPUT;
   unsigned n=*count;
   if (!av1_finish_tile(bytes,n,r)) {
      fprintf(stderr,"AV1 VDEnc invalid n=%u header=%u\n",n,r->header_len);
      e->gpu.failed=true;
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   if (combined) {
      // OBU_FRAME contains the aligned header followed by raw tile data.
      memmove(bytes+r->header_len,bytes+r->header_len+5,n-r->header_len-5);
      n-=5;
      unsigned len=n-5;
      for (unsigned i=1;i<=4;i++,len>>=7) bytes[i]=(len&127)|(i==4?0:128);
   }
   VACodedBufferSegment *segment=(void *)out->data;
   if (n+r->prefix_len>out->bytes-sizeof *segment) {
      e->gpu.failed=true;
      return VA_STATUS_ERROR_NOT_ENOUGH_BUFFER;
   }
   *segment=(VACodedBufferSegment){.size=n+r->prefix_len,.buf=segment+1,.status=p->base_qindex};
   memcpy(segment->buf,r->prefix,r->prefix_len);
   memcpy((uint8_t *)segment->buf+r->prefix_len,bytes,n);
   rate_finish(&s->enc.rate, p->base_qindex, key, segment, out->bytes - sizeof *segment);
   e->frame++;
   s->enc.a1.older=key?VA_INVALID_ID:s->enc.previous;
   s->enc.previous=p->reconstructed_frame;
   s->enc.count++;
   s->enc.keys+=key;
   return 0;
}
