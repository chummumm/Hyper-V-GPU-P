// SPDX-License-Identifier: MIT
// VVCP long-format slice packets. See VVC-NOTICES.txt.
#pragma once
static bool vvc_list(uint32_t *dw, const struct session *s, const struct vvc_frame *f,
                     const VASliceParameterBufferVVC *sl, unsigned list, unsigned sym) {
   dw[0]=0x73d2000f; // VVCP_REF_IDX_STATE
   dw[1]=list | sym<<8;
   for (unsigned i=0; i<sl->NumRefIdxActive[list]; ++i) {
      unsigned slot=sl->RefPicList[list][i];
      const VAPictureVVC *r=&f->pic->ReferenceFrames[slot];
      bool st=!(r->flags & VA_PICTURE_VVC_LONG_TERM_REFERENCE);
      bool missing=r->flags & VA_PICTURE_VVC_UNAVAILABLE_REFERENCE;
      bool resized=!missing && vvc_rpr(&f->cur,&s->vvc.refs[f->ref[slot]]);
      int64_t delta=(int64_t)f->cur.poc-r->pic_order_cnt;
      if (delta<INT16_MIN || delta>INT16_MAX) return false;
      dw[i+2]=vvc_pair(slot | st<<4 | resized<<5 | missing<<15,delta);
   }
   return true;
}

static bool vvc_weights(uint32_t *dw, const VAWeightedPredInfo *w, unsigned list) {
   unsigned luma=w->luma_log2_weight_denom;
   int chroma=(int)luma+w->delta_chroma_log2_weight_denom;
   if (luma>7 || chroma<0 || chroma>7 || w->num_l0_weights>15 || w->num_l1_weights>15)
      return false;
   dw[0]=0x73d3002e; // VVCP_WEIGHTOFFSET_STATE
   dw[1]=list | luma<<8 | (unsigned)chroma<<12;
   for (unsigned i=0; i<15; ++i) {
      unsigned y=list ? w->luma_weight_l1_flag[i] : w->luma_weight_l0_flag[i];
      unsigned uv=list ? w->chroma_weight_l1_flag[i] : w->chroma_weight_l0_flag[i];
      if (y>1 || uv>1) return false;
      dw[2]|=y<<i | uv<<(16+i);
      dw[3+i]=vvc_pair(list?w->delta_luma_weight_l1[i]:w->delta_luma_weight_l0[i],
                       list?w->luma_offset_l1[i]:w->luma_offset_l0[i]);
      for (unsigned c=0; c<2; ++c)
         dw[18+15*c+i]=vvc_pair(list?w->delta_chroma_weight_l1[i][c]:w->delta_chroma_weight_l0[i][c],
                                 list?w->delta_chroma_offset_l1[i][c]:w->delta_chroma_offset_l0[i][c]);
   }
   return true;
}

// Closest short-term reference on either side of the current POC.
// First try L0 before and L1 after, then the opposite ordering.
static bool vvc_symmetric(const struct vvc_frame *f, const VASliceParameterBufferVVC *sl,
                          unsigned sym[2]) {
   unsigned pick[2][2]={{15,15},{15,15}};
   int64_t dist[2][2]={{INT64_MAX,INT64_MAX},{INT64_MAX,INT64_MAX}};
   bool low_delay=sl->sh_slice_type!=2;
   for (unsigned list=0; list<2u-sl->sh_slice_type; ++list)
      for (unsigned j=0; j<sl->NumRefIdxActive[list]; ++j) {
         const VAPictureVVC *r=&f->pic->ReferenceFrames[sl->RefPicList[list][j]];
         int64_t d=(int64_t)r->pic_order_cnt-f->cur.poc;
         if (d>0) low_delay=false;
         if (!d || (r->flags & VA_PICTURE_VVC_LONG_TERM_REFERENCE)) continue;
         unsigned after=d>0;
         if (!after) d=-d;
         if (d<dist[list][after]) {
            dist[list][after]=d;
            pick[list][after]=j;
         }
      }
   if (!low_delay && sl->sh_slice_type==0 && f->pic->sps_flags.bits.sps_smvd_enabled_flag &&
       !f->pic->ph_flags.bits.ph_mvd_l1_zero_flag)
      for (unsigned order=0; order<2; ++order)
         if (pick[0][order]!=15 && pick[1][!order]!=15) {
            sym[0]=pick[0][order];
            sym[1]=pick[1][!order];
            break;
         }
   return low_delay;
}

static bool vvc_alf_id(const struct vvc_aps *aps, unsigned id, unsigned bit) {
   return id<8 && (aps->alf_mask & (1u<<id)) && (aps->alf[id].alf_flags.value & (1u<<bit));
}

static bool vvc_slice_state(uint32_t *dw, const struct vvc_frame *f, unsigned i, bool low_delay) {
   const VASliceParameterBufferVVC *sl=f->slice[i];
   const struct vvc_partition *q=&f->part[i];
   const VASubPicVVC *sp=f->sub+q->region.subpic;
   const struct vvc_aps *a=f->aps;
   __typeof__(((VASliceParameterBufferVVC *)0)->sh_flags) header=sl->sh_flags;
   if (!f->pic->sps_flags.bits.sps_alf_enabled_flag) header.value &= ~31u;
   else if (f->pic->pps_flags.bits.pps_alf_info_in_ph_flag) {
      const __typeof__(f->pic->ph_flags.bits) ph=f->pic->ph_flags.bits;
      header.bits.sh_alf_enabled_flag=ph.ph_alf_enabled_flag;
      header.bits.sh_alf_cb_enabled_flag=ph.ph_alf_cb_enabled_flag;
      header.bits.sh_alf_cr_enabled_flag=ph.ph_alf_cr_enabled_flag;
      header.bits.sh_alf_cc_cb_enabled_flag=ph.ph_alf_cc_cb_enabled_flag;
      header.bits.sh_alf_cc_cr_enabled_flag=ph.ph_alf_cc_cr_enabled_flag;
   }
   const __typeof__(header.bits) flags=header.bits;
   dw[0]=0x73d4002e; // VVCP_SLICE_STATE
   dw[1]=(header.value & 65535) | (unsigned)low_delay<<16 | q->edges<<22 |
         (unsigned)(i+1==f->ns)<<31;
   if (!q->raster) {
      dw[1]|=vvc_field(sp->subpic_flags.value,29,2);
      if (q->split) dw[1]|=1u<<26 | (q->region.bottom==f->y[q->ty+1])<<27 |
                                      (q->region.y==f->y[q->ty])<<28;
   }
   dw[3]=(q->raster ? q->tiles-1 : 0) | (unsigned)sl->sh_slice_type<<16 |
         (unsigned)sl->sh_num_alf_aps_ids_luma<<20;
   if (flags.sh_alf_enabled_flag) {
      // A slice using only the fixed ALF bank needs no luma APS IDs.
      for (unsigned j=0; j<sl->sh_num_alf_aps_ids_luma; ++j) {
         unsigned id=sl->sh_alf_aps_id_luma[j];
         if (!vvc_alf_id(a,id,0)) return false;
         dw[4]|=id<<(4*j);
      }
   }
   if (flags.sh_alf_cb_enabled_flag || flags.sh_alf_cr_enabled_flag) {
      unsigned id=sl->sh_alf_aps_id_chroma;
      if (!vvc_alf_id(a,id,1)) return false;
      dw[3]|=(unsigned)a->alf[id].alf_chroma_num_alt_filters_minus1<<24;
      dw[5]|=id;
   }
   if (flags.sh_alf_cc_cb_enabled_flag) {
      unsigned id=sl->sh_alf_cc_cb_aps_id;
      if (!vvc_alf_id(a,id,2)) return false;
      dw[3]|=(unsigned)a->alf[id].alf_cc_cb_filters_signalled_minus1<<28;
      dw[5]|=id<<4;
   }
   if (flags.sh_alf_cc_cr_enabled_flag) {
      unsigned id=sl->sh_alf_cc_cr_aps_id;
      if (!vvc_alf_id(a,id,3)) return false;
      dw[3]|=(unsigned)a->alf[id].alf_cc_cr_filters_signalled_minus1<<30;
      dw[5]|=id<<8;
   }
   dw[5]|=sl->NumRefIdxActive[0]<<12 | sl->NumRefIdxActive[1]<<16 | (unsigned)sl->sh_collocated_ref_idx<<24;
   dw[6]=vvc_field(sl->SliceQpY,0,8) | vvc_field(sl->sh_cb_qp_offset,8,8) |
         vvc_field(sl->sh_cr_qp_offset,16,8) | vvc_field(sl->sh_joint_cbcr_qp_offset,24,8);
   if (!flags.sh_deblocking_filter_disabled_flag) {
      dw[7]=vvc_field(sl->sh_luma_beta_offset_div2,0,8) | vvc_field(sl->sh_luma_tc_offset_div2,8,8) |
            vvc_field(sl->sh_cb_beta_offset_div2,16,8) | vvc_field(sl->sh_cb_tc_offset_div2,24,8);
      dw[8]=vvc_field(sl->sh_cr_beta_offset_div2,0,8) | vvc_field(sl->sh_cr_tc_offset_div2,8,8);
   }
   if (flags.sh_lmcs_used_flag && !vvc_lmcs(dw,f)) return false;
   if (flags.sh_explicit_scaling_list_used_flag && !f->pic->ph_flags.bits.ph_explicit_scaling_list_enabled_flag)
      return false;
   dw[42]=vvc_pair(sp->sps_subpic_ctu_top_left_x,sp->sps_subpic_ctu_top_left_y);
   dw[43]=vvc_pair(sp->sps_subpic_width_minus1,sp->sps_subpic_height_minus1);
   dw[45]=vvc_pair(q->tx,q->ty);
   if (!q->raster && q->tiles==1) dw[46]=q->region.bottom-q->region.y;
   dw[47]=vvc_pair(q->region.x,q->region.y);
   return true;
}

static void vvc_tile(uint32_t *dw, const struct vvc_frame *f,
                     const struct vvc_partition *q, unsigned j) {
   unsigned x = q->raster ? (q->first+j)%f->nx : q->tx+j%q->cols;
   unsigned y = q->raster ? (q->first+j)/f->nx : q->ty+j/q->cols;
   unsigned frame = (x+1==f->nx) | (x==0)<<1 | (y+1==f->ny)<<2 | (y==0)<<3;
   unsigned slice = q->raster ?
      (j+1==q->tiles) | (j==0)<<1 | (j+f->nx>=q->tiles)<<2 | (j<f->nx)<<3 :
      (x+1==q->tx+q->cols) | (x==q->tx)<<1 | (y+1==q->ty+q->rows)<<2 | (y==q->ty)<<3;
   dw[0]=0x73d50003; // VVCP_TILE_CODING
   dw[1]=vvc_pair(f->x[x],f->y[y]);
   dw[2]=vvc_pair(f->x[x+1]-f->x[x],f->y[y+1]-f->y[y]);
   dw[3]=vvc_pair(x,y);
   dw[4]=(frame|slice)<<20 | frame<<28;
}

static unsigned vvc_emit_slice(uint32_t *dw, unsigned space, const struct session *s,
                               const struct vvc_frame *f, unsigned i) {
   const VASliceParameterBufferVVC *sl=f->slice[i];
   const struct vvc_partition *q=f->part+i;
   unsigned lists=2-sl->sh_slice_type;
   bool weights=(lists==1 && f->pic->pps_flags.bits.pps_weighted_pred_flag) ||
                (lists==2 && f->pic->pps_flags.bits.pps_weighted_bipred_flag);
   unsigned words=48+17*lists+(weights?48*lists:0)+3+5*q->tiles;
   if (words>space) return 0;
   unsigned sym[2]={15,15};
   bool low_delay=vvc_symmetric(f,sl,sym);
   if (!vvc_slice_state(dw,f,i,low_delay)) return 0;
   dw+=48;
   for (unsigned l=0; l<lists; ++l, dw+=17)
      if (!vvc_list(dw,s,f,sl,l,sym[l])) return 0;
   if (weights)
      for (unsigned l=0; l<lists; ++l, dw+=48)
         if (!vvc_weights(dw,&sl->WPInfo,l)) return 0;
   dw[0]=0x73e00001; // VVCP_BSD_OBJECT
   dw[1]=f->length[i];
   dw[2]=f->offset[i];
   for (unsigned j=0; j<q->tiles; ++j) vvc_tile(dw+3+5*j,f,q,j);
   return words;
}
