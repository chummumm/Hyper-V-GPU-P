// SPDX-License-Identifier: MIT
// Adaptation parameter sets for VVCP. See VVC-NOTICES.txt.
#pragma once
static bool vvc_alf(uint32_t *dw, const VAAlfDataVVC *a) {
   if (a->alf_luma_num_filters_signalled_minus1 >= 25 ||
       a->alf_chroma_num_alt_filters_minus1 >= 8 ||
       a->alf_cc_cb_filters_signalled_minus1 >= 4 ||
       a->alf_cc_cr_filters_signalled_minus1 >= 4) return false;
   for (unsigned i=0; i<25; ++i) {
      if (a->alf_luma_coeff_delta_idx[i]>a->alf_luma_num_filters_signalled_minus1) return false;
      dw[i/6] |= vvc_field(a->alf_luma_coeff_delta_idx[i],5*(i%6),5);
      for (unsigned j=0; j<12; ++j)
         dw[5+i] |= vvc_field(a->alf_luma_clip_idx[i][j],j*2,2);
      // Five 12-byte filters followed by one reserved dword per cache line.
      memcpy(dw+32+16*(i/5)+3*(i%5), a->filtCoeff[i], 12);
   }
   memcpy(dw+112, a->AlfCoeffC, 48);
   for (unsigned i=0; i<48; ++i)
      dw[124+i/16] |= vvc_field(a->alf_chroma_clip_idx[i/6][i%6], 2*(i%16), 2);
   for (unsigned c=0; c<2; ++c) {
      uint32_t *cc = dw+128+c*8;
      *cc = c ? a->alf_cc_cr_filters_signalled_minus1 : a->alf_cc_cb_filters_signalled_minus1;
      for (unsigned i=0; i<28; ++i) {
         int coeff = c ? a->CcAlfApsCoeffCr[i/7][i%7] : a->CcAlfApsCoeffCb[i/7][i%7];
         unsigned value = abs(coeff);
         if (value>64 || (value & (value-1))) return false;
         if (coeff<0) *cc |= 1u<<(4+i);
         if (value) cc[1+i/4] |= (1u + __builtin_ctz(value))<<(8*(i%4));
      }
   }
   return true;
}

static bool vvc_tables(uint8_t *tables, const struct vvc_frame *f) {
   const VAPictureParameterBufferVVC *p = f->pic;
   memset(tables,0,3*UNIT);
   if (p->ph_flags.bits.ph_explicit_scaling_list_enabled_flag) {
      unsigned id=p->ph_scaling_list_aps_id;
      if (id>=8 || !(f->aps->matrix_mask&(1u<<id))) return false;
      _Static_assert(offsetof(VAScalingListVVC, va_reserved)==1400,"VVCP scaling matrix layout");
      memcpy(tables,&f->aps->matrix[id],offsetof(VAScalingListVVC, va_reserved));
   }
   for (unsigned i=0; i<8; ++i)
      if ((f->aps->alf_mask&(1u<<i)) && !vvc_alf((uint32_t *)(tables+UNIT)+i*144,&f->aps->alf[i]))
         return false;
   for (unsigned i=0; i<3; ++i)
      memcpy(tables+2*UNIT+i*76,p->ChromaQpTable[i],76);
   return true;
}

// The sixteen forward/inverse luma slopes and chroma slopes use 11
// fractional bits. The hardware consumes pivots 1..16, not pivot 0.
static bool vvc_lmcs(uint32_t *dw, const struct vvc_frame *f) {
   unsigned id=f->pic->ph_lmcs_aps_id;
   if (id>=4 || !(f->aps->lmcs_mask & (1u<<id)) ||
       !f->pic->sps_flags.bits.sps_lmcs_enabled_flag ||
       !f->pic->ph_flags.bits.ph_lmcs_enabled_flag) return false;
   const VALmcsDataVVC *a=&f->aps->lmcs[id];
   unsigned lo=a->lmcs_min_bin_idx, tail=a->lmcs_delta_max_bin_idx;
   if (lo+tail>15) return false;
   dw[9]=lo<<16 | tail<<24;
   int step=16<<f->pic->sps_bitdepth_minus8, pivot=0;
   for (unsigned i=0; i<16; ++i) {
      int width = i<lo || i+tail>15 ? 0 : step+a->lmcsDeltaCW[i];
      int chroma = width+a->lmcsDeltaCrs;
      if (width && (width<step/8 || width>=step*8 || chroma<step/8 || chroma>=step*8))
         return false;
      pivot += width;
      unsigned shift = (i%2)*16;
      dw[10+i/2] |= vvc_field((width*2048+step/2)/step,shift,16);
      dw[18+i/2] |= vvc_field(width ? step*2048/width : 0,shift,16);
      dw[26+i/2] |= vvc_field(width ? step*2048/chroma : 2048,shift,16);
      dw[34+i/2] |= vvc_field(pivot,shift,16);
   }
   return pivot>0 && pivot<=16*step;
}
