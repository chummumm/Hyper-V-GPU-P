// SPDX-License-Identifier: MIT
#include "iris_fine_fence.h"
// Private implementation included after struct iris_bufmgr.
static uint32_t pv_create(struct iris_bufmgr *bm, const struct intel_memory_class_instance **r,
                          uint16_t nr, uint64_t size, enum iris_heap heap, enum bo_alloc_flags flags)
{
   if (flags & BO_ALLOC_PROTECTED)
      return 0;
   return gpup_create_bo(bm->fd, size);
}
static uint32_t pv_user(struct iris_bufmgr *bm, void *p, uint64_t size) { return 0; }
static int pv_close(struct iris_bufmgr *bm, struct iris_bo *bo)
{
   return iris_bo_close(bm->fd, bo->gem_handle);
}
static bool pv_advise(struct iris_bo *bo, enum iris_madvice state) { return true; }
static int pv_cache(struct iris_bo *bo, bool cached) { return cached ? 0 : -EINVAL; }
static void *pv_mmap(struct iris_bufmgr *bm, struct iris_bo *bo)
{
   return gpup_map_bo(bm->fd, bo->gem_handle, bo->size);
}
static enum pipe_reset_status pv_reset(struct iris_batch *batch)
{
   return batch->i915.ctx_id ? PIPE_NO_RESET : PIPE_UNKNOWN_CONTEXT_RESET;
}
static bool pv_bind(struct iris_bo *bo, enum bo_alloc_flags flags)
{
   return !gpup_bind_bo(bo->bufmgr->pv, bo->gem_handle, bo->address, bo->size, &bo->pv_alloc);
}
static bool pv_unbind(struct iris_bo *bo)
{
   return !gpup_release_bo(bo->bufmgr->pv, &bo->pv_alloc);
}
static int pv_submit(struct iris_batch *b)
{
   struct iris_bufmgr *bm = b->screen->bufmgr;
   int rc = 0;
   iris_bo_unmap(b->bo);
   if (INTEL_DEBUG(DEBUG_BATCH)) {
      iris_batch_decode_batch(b);
      iris_dump_bo_list(b);
   }
   simple_mtx_lock(&bm->bo_deps_lock);
   iris_batch_update_syncobjs(b);
   util_dynarray_foreach(&b->exec_fences, struct iris_batch_fence, f)
   {
      if (!(f->flags & IRIS_BATCH_FENCE_WAIT))
         continue;
      struct drm_syncobj_wait w = {.handles = (uintptr_t)&f->handle,
                                   .count_handles = 1,
                                   .timeout_nsec = os_time_get_nano() + 3000000000LL,
                                   .flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT};
      if (intel_ioctl(bm->fd, DRM_IOCTL_SYNCOBJ_WAIT, &w)) {
         rc = -errno;
         break;
      }
   }
   if (!rc) {
      uint32_t bytes = align(b->primary_batch_size, 8);
      if (!b->exec_count || !b->exec_bos[0]->pv_alloc || bytes > b->exec_bos[0]->size)
         rc = -EINVAL;
      else
         rc = gpup_run_batch(bm->pv, b->i915.ctx_id, b->name == IRIS_BATCH_BLITTER ? GPUP_COPY : GPUP_RENDER,
                             b->exec_bos[0]->address, bytes);
   }
   if (!rc) {
      util_dynarray_foreach(&b->exec_fences, struct iris_batch_fence, f)
      {
         if (!(f->flags & IRIS_BATCH_FENCE_SIGNAL))
            continue;
         struct drm_syncobj_array signal = {.handles = (uintptr_t)&f->handle,
                                            .count_handles = 1};
         if (intel_ioctl(bm->fd, DRM_IOCTL_SYNCOBJ_SIGNAL, &signal)) {
            rc = -errno;
            break;
         }
      }
   }
   simple_mtx_unlock(&bm->bo_deps_lock);
   for (int i = 0; i < b->exec_count; i++) {
      struct iris_bo *bo = b->exec_bos[i];
      bo->idle = false;
      bo->index = -1;
      iris_get_backing_bo(bo)->idle = false;
      iris_bo_unreference(bo);
   }
   if (rc && b->last_fence)
      fprintf(stderr, "fine expected=%u reached=%u\n", b->last_fence->seqno,
              *b->last_fence->map);
   if (rc)
      fprintf(stderr, "gpup Iris submit error %d\n", rc);
   return rc;
}

static const struct iris_kmd_backend pv_backend = {
    .gem_create = pv_create,
    .gem_create_userptr = pv_user,
    .gem_close = pv_close,
    .bo_madvise = pv_advise,
    .bo_set_caching = pv_cache,
    .gem_mmap = pv_mmap,
    .gem_vm_bind = pv_bind,
    .gem_vm_unbind = pv_unbind,
    .batch_check_for_reset = pv_reset,
    .batch_submit = pv_submit,
};
struct gpu *iris_gpup_device(struct iris_bufmgr *bm) { return bm->pv; }
