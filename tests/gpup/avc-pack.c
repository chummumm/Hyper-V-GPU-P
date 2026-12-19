// SPDX-License-Identifier: MIT
// Exercise FFmpeg's sequence-header path without opening a device.
#include "../../native/gpup/driver.c"
#include <assert.h>

// A completed consumer cannot make a stale upstream marker valid. The
// completion shim is only for software tests and never touches a device.
static int mock_complete(struct gpu *g) {
   g->done++;
   return 0;
}
static void chain_test(struct session *s, bool stale) {
   const struct video_ops video={.finish_scale=mock_complete};
   __u64 a=1,b=0;
   struct gpu src={.pending=true}, dst={.pending=true};
   src.fence.info.monitored_fence.fence_cpu_virtual_address=&a;
   dst.fence.info.monitored_fence.fence_cpu_virtual_address=&b;
   s->video=&video;
   s->valid[1]=!stale;
   s->valid[2]=s->valid[3]=s->valid[4]=true;
   struct scale_ctx *p=&s->vpp[0], *q=&s->vpp[1];
   p->hw=&src;
   p->count=2;
   p->head=1;
   p->jobs[1]=(struct scale_job){.src=1,.dst=2,.linked=true};
   p->jobs[0]=(struct scale_job){.src=1,.dst=3};
   q->hw=&dst;
   q->count=1;
   q->jobs[0]=(struct scale_job){.src=2,.dst=4,.linked=true};
   assert(ready_picture(s,4,false,0)==VA_STATUS_ERROR_TIMEDOUT);
   assert(p->count==2 && q->count==1 && scale_dependency(p,1,true)==2);
   b=1;
   Status rc=ready_picture(s,4,false,0);
   assert(!q->count && src.done==1 && dst.done==1);
   if (stale) {
      assert(rc==VA_STATUS_ERROR_OPERATION_FAILED && !p->count);
      assert(src.failed && dst.failed && !s->valid[2] && !s->valid[3] && !s->valid[4]);
   } else {
      assert(!rc && p->count==1 && s->valid[4]);
      assert(ready_picture(s,3,false,0)==VA_STATUS_ERROR_TIMEDOUT);
      a=2;
      assert(!ready_picture(s,3,false,0) && !p->count);
   }
   memset(s,0,sizeof *s);
}

int main(void) {
   // A DPB entry can be unused even when it exists in the VA buffer.
   // Reject a missing picture used by either active list of a B slice.
   VASliceParameterBufferH264 part={.slice_type=2};
   part.RefPicList0[0].picture_id=3;
   part.RefPicList1[0].picture_id=7;
   part.RefPicList0[1].picture_id=9;
   assert(!avc_uses_reference(&part,3));
   part.slice_type=0;
   assert(avc_uses_reference(&part,3));
   assert(!avc_uses_reference(&part,7));
   assert(!avc_uses_reference(&part,9));
   part.slice_type=1;
   assert(avc_uses_reference(&part,7));
   part.num_ref_idx_l0_active_minus1=1;
   assert(avc_uses_reference(&part,9));
   part.num_ref_idx_l0_active_minus1=32;
   assert(avc_uses_reference(&part,13));

   struct gpup_encoder enc={.w=1280,.h=720,.qp=26,.gop=30};
   uint8_t bytes[512]={0};
   unsigned len=headers(&enc,bytes);
   assert(avc_parameter_sets(bytes,len));
   assert(!avc_parameter_sets(bytes,0));
   assert(!avc_parameter_sets(bytes,len/2));
   const uint8_t aud[]={0,0,1,9,0xf0,0,0,1,7,1,0,0,1,8,1};
   assert(avc_parameter_sets(aud,sizeof aud));
   assert(!avc_parameter_sets(aud,sizeof aud-1));
   const uint8_t reversed[]={0,0,1,8,1,0,0,1,7,1};
   assert(!avc_parameter_sets(reversed,sizeof reversed));

   struct session *s=calloc(1,sizeof *s);
   assert(s);
   chain_test(s,false);
   chain_test(s,true);
   // The second job reads picture 32 and its slot has wrapped around.
   // A read waits for just the producer. An overwrite waits for both.
   s->gpu.hw=gpup_lookup(0x8086,GPUP_VALIDATED_DEVICE);
   s->video=video_backend(s->gpu.hw->family->video);
   s->gpu.purpose=GPUP_DECODE;
   s->gpu.mem=calloc(2,POOL);
   assert(s->gpu.mem);
   s->gpu.span=2*POOL;
   s->gpu.pending=true;
   __u64 fence=1;
   s->gpu.fence.info.monitored_fence.fence_cpu_virtual_address=&fence;
   s->dec.depth=s->dec.count=2;
   s->dec.head=1;
   s->dec.jobs[1].output=32;
   s->dec.jobs[0]=(struct decode_job){2,UINT32_C(1)<<31};
   for (unsigned i=0;i<2;i++) {
      uint32_t *m=(void *)(s->gpu.mem+i*POOL+VIDEO_MARKER);
      m[0]=2-i;
      m[1]=0x13579bdf;
   }
   assert(ready_picture(s,32,true,0)==VA_STATUS_ERROR_TIMEDOUT);
   assert(s->dec.count==2 && s->gpu.pending);
   assert(!ready_picture(s,32,false,0) && s->dec.count==1 && s->gpu.done==1);
   assert(ready_picture(s,32,true,0)==VA_STATUS_ERROR_TIMEDOUT);
   assert(!ready_picture(s,1,true,0) && s->dec.count==1);
   fence=2;
   assert(!ready_picture(s,32,true,0) && !s->dec.count && !s->gpu.pending && s->gpu.done==2);
   free(s->gpu.mem);
   memset(s,0,sizeof *s);
   struct VADriverContext idle = {.pDriverData = s};
   assert(render(&idle, ENCODE_CTX, NULL, 0) == VA_STATUS_ERROR_INVALID_CONTEXT);
   s->enc.active=true;
   s->enc.input=1;
   VAEncPackedHeaderParameterBuffer ph={
      .type=VAEncPackedHeaderSequence,.bit_length=len*8,.has_emulation_bytes=1
   };
   s->b[1]=(struct buffer){(uint8_t *)&ph,sizeof ph,VAEncPackedHeaderParameterBufferType,0};
   s->b[2]=(struct buffer){bytes,len,VAEncPackedHeaderDataBufferType,0};
   const VABufferID ids[]={1,2};
   struct avc_request *a=&s->enc.avc;
   assert(encode_params(s,ids+1,1)==VA_STATUS_ERROR_INVALID_PARAMETER);
   ph.bit_length=8*(sizeof a->prefix+1);
   assert(encode_params(s,ids,1)==VA_STATUS_ERROR_INVALID_PARAMETER);
   ph.bit_length=len*8;
   assert(encode_params(s,ids,1)==VA_STATUS_SUCCESS);
   assert(a->pending==len);
   s->b[2].bytes--;
   assert(encode_params(s,ids+1,1)==VA_STATUS_ERROR_INVALID_PARAMETER);
   s->b[2].bytes++;
   assert(encode_params(s,ids+1,1)==VA_STATUS_SUCCESS);
   assert(!a->pending && a->len==len && !memcmp(bytes,a->prefix,len));
   // POC type 2 omits the 8-bit LSB. PPS can omit the three deblocking fields.
   unsigned key=slice_bits(&enc,0).bits, inter=slice_bits(&enc,1).bits;
   a->frame_bits=8;
   a->base_qp=26;
   enc.avc=a;
   assert(slice_bits(&enc,0).bits+11==key);
   assert(slice_bits(&enc,1).bits+11==inter);
   a->deblock=true;
   a->poc_bits=8;
   assert(slice_bits(&enc,1).bits==inter);
   // With a one-second frame budget and all-zero debt, a tiny HEVC
   // packet can be padded only if there is room for its two-byte NAL header.
   uint8_t payload[40]={0};
   VACodedBufferSegment segment={.size=8,.buf=payload};
   struct frame_rate rate={.active=true,.ready=true,.hevc=true,.cbr=true,
                           .num=1,.den=1,.window=1000,.bps=256,.lo=10,.hi=51};
   struct frame_rate short_rate=rate;
   rate_finish(&short_rate,24,false,&segment,14);
   assert(segment.size==8);
   rate_finish(&rate,24,false,&segment,sizeof payload);
   assert(segment.size==32 && payload[31]==0x80 && payload[32]==0);
   const uint8_t filler[]={0,0,0,1,0x4c,1,0xff};
   assert(!memcmp(payload+8,filler,sizeof filler));
   free(s);
   puts("AVC sequence and slice checks passed");
   return 0;
}
