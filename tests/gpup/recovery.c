// SPDX-License-Identifier: MIT
// Test-only access to the encoder state, with real contexts and a synthetic
// fence on an idle queue. No forced device reset and no test hook in the DSO.
#include "../../native/gpup/driver.c"

static int encode_one(V c, bool idr, bool fail) {
   SESSION;
   s->enc.input=1;
   s->enc.have_picture=s->enc.have_slice=true;
   s->enc.picture.pic_fields.bits.idr_pic_flag=idr;
   s->enc.slice.slice_type=idr?2:0;
   s->enc.slice.RefPicList0[0].picture_id=2;
   Status status=end(c,ENCODE_CTX);
   if (fail)
      return status!=VA_STATUS_ERROR_OPERATION_FAILED || s->enc.hw ||
             sync_coded(c,1,0)!=VA_STATUS_ERROR_TIMEDOUT;
   if (status || s->enc.queued!=1 || !encoder_dependency(s,1,false) || !encoder_dependency(s,1,true)) return 1;
   // A nonblocking query while a different VA callback owns the lock
   // must return without consuming the pending packet.
   pthread_mutex_lock(&s->lock);
   Status busy=sync_coded(c,1,0);
   pthread_mutex_unlock(&s->lock);
   if (busy!=VA_STATUS_ERROR_TIMEDOUT || !s->enc.queued) return 1;
   Status ready=sync_coded(c,1,0);
   if (ready==VA_STATUS_ERROR_TIMEDOUT) {
      if (!s->enc.queued || sync_coded(c,1,VA_TIMEOUT_INFINITE)) return 1;
   } else if (ready) return 1;
   if (s->enc.queued) return 1;
   VACodedBufferSegment *b=(void *)s->b[1].data;
   return fwrite(b->buf,1,b->size,stdout)!=b->size;
}

// Submit both packets before retrieving either. A too-small first
// output must invalidate the dependent packet, even if its fence passed.
static int packet_pair(V c, bool too_small) {
   SESSION;
   s->b[1].bytes=too_small ? sizeof(VACodedBufferSegment) : UNIT;
   for (unsigned i=0;i<2;i++) {
      s->enc.input=1;
      s->enc.have_picture=s->enc.have_slice=true;
      s->enc.picture.coded_buf=i+1;
      s->enc.picture.pic_fields.bits.idr_pic_flag=!i;
      s->enc.slice.slice_type=i ? 0 : 2;
      s->enc.slice.RefPicList0[0].picture_id=2;
      if (end(c,ENCODE_CTX) || s->enc.queued!=i+1) return 1;
   }
   if (encoder_dependency(s,1,true)!=2 || encoder_dependency(s,1,false)!=1) return 1;
   Status rc=sync_coded(c,2,VA_TIMEOUT_INFINITE);
   if (s->enc.queued || s->enc.hw->gpu.pending) return 1;
   if (too_small)
      return rc!=VA_STATUS_ERROR_NOT_ENOUGH_BUFFER ||
             sync_coded(c,2,0)!=VA_STATUS_ERROR_OPERATION_FAILED ||
             !s->enc.hw->gpu.failed || s->enc.previous!=VA_INVALID_ID;
   return rc || sync_coded(c,1,0);
}

int main(void) {
   int fd=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
   struct drm_state drm={.fd=fd};
   struct session s={.lock=PTHREAD_MUTEX_INITIALIZER};
   struct VADriverContext c={.drm_state=&drm,.pDriverData=&s};
   if (fd<0 || init_hw(&s.gpu,fd,UNIT,GPUP_RENDER) || acquire_frame(&s.gpu,&s.frames[1],2*UNIT,-1))
      return 1;
   s.video=video_backend(s.gpu.hw->family->video);
   if (!s.video) return 1;
   s.enc.ops=&s.video->avc;
   s.destinations[1].fd=-1;
   s.views[1]=(struct video_view){{320,192,384,384*192,2*UNIT,false},320,192};
   s.enc.active=s.enc.dual=true;
   s.enc.width=320;
   s.enc.height=192;
   s.used[1]=s.used[2]=s.valid[1]=true;
   s.enc.picture.CurrPic.picture_id=2;
   s.enc.picture.pic_fields.bits.entropy_coding_mode_flag=1;
   s.enc.picture.pic_init_qp=24;
   s.enc.picture.coded_buf=1;
   s.enc.slice.num_macroblocks=20*12;
   s.b[1]=(struct buffer){calloc(1,UNIT),UNIT,VAEncCodedBufferType,0};
   if (!s.b[1].data || encode_one(&c,true,false) || encode_one(&c,false,false)) return 2;
   for (unsigned i=0;i<3;i++) {
      struct gpu *g=&s.enc.hw->gpu;
      if (g->pending || g->failed) return 3;
      // Removal sentinel, stale marker after an apparently passed fence,
      // and timeout. Only redirect the userspace pointer after completion.
      __u64 simulated=i==0?UINT64_MAX:i==1?g->done+1:0;
      volatile __u64 *real=g->fence.info.monitored_fence.fence_cpu_virtual_address;
      g->fence.info.monitored_fence.fence_cpu_virtual_address=&simulated;
      g->pending=true;
      uint64_t start=monotonic_us();
      if (complete_hw(g)!=-1 || g->pending || !g->failed || g->context.v) return 4;
      g->fence.info.monitored_fence.fence_cpu_virtual_address=(void *)real;
      if (i==2 && monotonic_us()-start<1500000) return 5;
      if (encode_one(&c,false,true) || encode_one(&c,true,false) || encode_one(&c,false,false))
         return 6;
   }
   s.b[2]=(struct buffer){calloc(1,UNIT),UNIT,VAEncCodedBufferType,0};
   if (!s.b[2].data || packet_pair(&c,false) || packet_pair(&c,true) ||
       packet_pair(&c,false)) return 8;
   free(s.b[2].data);
   free(s.b[1].data);
   if (gpup_encode_close(s.enc.hw) || release_frame(&s.gpu,&s.frames[1]) || shutdown_hw(&s.gpu))
      return 7;
   pthread_mutex_destroy(&s.lock);
   close(fd);
   fprintf(stderr,"recovery simulated=3 stale=0 IDR=4 P=4 queued_pairs=3\n");
   return 0;
}
