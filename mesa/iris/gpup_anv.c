// SPDX-License-Identifier: MIT
/* Intel Vulkan on a GPU-P DRM render fd. Graphics queues share one render engine.
 * WDDM's monitored fence is waited before signalling any Vulkan syncobj. */
#include "anv_private.h"
#include "anv_kmd_backend.h"
#include "gallium/drivers/iris/gpup/wddm.h"
#include <sys/mman.h>
#include <xf86drm.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

static uint32_t
gpu_create(struct anv_device *dev, const struct intel_memory_class_instance **regions,
           uint16_t n, uint64_t size, enum anv_bo_alloc_flags flags, uint64_t *actual)
{
   /* Keep the command streamer's prefetch in resident zeroed memory.
    * ANV reserves actual_size in the VA heap but writes only size bytes. */
   const uint64_t pad = (flags & ANV_BO_ALLOC_NULL_INITIALIZED_HEAP)
      ? intel_device_info_get_max_engine_prefetch(dev->info) : 0;
   const uint64_t limit = dev->physical->vk.properties.maxMemoryAllocationSize;
   if (!size || size > limit || pad > limit - size)
      return 0;
   *actual = align64(size + pad, 65536);
   return gpup_create_bo(dev->fd, *actual);
}

static void *
gpu_mmap(struct anv_device *dev, struct anv_bo *bo, uint64_t off,
         uint64_t size, void *addr)
{
   int fd;
   if (addr || off > bo->size || !size || size > bo->size - off ||
       drmPrimeHandleToFD(dev->fd, bo->gem_handle, DRM_CLOEXEC | DRM_RDWR, &fd))
      return MAP_FAILED;
   void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
   close(fd);
   return p;
}

static VkResult
gpu_bind(struct anv_device *dev, struct anv_bo *bo)
{
   int rc = gpup_bind_bo(dev->gpup, bo->gem_handle, bo->offset, bo->actual_size, &bo->gpup_alloc);
   if (rc && rc != -ENOMEM && rc != -ENOSPC)
      return vk_device_set_lost(&dev->vk, "GPU-P bind failed: %d", rc);
   if (rc)
      return vk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                       "GPU-P bind failed for %s, size=%llu at %llx", bo->name,
                       (unsigned long long)bo->size, (unsigned long long)bo->offset);
   return VK_SUCCESS;
}

static VkResult
gpu_unbind(struct anv_device *dev, struct anv_bo *bo)
{
   if (gpup_release_bo(dev->gpup, &bo->gpup_alloc))
      return vk_device_set_lost(&dev->vk, "GPU-P unbind failed");
   return VK_SUCCESS;
}

static void
gpu_close(struct anv_device *dev, struct anv_bo *bo)
{
   if (bo->gpup_alloc)
      gpup_release_bo(dev->gpup, &bo->gpup_alloc);
   drmCloseBufferHandle(dev->fd, bo->gem_handle);
}

static uint32_t
gpu_userptr(struct anv_device *dev, void *ptr, uint64_t size)
{
   return 0;
}

static VkResult
gpu_sparse(struct anv_device *dev, struct anv_sparse_submission *submit,
           enum anv_vm_bind_flags flags)
{
   return VK_ERROR_FEATURE_NOT_PRESENT;
}

static uint32_t
gpu_flags(struct anv_device *dev, enum anv_bo_alloc_flags flags)
{
   return 0;
}

static VkResult
gpu_run(struct anv_queue *q, struct anv_bo *bo, uint32_t bytes,
        uint32_t nw, const struct vk_sync_wait *waits,
        uint32_t ns, const struct vk_sync_signal *signals,
        const struct vk_sync_signal *done)
{
   struct anv_device *dev = q->device;
   struct vk_device *vk = &dev->vk;
   VkResult ret;
   if (nw) {
      /* The producer of an external dependency can legitimately be late.
       * Poll for device removal without imposing a deadline on the producer. */
      do {
         ret = vk_sync_wait_many(vk, nw, waits, 0, os_time_get_absolute_timeout(250000000ull));
         if (ret == VK_TIMEOUT && (vk_device_is_lost(vk) || gpup_device_lost(dev->gpup)))
            return vk_device_set_lost(vk, "GPU-P device lost during dependency wait");
      } while (ret == VK_TIMEOUT);
      if (ret != VK_SUCCESS)
         return ret;
   }
   if (bo) {
      if (!bo->gpup_alloc || !bytes || bytes > bo->size ||
          gpup_run_batch(dev->gpup, q->exec_queue_id, GPUP_RENDER, bo->offset, align(bytes, 8)))
         return vk_device_set_lost(vk, "GPU-P batch failed");
   }
   for (uint32_t i = 0; i < ns; ++i) {
      ret = vk_sync_signal(vk, signals[i].sync, signals[i].signal_value);
      if (ret != VK_SUCCESS)
         return ret;
   }
   if (done && done->sync) {
      ret = vk_sync_signal(vk, done->sync, done->signal_value);
      if (ret != VK_SUCCESS)
         return ret;
   }
   return q->sync ? vk_sync_signal(vk, q->sync, 0) : VK_SUCCESS;
}

static VkResult
gpu_async(struct anv_async_submit *s, uint32_t nw, const struct vk_sync_wait *waits,
          uint32_t ns, const struct vk_sync_signal *signals)
{
   if (s->use_companion_rcs || !util_dynarray_num_elements(&s->batch_bos, struct anv_bo *))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   struct anv_bo *bo = *util_dynarray_element(&s->batch_bos, struct anv_bo *, 0);
   size_t size = s->batch.next - s->batch.start;
   if (util_dynarray_num_elements(&s->batch_bos, struct anv_bo *) > 1)
      size = bo->size;
   return gpu_run(s->queue, bo, size, nw, waits, ns, signals, &s->signal);
}

static VkResult
gpu_submit(struct anv_queue *q, uint32_t nw, const struct vk_sync_wait *waits,
           uint32_t n, struct anv_cmd_buffer **cmds, uint32_t ns,
           const struct vk_sync_signal *signals, struct anv_query_pool *perf,
           uint32_t pass, struct anv_utrace_submit *trace)
{
   if (perf || trace)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   if (!n)
      return gpu_run(q, NULL, 0, nw, waits, ns, signals, NULL);
   anv_cmd_buffer_chain_command_buffers(cmds, n);
   anv_cmd_buffer_exec_batch_debug(q, n, cmds, perf, pass);
#ifdef SUPPORT_INTEL_INTEGRATED_GPUS
   if (q->device->physical->memory.need_flush)
      anv_cmd_buffer_clflush(cmds, n);
#endif
   struct anv_batch_bo *batch = list_first_entry(&cmds[0]->batch_bos,
                                                  struct anv_batch_bo, link);
   return gpu_run(q, batch->bo, batch->length, nw, waits, ns, signals, NULL);
}

const struct anv_kmd_backend *
anv_gpup_backend(void)
{
   static const struct anv_kmd_backend backend = {
      .gem_create = gpu_create,
      .gem_create_userptr = gpu_userptr,
      .gem_close = gpu_close,
      .gem_mmap = gpu_mmap,
      .vm_bind = gpu_sparse,
      .vm_bind_bo = gpu_bind,
      .vm_unbind_bo = gpu_unbind,
      .queue_exec_locked = gpu_submit,
      .queue_exec_async = gpu_async,
      .bo_alloc_flags_to_bo_flags = gpu_flags,
   };
   return &backend;
}

/* The system static SPIR-V assembler may use the new glibc entry points.
 * SPIR-V integer literals use decimal or hexadecimal syntax. */
long long __wrap___isoc23_strtoll(const char *s, char **end, int base);
unsigned long long __wrap___isoc23_strtoull(const char *s, char **end, int base);
long long
__wrap___isoc23_strtoll(const char *s, char **end, int base)
{
   return strtoll(s, end, base);
}

unsigned long long
__wrap___isoc23_strtoull(const char *s, char **end, int base)
{
   return strtoull(s, end, base);
}
