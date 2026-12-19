// SPDX-License-Identifier: MIT
// H.266 Main 10 decode on Xe2, Xe3 and Xe3P media IP with VVCP.
// Intel media-driver 26.3.5 supplies the layouts missing from Mesa's
// video XML. See VVC-NOTICES.txt and tests/gpup/check-vvcp.py.
#pragma once
#include "vvc_layout.h"

static inline uint32_t vvc_field(uint32_t value, unsigned start, unsigned size) {
   return (value & ((1u<<size)-1)) << start;
}
static inline uint32_t vvc_pair(uint32_t lo, uint32_t hi) {
   return (lo & 65535) | hi<<16;
}
#include "vvc_picture.h"
#include "vvc_aps.h"

static bool vvc_parameters(struct session *s, struct vvc_frame *f) {
   struct vvc_request *r=&s->vvc.request;
   const struct buffer *pic=&s->b[s->par];
   if (!pic->data || pic->type!=VAPictureParameterBufferType ||
       pic->bytes!=sizeof(VAPictureParameterBufferVVC) || !s->ns ||
       s->ns!=s->nd || s->ns>VVC_SLICES || !s->target || s->target>MAX_SURFACES ||
       !s->frames[s->target].addr || !s->frames[s->target].alloc.v) return false;
   const VAPictureParameterBufferVVC *p=(const void *)pic->data;
   f->pic=p;
   f->ns=s->ns;
   f->intra=p->PicMiscFlags.fields.IntraPicFlag;
   f->aps=&s->vvc.sets[s->vvc.active^1];
   *f->aps=s->vvc.sets[s->vvc.active];
   f->cur=(struct vvc_reference){
      .w=p->pps_pic_width_in_luma_samples,.h=p->pps_pic_height_in_luma_samples,
      .left=p->pps_scaling_win_left_offset,.right=p->pps_scaling_win_right_offset,
      .top=p->pps_scaling_win_top_offset,.bottom=p->pps_scaling_win_bottom_offset,
      .poc=p->CurrPic.pic_order_cnt,.subpics=p->sps_num_subpics_minus1+1,
      .horizontal=p->sps_flags.bits.sps_chroma_horizontal_collocated_flag,
      .vertical=p->sps_flags.bits.sps_chroma_vertical_collocated_flag,
   };
   if (p->CurrPic.picture_id!=s->target || (p->CurrPic.flags & VA_PICTURE_VVC_INVALID) ||
       f->cur.w<16 || f->cur.h<16 || (f->cur.w|f->cur.h)&7 ||
       f->cur.w>s->width || f->cur.h>s->height || p->sps_log2_ctu_size_minus5>2 ||
       p->sps_chroma_format_idc!=1 || p->sps_bitdepth_minus8!=(s->tenbit?2:0) ||
       p->sps_log2_min_luma_coding_block_size_minus2>4 ||
       p->sps_six_minus_max_num_merge_cand>5 ||
       p->sps_max_num_merge_cand_minus_max_num_gpm_cand>6-p->sps_six_minus_max_num_merge_cand ||
       p->NumVerVirtualBoundaries>3 || p->NumHorVirtualBoundaries>3 ||
       p->pps_chroma_qp_offset_list_len_minus1>=6 ||
       p->sps_num_subpics_minus1>=VVC_SLICES) return false;

   for (unsigned i=0; i<r->count; ++i)
      if (!vvc_auxiliary(f,&s->b[r->param[i]])) return false;
   unsigned bytes=0;
   for (unsigned i=0; i<f->ns; ++i) {
      const struct buffer *b=&s->b[r->slice[i]], *data=&s->b[r->data[i]];
      if (!b->data || b->type!=VASliceParameterBufferType ||
          b->bytes!=sizeof(VASliceParameterBufferVVC) ||
          !data->data || data->type!=VASliceDataBufferType) return false;
      const VASliceParameterBufferVVC *sl=(const void *)b->data;
      if (sl->sh_slice_type>2 || (f->intra && sl->sh_slice_type!=2) ||
          sl->NumRefIdxActive[0]>15 || sl->NumRefIdxActive[1]>15 ||
          sl->sh_num_alf_aps_ids_luma>7 || sl->slice_data_flag!=VA_SLICE_DATA_FLAG_ALL ||
          sl->slice_data_offset>data->bytes || sl->slice_data_size>data->bytes-sl->slice_data_offset ||
          sl->slice_data_byte_offset>=sl->slice_data_size ||
          sl->slice_data_size>VVC_STREAM_SIZE-4096-bytes) return false;
      f->slice[i]=sl;
      f->offset[i]=bytes+sl->slice_data_byte_offset;
      f->length[i]=sl->slice_data_size-sl->slice_data_byte_offset;
      memcpy(s->gpu.mem+VVC_INPUT+bytes,data->data+sl->slice_data_offset,sl->slice_data_size);
      bytes+=sl->slice_data_size;
      for (unsigned list=0; list<2u-sl->sh_slice_type; ++list) {
         if (!sl->NumRefIdxActive[list]) return false;
         for (unsigned j=0; j<sl->NumRefIdxActive[list]; ++j) {
            unsigned idx=sl->RefPicList[list][j];
            if (idx>=15) return false;
            const VAPictureVVC *ref=&p->ReferenceFrames[idx];
            unsigned id=ref->picture_id;
            if ((ref->flags & VA_PICTURE_VVC_INVALID) || !id || id>MAX_SURFACES ||
                id==s->target || !s->used[id]) return false;
            // For random access, FFmpeg explicitly marks a DPB slot with no
            // decoded surface. VVCP synthesizes this reference (REF_IDX bit
            // 15). Program the current surface and temporal MV addresses as
            // Intel's VvcReferenceFrames::UpdateUnavailableRefFrames does.
            if (ref->flags & VA_PICTURE_VVC_UNAVAILABLE_REFERENCE) continue;
            if (!decode_reference(s,id) || !s->frames[id].addr ||
                !s->vvc.refs[id].w || s->vvc.refs[id].poc!=ref->pic_order_cnt) return false;
            f->ref[idx]=id;
            if (!f->fallback) f->fallback=id;
         }
      }
   }
   memset(s->gpu.mem+VVC_INPUT+bytes,0,4096);
   if (!f->fallback) f->fallback=s->target;
   return vvc_layout(f);
}

static bool vvc_rpr(const struct vvc_reference *a, const struct vvc_reference *b) {
   return a->w!=b->w || a->h!=b->h || a->left!=b->left || a->right!=b->right ||
          a->top!=b->top || a->bottom!=b->bottom || a->subpics!=b->subpics;
}

static bool vvc_scale(int pixels, int32_t a, int32_t b, int *out) {
   if (a< -524288 || a>=524288 || b< -524288 || b>=524288) return false;
   *out=pixels-2*(a+b);
   return *out>0 && *out<=65535;
}

static bool vvc_dpb(uint32_t *dw, const struct session *s, const struct vvc_frame *f) {
   const struct vvc_reference *c=&f->cur;
   int w,h;
   if (!vvc_scale(c->w,c->left,c->right,&w) || !vvc_scale(c->h,c->top,c->bottom,&h)) return false;
   for (unsigned i=0; i<15; ++i, dw+=6) {
      const struct vvc_reference *a=f->ref[i] ? &s->vvc.refs[f->ref[i]] : c;
      int rw,rh;
      if (!vvc_scale(a->w,a->left,a->right,&rw) || !vvc_scale(a->h,a->top,a->bottom,&rh) ||
          (vvc_rpr(a,c) && (a->horizontal!=c->horizontal || a->vertical!=c->vertical)) ||
          rw*8<w || rh*8<h || rw>2*w || rh>2*h) return false;
      dw[0]=vvc_field(a->left,0,20);
      dw[1]=vvc_field(a->right,0,20);
      dw[2]=vvc_field(a->top,0,20);
      dw[3]=vvc_field(a->bottom,0,20);
      dw[4]=vvc_pair(((rw<<14)+w/2)/w,((rh<<14)+h/2)/h);
      dw[5]=vvc_pair(a->w,a->h);
   }
   return true;
}

// The resident queue heap and bound picture allocations are the only
// sources of GPU addresses. No VA parameter contains an address.
static void vvc_address(uint32_t *dw, uintptr_t a, bool tiled) {
   dw[0]=(uint32_t)a;
   dw[1]=a>>32;
   dw[2]=MEDIA_MOCS | (tiled ? 3u<<13 : 0);
}
static bool vvc_addresses(uint32_t *dw, struct session *s, const struct vvc_frame *f) {
   uintptr_t mv=(uintptr_t)s->gpu.mem+VVC_POOL;
   uintptr_t aux=mv+MAX_SURFACES*s->stride;
   for (unsigned i=0; i<16; ++i) {
      unsigned id=s->target;
      if (i && !(f->pic->ReferenceFrames[i-1].flags & VA_PICTURE_VVC_UNAVAILABLE_REFERENCE))
         id=f->ref[i-1] ? f->ref[i-1] : f->fallback;
      if ((s->frames[id].addr & (UNIT-1)) || s->frames[id].size<s->surface) return false;
      vvc_address(dw+3*i,surf_addr(s,id),true);
      vvc_address(dw+3*(i?i+15:31),mv+(id-1)*s->stride,false);
   }
   for (unsigned i=0; i<3; ++i) vvc_address(dw+3*(32+i),aux+i*UNIT,false);
   for (unsigned i=0; i<26; ++i) vvc_address(dw+3*(35+i),aux+(3+2*i)*UNIT,false);
   return vvc_tables((uint8_t *)aux,f);
}

#include "vvc_slice.h"

static unsigned vvc_batch(struct session *s, const struct vvc_frame *f) {
   uint32_t *storage=(void *)s->gpu.mem, *dw=storage;
   struct bounds bounds={(uintptr_t)s->gpu.mem,s->gpu.span,s->frames,0};
   memset(storage,0,VVC_WORDS*4);
   for (unsigned i=0; i<2; ++i)
      EMIT(MI_FORCE_WAKEUP, wake, wake.HEVCPowerWellControl=true; wake.MaskBits=768);
   EMIT(MI_FLUSH_DW, flush, flush.VideoPipelineCacheInvalidate=1);
   dw[0]=0x73ca0001; // VVCP_VD_CONTROL_STATE
   dw[1]=1;
   dw+=3;
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   dw[0]=0x73c00004; // VVCP_PIPE_MODE_SELECT
   dw[1]=3u<<5;
   dw+=6;
   EMIT(MFX_WAIT, wait, wait.MFXSyncControlFlag=1);
   for (unsigned i=0; i<(f->intra?1u:16u); ++i, dw+=5) {
      dw[0]=0x73c10003; // VVCP_SURFACE_STATE
      dw[1]=(s->pitch-1) | (i?16+i:0)<<27;
      dw[2]=s->uv | (s->tenbit?13u:4u)<<27;
   }
   dw[0]=0x73c200b6; // VVCP_PIPE_BUF_ADDR_STATE
   if (!vvc_addresses(dw+1,s,f)) return 0;
   dw+=184;
   dw[0]=0x73c30002; // VVCP_IND_OBJ_BASE_ADDR_STATE
   vvc_address(dw+1,(uintptr_t)s->gpu.mem+VVC_INPUT,false);
   dw+=4;
   dw[0]=0x73c40059; // VVCP_DPB_STATE
   if (!vvc_dpb(dw+1,s,f)) return 0;
   dw+=91;
   dw[0]=0x73d0001f; // VVCP_PIC_STATE
   vvc_picture(dw,f);
   dw+=33;
   for (unsigned i=0; i<f->ns; ++i) {
      unsigned n=vvc_emit_slice(dw,VVC_WORDS-5-(dw-storage),s,f,i);
      if (!n) return 0;
      dw+=n;
   }
   dw[0]=0x73ca0001; // VVCP_VD_CONTROL_STATE
   dw[2]=1u<<2; // implicit flush
   dw+=3;
   struct GENX(VD_PIPELINE_FLUSH) flush={GENX(VD_PIPELINE_FLUSH_header)};
   flush.VDCommandMessageParserDone=true;
   GENX(VD_PIPELINE_FLUSH_pack)(&bounds,dw,&flush);
   dw[1]|=1u<<8 | 1u<<23; // VVCP done and command flush
   return dw+2-storage;
}

static unsigned vvc_decode(struct session *s, unsigned *type) {
   unsigned stride;
   if (!gpup_vvc_decode(s->hw) || !s->gpu.mem || !s->gpu.extended_decode || s->dec.depth!=1 || s->dec.offset ||
       s->width>3840 || s->height>2176 ||
       s->gpu.span<vvc_memory(s->width,s->height,&stride) || stride!=s->stride ||
       s->pitch!=align_to(s->width*(s->tenbit?2:1),128) || s->uv!=align_to(s->height,32))
      return 0;
   struct vvc_frame *f=calloc(1,sizeof *f);
   if (!f) return 0;
   unsigned words=vvc_parameters(s,f) ? vvc_batch(s,f) : 0;
   if (words) {
      unsigned t=f->slice[0]->sh_slice_type;
      *type=t==2 ? 2 : 1-t;
      s->vvc.pending=f->cur;
   }
   free(f);
   return words;
}
