// SPDX-License-Identifier: MIT
// Single-layer Annex B HEVC SPS. Preserve the VA client's other syntax,
// including the VUI, and keep the display size after extending a CTU row.
#pragma once
struct sps_bits {
   uint8_t bytes[1024];
   unsigned pos, end;
};

static unsigned sps_read_ue(struct sps_bits *b) {
   unsigned zeros=0, value=1;
   for (;;) {
      if (b->pos >= b->end || zeros>15) return UINT32_MAX;
      unsigned i=b->pos++;
      if ((b->bytes[i/8]>>(7-i%8))&1) break;
      zeros++;
   }
   if (b->pos+zeros>b->end) return UINT32_MAX;
   for (unsigned j=0;j<zeros;j++) {
      unsigned i=b->pos++;
      value=value*2+((b->bytes[i/8]>>(7-i%8))&1);
   }
   return value-1;
}
static void sps_bit(struct sps_bits *b, unsigned bit) {
   unsigned i=b->pos++;
   b->bytes[i/8]|=(bit&1)<<(7-i%8);
}
static void sps_ue(struct sps_bits *b, unsigned value) {
   unsigned n=31-__builtin_clz(value+1);
   for (unsigned i=2*n+1;i;i--) sps_bit(b,(value+1)>>(i-1));
}
static unsigned hevc_start(const uint8_t *p, unsigned size, unsigned offset) {
   for (unsigned i=offset;i+3<=size;i++)
      if (!p[i] && !p[i+1] && p[i+2]==1) return i;
   return size;
}
static bool extend_sps(struct hevc_request *r, unsigned width, unsigned height, unsigned extra) {
   uint8_t *p=r->prefix;
   unsigned size=r->prefix_len, head=hevc_start(p,size,0);
   while (head+5<=size && ((p[head+3]>>1)&63)!=33)
      head=hevc_start(p,size,head+5);
   if (head+5>=size) return false;
   head+=5;
   unsigned tail=hevc_start(p,size,head);
   while (tail>head && p[tail-1]==0) tail--;
   struct sps_bits in={0}, out={0};
   if (tail<=head || tail-head+16>sizeof in.bytes) return false;
   unsigned count=0, zeros=0;
   for (unsigned i=head;i<tail;i++) {
      if (zeros==2 && p[i]==3) {
         if (i+1==tail || p[i+1]>3) return false;
         zeros=0;
         continue;
      }
      zeros=p[i]?0:zeros+1;
      in.bytes[count++]=p[i];
   }
   if (count<15 || (in.bytes[0]&14) || !in.bytes[count-1]) return false;
   in.end=count*8-__builtin_ctz((unsigned)in.bytes[count-1]);
   in.pos=8+96; // SPS ids and profile_tier_level with max_sub_layers_minus1 == 0.
   if (sps_read_ue(&in)>15 || sps_read_ue(&in)!=1 || sps_read_ue(&in)!=width)
      return false;
   for (unsigned i=0;i<in.pos;i++) sps_bit(&out,in.bytes[i/8]>>(7-i%8));
   if (sps_read_ue(&in)!=height || in.pos>=in.end) return false;
   unsigned crop[4]={0};
   unsigned bit=in.pos++;
   if ((in.bytes[bit/8]>>(7-bit%8))&1)
      for (unsigned j=0;j<4;j++) {
         crop[j]=sps_read_ue(&in);
         if (crop[j]>3) return false;
      }
   if (in.pos>=in.end || extra!=8) return false;
   sps_ue(&out,height+extra);
   sps_bit(&out,1);
   crop[3]+=extra/2;
   for (unsigned j=0;j<4;j++) sps_ue(&out,crop[j]);
   for (unsigned i=in.pos;i<in.end;i++)
      sps_bit(&out,in.bytes[i/8]>>(7-i%8));
   uint8_t escaped[sizeof out.bytes*2];
   unsigned n=0;
   for (unsigned i=0;i<(out.pos+7)/8;i++) {
      if (n>=2 && !escaped[n-2] && !escaped[n-1] && out.bytes[i]<=3)
         escaped[n++]=3;
      escaped[n++]=out.bytes[i];
   }
   if (head+n+size-tail>sizeof r->prefix) return false;
   memmove(p+head+n,p+tail,size-tail);
   memcpy(p+head,escaped,n);
   r->prefix_len=head+n+size-tail;
   return true;
}
