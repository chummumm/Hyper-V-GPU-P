// SPDX-License-Identifier: MIT
// Explicit opt-in Vulkan loader experiment. Synchronous copies and offscreen blits.
// No default manifest, graphics/compute pipelines, WSI or conformance claim.
#define VK_NO_PROTOTYPES
#include <vulkan/vk_icd.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "transfer.h"

enum { SLOT_BYTES = 1 << 20, SLOT_COUNT = 32, MAX_RESOURCE = 16 * SLOT_BYTES, ARENA = SLOT_BYTES * SLOT_COUNT, MAX_COPIES = 64 };
struct VkPhysicalDevice_T { VK_LOADER_DATA dispatch; };
struct VkInstance_T {
   VK_LOADER_DATA dispatch;
   struct VkPhysicalDevice_T physical;
};
struct VkQueue_T { VK_LOADER_DATA dispatch; VkDevice dev; };
struct VkDevice_T {
   VK_LOADER_DATA dispatch;
   struct gpu *gpu;
   struct VkQueue_T queue;
   unsigned occupied;
   bool lost;
};
struct VkDeviceMemory_T { VkDevice dev; uint32_t base, size, slots; bool mapped; };
struct VkBuffer_T { VkDevice dev; VkDeviceMemory mem; uint32_t size, offset; VkBufferUsageFlags usage; };
struct VkCommandPool_T { VkDevice dev; VkCommandBuffer head; };
struct copy {
   uint32_t src, dst, size;
   enum { COPY_BUFFER, DRAW, TRANSITION } kind;
   VkImage source, target;
   VkImageLayout before, after;
   struct gpup_rect rect;
};
struct VkCommandBuffer_T {
   VK_LOADER_DATA dispatch;
   VkCommandPool pool;
   VkCommandBuffer next;
   enum { INITIAL, RECORDING, EXECUTABLE, INVALID } state;
   unsigned count;
   struct copy copies[MAX_COPIES];
};

#include "vk_image.h"

static VkResult d_CreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a,
                                 VkInstance *out) {
   if (a || ci->enabledExtensionCount || (ci->pApplicationInfo &&
       ci->pApplicationInfo->apiVersion >= VK_API_VERSION_1_1))
      return VK_ERROR_INCOMPATIBLE_DRIVER;
   VkInstance i = calloc(1, sizeof *i);
   if (!i) return VK_ERROR_OUT_OF_HOST_MEMORY;
   set_loader_magic_value(i);
   set_loader_magic_value(&i->physical);
   *out = i;
   return VK_SUCCESS;
}
static void d_DestroyInstance(VkInstance i, const VkAllocationCallbacks *a) { free(i); }
static VkResult d_EnumerateInstanceExtensionProperties(const char *layer, uint32_t *n, VkExtensionProperties *p) {
   *n = 0;
   return layer ? VK_ERROR_LAYER_NOT_PRESENT : VK_SUCCESS;
}
static VkResult d_EnumerateDeviceExtensionProperties(VkPhysicalDevice phys, const char *layer, uint32_t *n,
                                                     VkExtensionProperties *p) {
   return d_EnumerateInstanceExtensionProperties(layer, n, p);
}
static struct gpu *open_render(unsigned size) {
   int fd = open("/dev/dri/renderD128", O_CLOEXEC | O_RDWR);
   if (fd < 0) return NULL;
   struct gpu *gpu = gpup_3d_open(fd, size);
   close(fd);
   return gpu;
}
static VkResult d_EnumeratePhysicalDevices(VkInstance i, uint32_t *n, VkPhysicalDevice *devices) {
   if (!devices) {
      struct gpu *g = open_render(0);
      *n = g ? 1 : 0;
      if (g) gpup_3d_close(g);
      return VK_SUCCESS;
   }
   if (!*n) return VK_INCOMPLETE;
   *n = 1;
   devices[0] = &i->physical;
   return VK_SUCCESS;
}
static void d_GetPhysicalDeviceProperties(VkPhysicalDevice p, VkPhysicalDeviceProperties *out) {
   *out = (VkPhysicalDeviceProperties){
      .apiVersion = VK_API_VERSION_1_0, .driverVersion = VK_MAKE_VERSION(0, 1, 0),
      .vendorID = 0x8086, .deviceID = 0x7d67, .deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
      .deviceName = "Intel 7D67 GPU-P (experimental offscreen probe)",
      .limits = {.maxImageDimension2D = 2048, .maxImageArrayLayers = 1, .maxMemoryAllocationCount = SLOT_COUNT, .minMemoryMapAlignment = 64,
                 .nonCoherentAtomSize = 64, .bufferImageGranularity = 64,
                 .optimalBufferCopyOffsetAlignment = 64}
   };
}
static void d_GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice p, uint32_t *n,
                                                     VkQueueFamilyProperties *out) {
   if (out && !*n) return;
   if (out) *out = (VkQueueFamilyProperties){.queueFlags = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT, .minImageTransferGranularity = {1,1,1}, .queueCount = 1};
   *n = 1;
}
static void d_GetPhysicalDeviceMemoryProperties(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties *out) {
   *out = (VkPhysicalDeviceMemoryProperties){
      .memoryTypeCount = 1, .memoryHeapCount = 1,
      .memoryTypes = {{VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0}},
      .memoryHeaps = {{ARENA, 0}}
   };
}
static void d_GetPhysicalDeviceFeatures(VkPhysicalDevice p, VkPhysicalDeviceFeatures *out) {
   *out = (VkPhysicalDeviceFeatures){0};
}
static void d_GetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *out) {
   *out = (VkFormatProperties){0};
   if (f == VK_FORMAT_B8G8R8A8_UNORM)
      out->optimalTilingFeatures = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                   VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
}
static VkResult d_GetPhysicalDeviceImageFormatProperties(VkPhysicalDevice p, VkFormat f, VkImageType t,
   VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *out) {
   *out = (VkImageFormatProperties){0};
   if (!image_supported(f,t,tiling,usage,flags)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
   *out = (VkImageFormatProperties){.maxExtent={2048,2048,1}, .maxMipLevels=1,
          .maxArrayLayers=1,.sampleCounts=VK_SAMPLE_COUNT_1_BIT,.maxResourceSize=MAX_RESOURCE};
   return VK_SUCCESS;
}
static void d_GetPhysicalDeviceSparseImageFormatProperties(VkPhysicalDevice p, VkFormat f, VkImageType t,
   VkSampleCountFlagBits samples, VkImageUsageFlags usage, VkImageTiling tiling,
   uint32_t *n, VkSparseImageFormatProperties *out) { *n = 0; }

static VkResult d_CreateDevice(VkPhysicalDevice p, const VkDeviceCreateInfo *ci,
                               const VkAllocationCallbacks *a, VkDevice *out) {
   if (a || ci->queueCreateInfoCount != 1 || ci->pQueueCreateInfos[0].queueFamilyIndex ||
       ci->pQueueCreateInfos[0].queueCount != 1 || ci->pQueueCreateInfos[0].flags)
      return VK_ERROR_INITIALIZATION_FAILED;
   if (ci->enabledExtensionCount) return VK_ERROR_EXTENSION_NOT_PRESENT;
   const VkPhysicalDeviceFeatures empty = {0};
   if (ci->pEnabledFeatures && memcmp(ci->pEnabledFeatures, &empty, sizeof empty))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   VkDevice d = calloc(1, sizeof *d);
   if (!d) return VK_ERROR_OUT_OF_HOST_MEMORY;
   set_loader_magic_value(d);
   set_loader_magic_value(&d->queue);
   d->queue.dev = d;
   d->gpu = open_render(ARENA);
   if (!d->gpu) {
      free(d);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   *out = d;
   return VK_SUCCESS;
}
static void d_DestroyDevice(VkDevice d, const VkAllocationCallbacks *a) {
   if (!d) return;
   fprintf(stderr, "gpup-vk completed GPU batches=%llu\n",
           (unsigned long long)gpup_transfer_completed(d->gpu));
   gpup_3d_close(d->gpu);
   free(d);
}
static void d_GetDeviceQueue(VkDevice d, uint32_t family, uint32_t idx, VkQueue *out) {
   *out = family || idx ? NULL : &d->queue;
}
static VkResult d_AllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ci,
                                 const VkAllocationCallbacks *a, VkDeviceMemory *out) {
   if (a || ci->memoryTypeIndex || !ci->allocationSize || ci->allocationSize > MAX_RESOURCE)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   // Contiguous 1 MiB spans. Keep the whole device arena resident and
   // reject allocation requests that cannot fit without compaction.
   unsigned n=(ci->allocationSize+SLOT_BYTES-1)/SLOT_BYTES;
   uint32_t mask=(1u<<n)-1;
   unsigned i=0;
   while (i<=SLOT_COUNT-n && (d->occupied & (mask<<i))) i++;
   if (i>SLOT_COUNT-n) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   VkDeviceMemory m = calloc(1, sizeof *m);
   if (!m) return VK_ERROR_OUT_OF_HOST_MEMORY;
   d->occupied |= mask << i;
   *m = (struct VkDeviceMemory_T){.dev = d, .base = i * SLOT_BYTES, .size = ci->allocationSize, .slots = mask << i};
   *out = m;
   return VK_SUCCESS;
}
static void d_FreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
   if (!m) return;
   d->occupied &= ~m->slots;
   free(m);
}
static VkResult d_MapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size,
                            VkMemoryMapFlags flags, void **out) {
   if (m->dev != d || m->mapped || flags || off >= m->size ||
       (size != VK_WHOLE_SIZE && size > m->size - off)) return VK_ERROR_MEMORY_MAP_FAILED;
   *out = gpup_transfer_base(d->gpu) + m->base + off;
   m->mapped = true;
   return VK_SUCCESS;
}
static void d_UnmapMemory(VkDevice d, VkDeviceMemory m) { m->mapped = false; }
static VkResult d_CreateBuffer(VkDevice d, const VkBufferCreateInfo *ci,
                               const VkAllocationCallbacks *a, VkBuffer *out) {
   if (a || ci->flags || !ci->size || ci->size > MAX_RESOURCE ||
       ci->usage & ~(VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   *out = calloc(1, sizeof **out);
   if (!*out) return VK_ERROR_OUT_OF_HOST_MEMORY;
   **out = (struct VkBuffer_T){.dev = d, .size = ci->size, .usage = ci->usage};
   return VK_SUCCESS;
}
static void d_DestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { free(b); }
static void d_GetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *out) {
   *out = (VkMemoryRequirements){.size = b->size, .alignment = 64, .memoryTypeBits = 1};
}
static VkResult d_BindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
   if (b->dev != d || m->dev != d || b->mem || off % 64 || off > m->size || b->size > m->size - off)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   b->mem = m;
   b->offset = m->base + off;
   return VK_SUCCESS;
}

static VkResult d_CreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo *ci,
                                    const VkAllocationCallbacks *a, VkCommandPool *out) {
   if (a || ci->queueFamilyIndex || ci->flags) return VK_ERROR_FEATURE_NOT_PRESENT;
   *out = calloc(1, sizeof **out);
   if (!*out) return VK_ERROR_OUT_OF_HOST_MEMORY;
   (*out)->dev = d;
   return VK_SUCCESS;
}
static void d_FreeCommandBuffers(VkDevice d, VkCommandPool pool, uint32_t n, const VkCommandBuffer *cmds) {
   for (unsigned i = 0; i < n; i++) {
      VkCommandBuffer *link = &pool->head;
      while (*link && *link != cmds[i]) link = &(*link)->next;
      if (*link) {
         VkCommandBuffer old = *link;
         *link = old->next;
         free(old);
      }
   }
}
static void d_DestroyCommandPool(VkDevice d, VkCommandPool pool, const VkAllocationCallbacks *a) {
   if (!pool) return;
   while (pool->head) d_FreeCommandBuffers(d, pool, 1, &pool->head);
   free(pool);
}
static VkResult d_AllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *ci,
                                         VkCommandBuffer *out) {
   VkCommandPool pool = ci->commandPool;
   if (pool->dev != d || ci->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   for (unsigned i = 0; i < ci->commandBufferCount; i++) {
      VkCommandBuffer cmd = calloc(1, sizeof *cmd);
      if (!cmd) {
         d_FreeCommandBuffers(d, pool, i, out);
         memset(out, 0, ci->commandBufferCount * sizeof *out);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }
      set_loader_magic_value(cmd);
      cmd->pool = pool;
      cmd->next = pool->head;
      pool->head = out[i] = cmd;
   }
   return VK_SUCCESS;
}
static VkResult d_BeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *ci) {
   if (cmd->state != INITIAL || ci->flags) return VK_ERROR_FEATURE_NOT_PRESENT;
   cmd->state = RECORDING;
   return VK_SUCCESS;
}
static void d_CmdCopyBuffer(VkCommandBuffer cmd, VkBuffer src, VkBuffer dst,
                            uint32_t n, const VkBufferCopy *copies) {
   if (cmd->state != RECORDING || n > MAX_COPIES - cmd->count || !src->mem || !dst->mem ||
       src->dev != cmd->pool->dev || dst->dev != cmd->pool->dev ||
       !(src->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) || !(dst->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
      cmd->state = INVALID;
      return;
   }
   for (unsigned i = 0; i < n; i++) {
      VkDeviceSize from = copies[i].srcOffset, to = copies[i].dstOffset, size = copies[i].size;
      if (!size || ((from | to | size) & 63) || from > src->size || size > src->size - from ||
          to > dst->size || size > dst->size - to) {
         cmd->state = INVALID;
         return;
      }
      cmd->copies[cmd->count++] = (struct copy){.src=src->offset + from, .dst=dst->offset + to, .size=size};
   }
}
static VkResult d_EndCommandBuffer(VkCommandBuffer cmd) {
   if (cmd->state != RECORDING) return VK_ERROR_FEATURE_NOT_PRESENT;
   cmd->state = EXECUTABLE;
   return VK_SUCCESS;
}
static VkResult d_QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *infos, VkFence fence) {
   if (fence && d_GetFenceStatus(q->dev, fence) == VK_SUCCESS) return VK_ERROR_INITIALIZATION_FAILED;
   if (q->dev->lost) return VK_ERROR_DEVICE_LOST;
   for (unsigned i = 0; i < n; i++) {
      if (infos[i].waitSemaphoreCount || infos[i].signalSemaphoreCount || infos[i].pNext)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      for (unsigned j = 0; j < infos[i].commandBufferCount; j++) {
         VkCommandBuffer cmd = infos[i].pCommandBuffers[j];
         if (cmd->state != EXECUTABLE || cmd->pool->dev != q->dev)
            return VK_ERROR_INITIALIZATION_FAILED;
         for (unsigned k = 0; k < cmd->count; k++) {
            struct copy op = cmd->copies[k];
            if (op.kind == TRANSITION) {
               if (op.before != VK_IMAGE_LAYOUT_UNDEFINED && op.target->layout != op.before)
                  return VK_ERROR_INITIALIZATION_FAILED;
               op.target->layout = op.after;
               continue;
            }
            if ((op.source && op.source->layout != op.before) || (op.target && op.target->layout != op.after))
               return VK_ERROR_INITIALIZATION_FAILED;
            int rc = op.kind == DRAW ? gpup_draw_rect(q->dev->gpu, &op.rect) :
                                       gpup_transfer(q->dev->gpu, op.src, op.dst, op.size);
            if (rc) {
               q->dev->lost = true;
               return VK_ERROR_DEVICE_LOST;
            }
         }
      }
   }
   if (fence && eventfd_write(fence->fd, 1)) {
      q->dev->lost = true;
      return VK_ERROR_DEVICE_LOST;
   }
   return VK_SUCCESS;
}
static VkResult d_DeviceWaitIdle(VkDevice d) { return d->lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS; }
static VkResult d_QueueWaitIdle(VkQueue q) { return d_DeviceWaitIdle(q->dev); }

#define ENTRY(fn) do { if (strcmp(name, "vk" #fn) == 0) { \
   PFN_vk##fn typed = d_##fn; return (PFN_vkVoidFunction)typed; } } while (0)
static PFN_vkVoidFunction d_GetDeviceProcAddr(VkDevice d, const char *name) {
   ENTRY(GetDeviceProcAddr); ENTRY(DestroyDevice); ENTRY(GetDeviceQueue);
   ENTRY(CreateBuffer); ENTRY(DestroyBuffer); ENTRY(GetBufferMemoryRequirements);
   ENTRY(AllocateMemory); ENTRY(FreeMemory); ENTRY(MapMemory); ENTRY(UnmapMemory);
   ENTRY(BindBufferMemory); ENTRY(CreateCommandPool); ENTRY(DestroyCommandPool);
   ENTRY(AllocateCommandBuffers); ENTRY(FreeCommandBuffers); ENTRY(BeginCommandBuffer);
   ENTRY(CmdCopyBuffer); ENTRY(EndCommandBuffer); ENTRY(QueueSubmit);
   ENTRY(CreateImage); ENTRY(DestroyImage); ENTRY(GetImageMemoryRequirements); ENTRY(BindImageMemory);
   ENTRY(CmdPipelineBarrier); ENTRY(CmdClearColorImage); ENTRY(CmdBlitImage); ENTRY(CmdCopyImageToBuffer);
   ENTRY(CmdCopyBufferToImage); ENTRY(CmdCopyImage);
   ENTRY(CreateFence); ENTRY(DestroyFence); ENTRY(ResetFences); ENTRY(GetFenceStatus); ENTRY(WaitForFences);
   ENTRY(QueueWaitIdle); ENTRY(DeviceWaitIdle);
   return NULL;
}
VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version) {
   if (*version < 2) return VK_ERROR_INCOMPATIBLE_DRIVER;
   if (*version > 5) *version = 5;
   return VK_SUCCESS;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance i, const char *name) {
   return NULL;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance i, const char *name) {
   ENTRY(CreateInstance); ENTRY(EnumerateInstanceExtensionProperties);
   if (!i) return NULL;
   ENTRY(DestroyInstance); ENTRY(EnumeratePhysicalDevices);
   ENTRY(GetPhysicalDeviceFeatures); ENTRY(GetPhysicalDeviceFormatProperties);
   ENTRY(GetPhysicalDeviceImageFormatProperties); ENTRY(GetPhysicalDeviceProperties);
   ENTRY(GetPhysicalDeviceQueueFamilyProperties); ENTRY(GetPhysicalDeviceMemoryProperties);
   ENTRY(GetPhysicalDeviceSparseImageFormatProperties); ENTRY(EnumerateDeviceExtensionProperties);
   ENTRY(CreateDevice);
   return d_GetDeviceProcAddr(NULL, name);
}
