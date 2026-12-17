// SPDX-License-Identifier: MIT
// Hold the session lock across publication, completion and storage reuse.
// Each engine owns one batch and its result until the monitored fence
// passes. Different engine contexts may be in flight at the same time.
#pragma once

static bool private_picture(const struct session *s, unsigned id) {
   return id && id<=YUV_SLOTS && !s->exported[id] && !s->write_pool[id] &&
          (id>MAX_SURFACES || s->destinations[id].fd<0);
}

// A short client timeout is a poll, not a device failure. Keep the request
// and its buffers intact. The normal completion path still checks the GPU
// marker and handles the device-removal sentinel and the watchdog timeout.
static bool fence_due(const struct gpu *g, uint64_t timeout) {
   if (timeout >= 1500000000ull) return true;
   volatile __u64 *p=g->fence.info.monitored_fence.fence_cpu_virtual_address;
   uint64_t start=monotonic_us();
   while (__atomic_load_n(p,__ATOMIC_ACQUIRE) < g->done+1) {
      uint64_t elapsed=(monotonic_us()-start)*1000;
      if (elapsed>=timeout) return false;
      usleep((timeout-elapsed)>20000 ? 20 : 1);
   }
   return true;
}

static Status retire_encode(struct session *s, uint64_t timeout) {
   if (!s->enc.pending_buffer) return 0;
   struct gpu *g=&s->enc.hw->gpu;
   if (!fence_due(g,timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   struct buffer *out=&s->b[s->enc.pending_buffer];
   Status rc;
   if (complete_hw(g)) rc=VA_STATUS_ERROR_OPERATION_FAILED;
   else if (s->enc.vp9) rc=vp9_result(s,out);
   else if (s->enc.av1) rc=av1_result(s,out);
   else if (s->enc.hevc) rc=hevc_result(s,out);
   else rc=avc_result(s,out);
   out->error=rc;
   s->enc.pending_input=s->enc.pending_buffer=0;
   if (rc) {
      s->enc.previous=VA_INVALID_ID;
      g->failed=true;
   }
   return rc;
}

// A zero-timeout poll must not queue behind another client's fence wait.
// Charge any mutex contention to the same finite budget as the fence.
static bool lock_for_sync(struct session *s, uint64_t *timeout) {
   if (*timeout==VA_TIMEOUT_INFINITE) return pthread_mutex_lock(&s->lock)==0;
   if (!pthread_mutex_trylock(&s->lock)) return true;
   if (!*timeout) return false;
   uint64_t start=monotonic_us();
   do {
      usleep(20);
      uint64_t elapsed=(monotonic_us()-start)*1000;
      if (elapsed>=*timeout) return false;
      if (!pthread_mutex_trylock(&s->lock)) {
         *timeout-=elapsed;
         return true;
      }
   } while (true);
}

static Status sync_coded(V c, VABufferID id, uint64_t timeout) {
   SESSION;
   // FFmpeg probes the entry point with VA_INVALID_ID before opening a stream.
   if (!id || id>=SLOTS) return VA_STATUS_ERROR_INVALID_BUFFER;
   if (!lock_for_sync(s,&timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   if (s->b[id].type!=VAEncCodedBufferType || !s->b[id].data) {
      pthread_mutex_unlock(&s->lock);
      return VA_STATUS_ERROR_INVALID_BUFFER;
   }
   Status rc = id == s->enc.pending_buffer ? retire_encode(s, timeout) : s->b[id].error;
   const VACodedBufferSegment *segment = (void *)s->b[id].data;
   if (!rc && (!segment->size || !segment->buf)) rc = VA_STATUS_ERROR_TIMEDOUT;
   pthread_mutex_unlock(&s->lock);
   return rc;
}

static Status retire_decode(struct session *s, uint64_t timeout) {
   unsigned dst=s->dec_output;
   if (!dst) return 0;
   if (!fence_due(&s->gpu,timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   s->dec_output=0;
   if (complete_hw(&s->gpu)) {
      s->valid[dst]=false;
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   if (s->codec==VP9_CONFIG || s->codec==VP9_10_CONFIG)
      vp9_finish(s,&s->vp9_picture);
   return 0;
}

static Status retire_scale(struct session *s, struct scale_ctx *v, uint64_t timeout) {
   unsigned dst=v->pending_dst;
   if (!dst) return 0;
   if (!fence_due(v->hw,timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   v->pending_src=v->pending_dst=0;
   if (gpup_finish_planes(v->hw)) {
      s->valid[dst]=false;
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   return 0;
}

// Readers only need the producer. Writers, explicit synchronizations and
// exports must also wait for consumers still reading this allocation.
static Status ready_picture(struct session *s, unsigned id, bool exclusive, uint64_t timeout) {
   if (!id || id>VA_SLOTS) return VA_STATUS_ERROR_INVALID_SURFACE;
   if (id==s->dec_output) return retire_decode(s,timeout);
   uint64_t start=timeout==VA_TIMEOUT_INFINITE ? 0 : monotonic_us();
   for (unsigned i=0;i<VPP_COUNT;i++) {
      struct scale_ctx *v=&s->vpp[i];
      if (v->pending_dst==id || (exclusive && v->pending_src==id)) {
         Status rc=retire_scale(s,v,timeout);
         if (rc) return rc;
         if (timeout!=VA_TIMEOUT_INFINITE) {
            uint64_t now=monotonic_us(), elapsed=(now-start)*1000;
            timeout=elapsed>=timeout ? 0 : timeout-elapsed;
            start=now;
         }
      }
   }
   if (exclusive && id==s->enc.pending_input) return retire_encode(s,timeout);
   return 0;
}

// Always drain every owner, even when a previous completion failed.
static Status drain_pipeline(struct session *s) {
   Status rc=retire_decode(s,VA_TIMEOUT_INFINITE);
   for (unsigned i=0;i<VPP_COUNT;i++) {
      Status r=retire_scale(s,&s->vpp[i],VA_TIMEOUT_INFINITE);
      if (!rc) rc=r;
   }
   Status r=retire_encode(s,VA_TIMEOUT_INFINITE);
   return rc ? rc : r;
}

// Count unsignalled monitored fences, not just deferred software callbacks.
// Read the new queue and its peers after submission while publication is
// locked. An already completed GPU job must not inflate concurrency.
static bool gpu_busy(const struct gpu *g) {
   if (!g || !g->pending || g->failed) return false;
   volatile __u64 *f=g->fence.info.monitored_fence.fence_cpu_virtual_address;
   return __atomic_load_n(f,__ATOMIC_ACQUIRE)<g->done+1;
}

static void record_submission(struct session *s, unsigned stage) {
   if (!s->trace_pipeline) return;
   bool vpp=false;
   for (unsigned i=0;i<VPP_COUNT;i++)
      vpp |= s->vpp[i].pending_dst && gpu_busy(s->vpp[i].hw);
   unsigned n=gpu_busy(&s->gpu) + vpp + (s->enc.pending_buffer && gpu_busy(&s->enc.hw->gpu));
   s->deferred[stage]++;
   s->pairs+=n>=2;
   s->triples+=n==3;
}
