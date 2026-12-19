// SPDX-License-Identifier: MIT
// Run with only the candidate GPU-P ICD selected. No window system required.
#include <inttypes.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "../../kernel/gpup/intel_devices.h"

#define VK(expr) do { VkResult result = (expr); if (result != VK_SUCCESS) { \
   fprintf(stderr, "%s returned %d\n", #expr, result); return 1; } } while (0)
#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 2; } } while (0)
#define TYPE(t) .sType=VK_STRUCTURE_TYPE_##t

/* Exercise the new allocation limit against real shmem pages. Opt in on an
 * idle guest with at least 1.5 GiB free. Use the first, middle and last
 * cache lines, without pumping a GiB of data through the render engine. */
static int large_buffer(VkPhysicalDevice pd, VkDevice dev, VkQueue q, VkCommandPool pool)
{
   const VkDeviceSize bytes = 1ull << 30;
   const VkDeviceSize offsets[] = {0, bytes / 2, bytes - 64};
   const uint32_t patterns[] = {0x10203040, 0x44332211, 0x8468ace0};
   VkBufferCreateInfo bi = {TYPE(BUFFER_CREATE_INFO), .size = bytes,
                            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
   VkBuffer buf;
   VK(vkCreateBuffer(dev, &bi, NULL, &buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, buf, &req);
   REQUIRE(req.size == bytes);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
   unsigned i;
   for (i = 0; i < mp.memoryTypeCount; i++)
      if ((req.memoryTypeBits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & wanted) == wanted)
         break;
   REQUIRE(i < mp.memoryTypeCount);
   VkMemoryAllocateInfo ai = {TYPE(MEMORY_ALLOCATE_INFO), .allocationSize = bytes,
                              .memoryTypeIndex = i};
   VkDeviceMemory mem;
   VK(vkAllocateMemory(dev, &ai, NULL, &mem));
   VK(vkBindBufferMemory(dev, buf, mem, 0));
   PFN_vkMapMemory2 map = (PFN_vkMapMemory2)vkGetDeviceProcAddr(dev, "vkMapMemory2");
   PFN_vkUnmapMemory2 unmap = (PFN_vkUnmapMemory2)vkGetDeviceProcAddr(dev, "vkUnmapMemory2");
   REQUIRE(map && unmap);
   VkMemoryMapInfo mi = {TYPE(MEMORY_MAP_INFO), .memory = mem, .size = bytes};
   void *ptr = NULL;
   VK(map(dev, &mi, &ptr));
   REQUIRE(ptr);
   VkCommandBufferAllocateInfo ci = {TYPE(COMMAND_BUFFER_ALLOCATE_INFO),
      .commandPool = pool, .commandBufferCount = 1};
   VkCommandBuffer cmd;
   VK(vkAllocateCommandBuffers(dev, &ci, &cmd));
   VkCommandBufferBeginInfo begin = {TYPE(COMMAND_BUFFER_BEGIN_INFO)};
   VK(vkBeginCommandBuffer(cmd, &begin));
   for (i = 0; i < 3; i++) {
      memset((char *)ptr + offsets[i], 0, 64);
      vkCmdFillBuffer(cmd, buf, offsets[i], 64, patterns[i]);
   }
   VkMemoryBarrier barrier = {TYPE(MEMORY_BARRIER), .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                        0, 1, &barrier, 0, NULL, 0, NULL);
   VK(vkEndCommandBuffer(cmd));
   VkSubmitInfo submit = {TYPE(SUBMIT_INFO), .commandBufferCount = 1, .pCommandBuffers = &cmd};
   VK(vkQueueSubmit(q, 1, &submit, VK_NULL_HANDLE));
   VK(vkQueueWaitIdle(q));
   for (i = 0; i < 3; i++)
      for (int j = 0; j < 16; j++)
         REQUIRE(((uint32_t *)((char *)ptr + offsets[i]))[j] == patterns[i]);
   VkMemoryUnmapInfo ui = {TYPE(MEMORY_UNMAP_INFO), .memory = mem};
   VK(unmap(dev, &ui));
   vkFreeCommandBuffers(dev, pool, 1, &cmd);
   vkDestroyBuffer(dev, buf, NULL);
   vkFreeMemory(dev, mem, NULL);
   puts("1 GiB GPU fill/map2: head, middle and last cache line verified");
   return 0;
}

int main(int argc, char **argv) {
   int core14 = argc > 1 && !strcmp(argv[1], "--core14");
   int core13 = core14 || (argc > 1 && !strcmp(argv[1], "--core13"));
   int large = argc > 3 && !strcmp(argv[3], "--large");
   REQUIRE(!large || core14);
   unsigned loops = argc > 2 ? strtoul(argv[2], NULL, 10) : 16;
   REQUIRE(loops && loops <= 1000000);
   VkApplicationInfo app = {TYPE(APPLICATION_INFO), .apiVersion=core14 ? VK_API_VERSION_1_4 : core13 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2};
   VkInstanceCreateInfo ici = {TYPE(INSTANCE_CREATE_INFO), .pApplicationInfo=&app};
   VkInstance instance;
   VK(vkCreateInstance(&ici, NULL, &instance));
   uint32_t n = 1;
   VkPhysicalDevice pd;
   VK(vkEnumeratePhysicalDevices(instance, &n, &pd));
   REQUIRE(n == 1);
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   REQUIRE(props.apiVersion >= VK_API_VERSION_1_2 && props.vendorID == 0x8086 &&
           gpup_profile_for(props.vendorID, props.deviceID) && strstr(props.deviceName, "GPU-P"));
   REQUIRE(!core13 || props.apiVersion >= VK_API_VERSION_1_3);
   REQUIRE(!core14 || props.apiVersion >= VK_API_VERSION_1_4);
   VkPhysicalDeviceVulkan14Features f14 = {TYPE(PHYSICAL_DEVICE_VULKAN_1_4_FEATURES)};
   VkPhysicalDeviceVulkan12Features f = {TYPE(PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)};
   VkPhysicalDeviceFeatures2 features = {TYPE(PHYSICAL_DEVICE_FEATURES_2), .pNext=&f};
   if (core14) f.pNext = &f14;
   vkGetPhysicalDeviceFeatures2(pd,&features);
   if (core14) {
      REQUIRE(f14.globalPriorityQuery && f14.shaderSubgroupRotate &&
              f14.shaderSubgroupRotateClustered && f14.shaderFloatControls2 &&
              f14.shaderExpectAssume && f14.bresenhamLines && f14.indexTypeUint8 &&
              f14.vertexAttributeInstanceRateDivisor && f14.maintenance5 && f14.maintenance6 &&
              f14.pushDescriptor && f14.dynamicRenderingLocalRead && f14.pipelineRobustness &&
              f14.hostImageCopy);
      VkPhysicalDeviceVulkan11Properties p11 = {TYPE(PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES)};
      VkPhysicalDeviceVulkan13Properties p13 = {TYPE(PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES)};
      VkPhysicalDeviceProperties2 p2 = {TYPE(PHYSICAL_DEVICE_PROPERTIES_2), .pNext = &p11};
      p11.pNext = &p13;
      vkGetPhysicalDeviceProperties2(pd, &p2);
      REQUIRE(p11.maxMemoryAllocationSize >= (1ull << 30) && p13.maxBufferSize >= (1ull << 30));
      VkQueueFamilyGlobalPriorityProperties prio = {TYPE(QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES)};
      VkQueueFamilyProperties2 family2 = {TYPE(QUEUE_FAMILY_PROPERTIES_2), .pNext = &prio};
      uint32_t families = 1;
      vkGetPhysicalDeviceQueueFamilyProperties2(pd, &families, &family2);
      REQUIRE(families == 1 && prio.priorityCount == 2 &&
              prio.priorities[0] == VK_QUEUE_GLOBAL_PRIORITY_LOW &&
              prio.priorities[1] == VK_QUEUE_GLOBAL_PRIORITY_MEDIUM);
   }
   REQUIRE(f.subgroupBroadcastDynamicId && f.imagelessFramebuffer && f.uniformBufferStandardLayout &&
           f.shaderSubgroupExtendedTypes && f.separateDepthStencilLayouts && f.hostQueryReset &&
           f.timelineSemaphore && f.samplerMirrorClampToEdge && f.drawIndirectCount);
   VkPhysicalDeviceExternalBufferInfo ext = {TYPE(PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO),
      .usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      .handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
   VkExternalBufferProperties caps = {TYPE(EXTERNAL_BUFFER_PROPERTIES)};
   vkGetPhysicalDeviceExternalBufferProperties(pd, &ext, &caps);
   REQUIRE(caps.externalMemoryProperties.externalMemoryFeatures == 0);
   VkQueueFamilyProperties families[8];
   n = 8;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, families);
   REQUIRE(n && families[0].timestampValidBits && (families[0].queueFlags & VK_QUEUE_GRAPHICS_BIT));
   float priority = 1;
   VkDeviceQueueCreateInfo family = {TYPE(DEVICE_QUEUE_CREATE_INFO), .queueCount=1,
      .pQueuePriorities=&priority};
   VkPhysicalDeviceVulkan12Features on = {TYPE(PHYSICAL_DEVICE_VULKAN_1_2_FEATURES),
      .timelineSemaphore=VK_TRUE, .hostQueryReset=VK_TRUE};
   VkPhysicalDeviceVulkan13Features extra = {TYPE(PHYSICAL_DEVICE_VULKAN_1_3_FEATURES),
      .dynamicRendering=VK_TRUE,.synchronization2=VK_TRUE};
   if (core13) on.pNext=&extra;
   VkDeviceQueueGlobalPriorityCreateInfo request = {TYPE(DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO)};
   if (core14) {
      extra.pNext = &f14;
      family.pNext = &request;
   }
   VkDeviceCreateInfo dci = {TYPE(DEVICE_CREATE_INFO), .pNext=&on,
      .queueCreateInfoCount=1, .pQueueCreateInfos=&family};
   VkDevice dev;
   if (core14) {
      request.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH;
      REQUIRE(vkCreateDevice(pd, &dci, NULL, &dev) == VK_ERROR_INITIALIZATION_FAILED);
      request.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW;
   }
   VK(vkCreateDevice(pd,&dci,NULL,&dev));
   VkQueue q;
   vkGetDeviceQueue(dev,0,0,&q);
   VkSemaphoreTypeCreateInfo type = {TYPE(SEMAPHORE_TYPE_CREATE_INFO),
      .semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE, .initialValue=0};
   VkSemaphoreCreateInfo sci = {TYPE(SEMAPHORE_CREATE_INFO), .pNext=&type};
   VkSemaphore sem;
   VK(vkCreateSemaphore(dev,&sci,NULL,&sem));
   VkQueryPoolCreateInfo qc = {TYPE(QUERY_POOL_CREATE_INFO),
      .queryType=VK_QUERY_TYPE_TIMESTAMP,.queryCount=2};
   VkQueryPool query;
   VK(vkCreateQueryPool(dev,&qc,NULL,&query));
   VkCommandPoolCreateInfo pc = {TYPE(COMMAND_POOL_CREATE_INFO)};
   VkCommandPool pool;
   VK(vkCreateCommandPool(dev,&pc,NULL,&pool));
   VkCommandBufferAllocateInfo alloc = {TYPE(COMMAND_BUFFER_ALLOCATE_INFO),
      .commandPool=pool,.commandBufferCount=1};
   VkCommandBuffer cmd;
   VK(vkAllocateCommandBuffers(dev,&alloc,&cmd));
   VkCommandBufferBeginInfo begin = {TYPE(COMMAND_BUFFER_BEGIN_INFO)};
   VK(vkBeginCommandBuffer(cmd,&begin));
   vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,query,0);
   if (core13) {
      VkRenderingInfo draw={TYPE(RENDERING_INFO),.layerCount=1,.renderArea.extent={16,16}};
      vkCmdBeginRendering(cmd,&draw);
      vkCmdEndRendering(cmd);
      vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,query,1);
   } else vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,query,1);
   VK(vkEndCommandBuffer(cmd));
   uint64_t last=0;
   for (unsigned i=0;i<loops;i++) {
      uint64_t from=2*i+1, to=from+1;
      VkSemaphoreWaitInfo wait = {TYPE(SEMAPHORE_WAIT_INFO),.semaphoreCount=1,
         .pSemaphores=&sem,.pValues=&to};
      REQUIRE(vkWaitSemaphores(dev,&wait,0)==VK_TIMEOUT);
      VkSemaphoreSignalInfo signal = {TYPE(SEMAPHORE_SIGNAL_INFO),.semaphore=sem,.value=from};
      VK(vkSignalSemaphore(dev,&signal));
      vkResetQueryPool(dev,query,0,2);
      VkTimelineSemaphoreSubmitInfo values = {TYPE(TIMELINE_SEMAPHORE_SUBMIT_INFO),
         .waitSemaphoreValueCount=1,.pWaitSemaphoreValues=&from,
         .signalSemaphoreValueCount=1,.pSignalSemaphoreValues=&to};
      VkPipelineStageFlags stage=VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
      VkSubmitInfo submit = {TYPE(SUBMIT_INFO),.pNext=&values,
         .waitSemaphoreCount=1,.pWaitSemaphores=&sem,.pWaitDstStageMask=&stage,
         .commandBufferCount=1,.pCommandBuffers=&cmd,
         .signalSemaphoreCount=1,.pSignalSemaphores=&sem};
      if (core13) {
         VkCommandBufferSubmitInfo cb={TYPE(COMMAND_BUFFER_SUBMIT_INFO),.commandBuffer=cmd};
         VkSemaphoreSubmitInfo in={TYPE(SEMAPHORE_SUBMIT_INFO),.semaphore=sem,.value=from,
            .stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
         VkSemaphoreSubmitInfo out=in;
         out.value=to;
         VkSubmitInfo2 s={TYPE(SUBMIT_INFO_2),.commandBufferInfoCount=1,.pCommandBufferInfos=&cb,
            .waitSemaphoreInfoCount=1,.pWaitSemaphoreInfos=&in,
            .signalSemaphoreInfoCount=1,.pSignalSemaphoreInfos=&out};
         VK(vkQueueSubmit2(q,1,&s,VK_NULL_HANDLE));
      } else VK(vkQueueSubmit(q,1,&submit,VK_NULL_HANDLE));
      VK(vkWaitSemaphores(dev,&wait,5000000000ull));
      VK(vkGetSemaphoreCounterValue(dev,sem,&last));
      REQUIRE(last==to);
      uint64_t ts[2];
      VK(vkGetQueryPoolResults(dev,query,0,2,sizeof ts,ts,sizeof ts[0],VK_QUERY_RESULT_64_BIT));
      REQUIRE(ts[0] && ts[1]>=ts[0]);
   }
   VK(vkDeviceWaitIdle(dev));
   if (large) REQUIRE(large_buffer(pd, dev, q, pool) == 0);
   vkDestroyCommandPool(dev,pool,NULL);
   vkDestroyQueryPool(dev,query,NULL);
   vkDestroySemaphore(dev,sem,NULL);
   vkDestroyDevice(dev,NULL);
   vkDestroyInstance(instance,NULL);
   printf("Vulkan 1.%d timeline=%" PRIu64 " timestamp pairs=%u host-pointer import disabled\n",core14?4:core13?3:2,last,loops);
   return 0;
}
