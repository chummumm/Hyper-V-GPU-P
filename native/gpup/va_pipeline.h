// SPDX-License-Identifier: MIT
// Hold the session lock across publication, completion and storage reuse.
// Each submission owns its slot until the monitored fence passes. Different engine contexts may be in flight at the same time.
#pragma once

static bool private_picture(const struct session *s, unsigned id) {
   return id && id<=YUV_SLOTS && !s->exported[id] && !s->write_pool[id] &&
          (id>MAX_SURFACES || s->destinations[id].fd<0);
}

// A short client timeout is a poll, not a device failure. Keep the request
// and its buffers intact. The normal completion path still checks the GPU
// marker and handles the device-removal sentinel and the watchdog timeout.
static bool timeline_due(const struct gpu *g, unsigned count, uint64_t timeout) {
   if (timeout >= 1500000000ull) return true;
   volatile __u64 *p=g->fence.info.monitored_fence.fence_cpu_virtual_address;
   if (!timeout) return __atomic_load_n(p,__ATOMIC_ACQUIRE)>=g->done+count;
   uint64_t start=monotonic_us();
   while (__atomic_load_n(p,__ATOMIC_ACQUIRE) < g->done+count) {
      uint64_t elapsed=(monotonic_us()-start)*1000;
      if (elapsed>=timeout) return false;
      usleep((timeout-elapsed)>20000 ? 20 : 1);
   }
   return true;
}

static Status ready_picture(struct session *, unsigned, bool, uint64_t);

// A wait orders GPU accesses, but never substitutes for checking the
// producer's guard. Readers keep the surface alive and prevent overwrites.
// At consumer completion every linked producer must already be ready.
static bool valid_dependency(struct session *s, unsigned src) {
   return !ready_picture(s,src,false,0) && s->valid[src];
}

static unsigned encoder_dependency(const struct session *s, unsigned id, bool by_input) {
   unsigned through=0;
   for (unsigned i=0;i<s->enc.queued;i++) {
      const struct encode_job *j=&s->enc.jobs[(s->enc.head+i)&1];
      if (id==(by_input ? j->input : j->output)) through=i+1;
   }
   return through;
}

static Status retire_encodes(struct session *s, unsigned count, uint64_t timeout) {
   if (!count) return 0;
   struct gpu *g=&s->enc.hw->gpu;
   if (!g->failed && !timeline_due(g,count,timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   while (count--) {
      unsigned i=s->enc.head;
      struct buffer *out=&s->b[s->enc.jobs[i].output];
      const struct encode_job *j=&s->enc.jobs[i];
      Status rc=VA_STATUS_ERROR_OPERATION_FAILED;
      if (!complete_slot(g,i*ENC_SLOT,s->enc.queued>1) &&
          (!j->linked || valid_dependency(s,j->input)))
         rc=s->enc.ops->result(s,out);
      out->error=rc;
      s->enc.queued--;
      if (s->enc.dual) s->enc.head^=1;
      if (rc) {
         // Later packets depend on this reconstruction. Quiesce the GPU
         // before any of the associated source frames can be released.
         if (!g->failed || g->pending) fail_hw(g);
         if (s->enc.queued)
            s->b[s->enc.jobs[s->enc.head].output].error=VA_STATUS_ERROR_OPERATION_FAILED;
         s->enc.queued=s->enc.head=0;
         s->enc.previous=VA_INVALID_ID;
         return rc;
      }
   }
   return 0;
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
   Status rc=retire_encodes(s,encoder_dependency(s,id,false),timeout);
   if (!rc) rc=s->b[id].error;
   const VACodedBufferSegment *segment = (void *)s->b[id].data;
   if (!rc && (!segment->size || !segment->buf)) rc = VA_STATUS_ERROR_TIMEDOUT;
   pthread_mutex_unlock(&s->lock);
   return rc;
}

// A finite timeout applies once to the last dependency. Validate every
// earlier marker as well, even if the fence has already advanced past it.
static Status retire_decodes(struct session *s, unsigned count, uint64_t timeout) {
   if (!count) return 0;
   if (!s->gpu.failed && !timeline_due(&s->gpu,count,timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   while (count--) {
      unsigned i=s->dec.head;
      if (complete_slot(&s->gpu,i*POOL,s->dec.count>1)) {
         while (s->dec.count) {
            s->valid[s->dec.jobs[s->dec.head].output]=false;
            s->dec.head=(s->dec.head+1)%s->dec.depth;
            s->dec.count--;
         }
         return VA_STATUS_ERROR_OPERATION_FAILED;
      }
      s->dec.head=(i+1)%s->dec.depth;
      s->dec.count--;
      s->video->finish_decode(s);
   }
   return 0;
}

static Status retire_scale(struct session *s, struct scale_ctx *v, unsigned count, uint64_t timeout) {
   if (!count) return 0;
   if (!v->hw->failed && !timeline_due(v->hw,count,timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   while (count--) {
      struct scale_job job=v->jobs[v->head];
      v->head^=1;
      v->count--;
      if (s->video->finish_scale(v->hw) || (job.linked && !valid_dependency(s,job.src))) {
         if (!v->hw->failed || v->hw->pending) fail_hw(v->hw);
         s->valid[job.dst]=false;
         while (v->count) {
            s->valid[v->jobs[v->head].dst]=false;
            v->head^=1;
            v->count--;
         }
         return VA_STATUS_ERROR_OPERATION_FAILED;
      }
   }
   return 0;
}

static unsigned decode_dependency(const struct session *s, unsigned id, bool exclusive) {
   unsigned through=0;
   for (unsigned i=0;i<s->dec.count;i++) {
      const struct decode_job *j=&s->dec.jobs[(s->dec.head+i)%s->dec.depth];
      if (j->output==id || (exclusive && id<=MAX_SURFACES && (j->reads & (UINT32_C(1)<<(id-1)))))
         through=i+1;
   }
   return through;
}

static unsigned scale_dependency(const struct scale_ctx *v, unsigned id, bool exclusive) {
   unsigned through=0;
   for (unsigned i=0;i<v->count;i++) {
      const struct scale_job *j=&v->jobs[(v->head+i)&1];
      if (j->dst==id || (exclusive && j->src==id)) through=i+1;
   }
   return through;
}

// Readers only need the producer. Writers, explicit synchronizations and
// exports must also wait for consumers still reading this allocation.
static Status ready_picture(struct session *s, unsigned id, bool exclusive, uint64_t timeout) {
   if (!id || id>VA_SLOTS) return VA_STATUS_ERROR_INVALID_SURFACE;
   uint64_t start=timeout==VA_TIMEOUT_INFINITE ? 0 : monotonic_us();
   unsigned through=decode_dependency(s,id,exclusive);
   if (through) {
      Status rc=retire_decodes(s,through,timeout);
      if (rc) return rc;
      if (timeout!=VA_TIMEOUT_INFINITE) {
         uint64_t now=monotonic_us(), elapsed=(now-start)*1000;
         timeout=elapsed>=timeout ? 0 : timeout-elapsed;
         start=now;
      }
   }
   for (unsigned i=0;i<VPP_COUNT;i++) {
      struct scale_ctx *v=&s->vpp[i];
      through=scale_dependency(v,id,exclusive);
      if (through) {
         Status rc=retire_scale(s,v,through,timeout);
         if (rc) return rc;
         if (timeout!=VA_TIMEOUT_INFINITE) {
            uint64_t now=monotonic_us(), elapsed=(now-start)*1000;
            timeout=elapsed>=timeout ? 0 : timeout-elapsed;
            start=now;
         }
      }
   }
   if (exclusive) return retire_encodes(s,encoder_dependency(s,id,true),timeout);
   return 0;
}

// Only the outstanding writer is a dependency. Pick its exact timeline
// value, never the tail of the producer queue. All edges point to older
// submissions and are added under the VA session lock.
static Status order_input(struct session *s, unsigned id, struct gpu *consumer, bool *linked) {
   *linked=false;
   if (!id || id>YUV_SLOTS) return VA_STATUS_ERROR_INVALID_SURFACE;
   struct gpu *producer=&s->gpu;
   unsigned through=decode_dependency(s,id,false);
   for (unsigned i=0;!through && i<VPP_COUNT;i++) {
      through=scale_dependency(&s->vpp[i],id,false);
      if (through) producer=s->vpp[i].hw;
   }
   if (!through) return 0;
   if (timeline_due(producer,through,0)) {
      s->ready_inputs++;
   } else {
      if (!s->cpu_wait && consumer && consumer->can_wait_gpu && private_picture(s,id) &&
          local_picture(consumer,&s->frames[id]) && producer->group==consumer->group &&
          !producer->failed && !consumer->failed) {
         uint64_t reused=consumer->waits_reused;
         if (producer==consumer || !queue_wait(consumer,producer,producer->done+through)) {
            *linked=true;
            if (reused!=consumer->waits_reused) s->waits_reused++;
            else if (producer!=consumer)
               s->gpu_waits[consumer->purpose==GPUP_ENCODE ? 2 : producer==&s->gpu ? 0 : 1]++;
            return 0;
         }
         // Don't repeatedly send rejected operations on this queue.
         consumer->can_wait_gpu=false;
         s->wait_errors++;
      }
      s->cpu_waits++;
   }
   return ready_picture(s,id,false,VA_TIMEOUT_INFINITE);
}

static Status order_encoder_input(struct session *s, bool padding) {
   // 64-line HEVC first pads on a separate, synchronous render device.
   struct gpu *consumer=padding ? NULL : &s->enc.hw->gpu;
   return order_input(s,s->enc.input,consumer,&s->enc.jobs[enc_slot(s)].linked);
}

// Always drain every owner, even when a previous completion failed.
static Status drain_pipeline(struct session *s) {
   Status rc=retire_decodes(s,s->dec.count,VA_TIMEOUT_INFINITE);
   for (unsigned i=0;i<VPP_COUNT;i++) {
      Status r=retire_scale(s,&s->vpp[i],s->vpp[i].count,VA_TIMEOUT_INFINITE);
      if (!rc) rc=r;
   }
   Status r=retire_encodes(s,s->enc.queued,VA_TIMEOUT_INFINITE);
   return rc ? rc : r;
}

// Count unsignalled monitored fences, not just deferred software callbacks.
// Read the new queue and its peers after submission while publication is
// locked. An already completed GPU job must not inflate concurrency.
static bool gpu_busy(const struct gpu *g, unsigned count) {
   if (!g || !g->pending || g->failed) return false;
   volatile __u64 *f=g->fence.info.monitored_fence.fence_cpu_virtual_address;
   return __atomic_load_n(f,__ATOMIC_ACQUIRE)<g->done+count;
}

static void record_submission(struct session *s, unsigned stage) {
   if (!s->trace_pipeline) return;
   bool vpp=false;
   for (unsigned i=0;i<VPP_COUNT;i++)
      vpp |= s->vpp[i].count && gpu_busy(s->vpp[i].hw,s->vpp[i].count);
   unsigned n=gpu_busy(&s->gpu,s->dec.count) + vpp +
      (s->enc.queued && gpu_busy(&s->enc.hw->gpu,s->enc.queued));
   if (stage==0 && s->dec.count>1 && gpu_busy(&s->gpu,s->dec.count-1))
      s->decode_busy++;
   if (stage==2 && s->enc.queued>1 && gpu_busy(&s->enc.hw->gpu,s->enc.queued-1))
      s->encode_busy++;
   s->deferred[stage]++;
   s->pairs+=n>=2;
   s->triples+=n==3;
}
