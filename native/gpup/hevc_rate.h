// SPDX-License-Identifier: MIT
// Packed HEVC, single slice. Only edit the signed QP delta after proving
// the suffix layout from the PPS. The VA client owns the rest of the header.
#pragma once
static unsigned rate_bit(struct sps_bits *b) {
   if (b->pos >= b->end) return UINT32_MAX;
   unsigned i = b->pos++;
   return (b->bytes[i/8] >> (7-i%8)) & 1;
}
static unsigned rate_se(int v) { return v > 0 ? 2*v-1 : -2*v; }

static bool rate_pps(const struct hevc_request *r) {
   unsigned i=0;
   while ((i=hevc_start(r->prefix, r->prefix_len, i))+5 < r->prefix_len) {
      if (((r->prefix[i+3] >> 1) & 63) == 34) break;
      i += 5;
   }
   if (i+5 >= r->prefix_len) return false;
   i += 5;
   unsigned end=hevc_start(r->prefix,r->prefix_len,i);
   while (end>i && !r->prefix[end-1]) end--;
   if (end<=i || end-i>64) return false;
   struct sps_bits b = {0};
   for (unsigned zeros=0;i<end;i++) {
      if (zeros==2 && r->prefix[i]==3) {
         if (i+1==end || r->prefix[i+1]>3) return false;
         zeros=0;
         continue;
      }
      b.bytes[b.end/8]=r->prefix[i];
      b.end+=8;
      zeros=r->prefix[i]?0:zeros+1;
   }
   if (sps_read_ue(&b)!=r->slice.slice_pic_parameter_set_id || sps_read_ue(&b)>15)
      return false;
   b.pos+=7; // dependent, output, extra header bits, sign hiding, CABAC init
   if (sps_read_ue(&b)>14 || sps_read_ue(&b)>14 ||
       sps_read_ue(&b)!=rate_se((int)r->pic.pic_init_qp-26)) return false;
   b.pos+=2;
   if (rate_bit(&b) || sps_read_ue(&b) || sps_read_ue(&b)) return false;
   // No chroma QP offsets, weighted prediction, transquant, tiles or WPP.
   for (unsigned j=0;j<6;j++) if (rate_bit(&b)) return false;
   if (rate_bit(&b)!=r->pic.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag) return false;
   if (rate_bit(&b) && (rate_bit(&b) || rate_bit(&b) || sps_read_ue(&b) || sps_read_ue(&b)))
      return false;
   if (rate_bit(&b)) return false; // scaling lists
   b.pos++; // lists_modification_present_flag
   if (sps_read_ue(&b)>4 || rate_bit(&b) || rate_bit(&b) || rate_bit(&b)!=1) return false;
   while (b.pos<b.end) if (rate_bit(&b)) return false;
   return true;
}

static bool rate_slice(struct hevc_request *r, unsigned qp) {
   unsigned size=r->slice_bits/8;
   const uint8_t *src=r->header;
   if (size<7 || size>sizeof r->header || !src[size-1] || (src[4]>>1)>31 ||
       r->slice.slice_fields.bits.slice_deblocking_filter_disabled_flag) return false;
   struct sps_bits in={0}, out={0};
   for (unsigned i=6, zeros=0;i<size;i++) {
      if (zeros==2 && src[i]==3) {
         if (i+1==size || src[i+1]>3) return false;
         zeros=0;
         continue;
      }
      in.bytes[in.end/8]=src[i];
      in.end+=8;
      zeros=src[i]?0:zeros+1;
   }
   unsigned loop=r->pic.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag;
   unsigned old=rate_se(r->slice.slice_qp_delta);
   unsigned bits=2*(31-__builtin_clz(old+1))+1;
   unsigned tail=1+__builtin_ctz((unsigned)src[size-1]);
   if (in.end<=tail+bits+loop) return false;
   unsigned start=in.pos=in.end-tail-bits-loop;
   if (sps_read_ue(&in)!=old || in.pos!=in.end-tail-loop) return false;
   if (loop && rate_bit(&in)!=r->slice.slice_fields.bits.slice_loop_filter_across_slices_enabled_flag)
      return false;
   for (unsigned i=0;i<start;i++) sps_bit(&out,in.bytes[i/8]>>(7-i%8));
   sps_ue(&out,rate_se((int)qp-r->pic.pic_init_qp));
   if (loop) sps_bit(&out,r->slice.slice_fields.bits.slice_loop_filter_across_slices_enabled_flag);
   sps_bit(&out,1); // byte_alignment()
   unsigned n=6;
   for (unsigned i=0;i<(out.pos+7)/8;i++) {
      if (n+2>sizeof r->header) return false;
      if (n>=8 && !r->header[n-2] && !r->header[n-1] && out.bytes[i]<=3) r->header[n++]=3;
      r->header[n++]=out.bytes[i];
   }
   r->slice_bits=8*n;
   r->slice.slice_qp_delta=(int)qp-r->pic.pic_init_qp;
   return true;
}
