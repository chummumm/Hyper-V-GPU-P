// SPDX-License-Identifier: MIT
// Run with only the candidate GPU-P ICD selected. No window system required.
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define VK(expr) do { VkResult result = (expr); if (result != VK_SUCCESS) { \
   fprintf(stderr, "%s returned %d\n", #expr, result); return 1; } } while (0)
#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 2; } } while (0)
#define TYPE(t) .sType=VK_STRUCTURE_TYPE_##t

int main(void) {
   VkApplicationInfo app = {TYPE(APPLICATION_INFO), .apiVersion=VK_API_VERSION_1_2};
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
           props.deviceID == 0x7d67 && strstr(props.deviceName, "GPU-P"));
   VkPhysicalDeviceVulkan12Features f = {TYPE(PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)};
   VkPhysicalDeviceFeatures2 features = {TYPE(PHYSICAL_DEVICE_FEATURES_2), .pNext=&f};
   vkGetPhysicalDeviceFeatures2(pd,&features);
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
   VkDeviceCreateInfo dci = {TYPE(DEVICE_CREATE_INFO), .pNext=&on,
      .queueCreateInfoCount=1, .pQueueCreateInfos=&family};
   VkDevice dev;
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
   vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,query,1);
   VK(vkEndCommandBuffer(cmd));
   uint64_t last=0;
   for (unsigned i=0;i<16;i++) {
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
      VK(vkQueueSubmit(q,1,&submit,VK_NULL_HANDLE));
      VK(vkWaitSemaphores(dev,&wait,5000000000ull));
      VK(vkGetSemaphoreCounterValue(dev,sem,&last));
      REQUIRE(last==to);
      uint64_t ts[2];
      VK(vkGetQueryPoolResults(dev,query,0,2,sizeof ts,ts,sizeof ts[0],VK_QUERY_RESULT_64_BIT));
      REQUIRE(ts[0] && ts[1]>=ts[0]);
   }
   VK(vkDeviceWaitIdle(dev));
   vkDestroyCommandPool(dev,pool,NULL);
   vkDestroyQueryPool(dev,query,NULL);
   vkDestroySemaphore(dev,sem,NULL);
   vkDestroyDevice(dev,NULL);
   vkDestroyInstance(instance,NULL);
   printf("Vulkan 1.2 timeline=%" PRIu64 " timestamp pairs=16 host-pointer import disabled\n",last);
   return 0;
}
