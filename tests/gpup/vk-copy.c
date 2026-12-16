// SPDX-License-Identifier: MIT
// Link only against the OS Vulkan loader. Require the private transfer probe.
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define CALL(fn) do { VkResult rc = (fn); if (rc != VK_SUCCESS) { \
   fprintf(stderr, "%s failed (%d)\n", #fn, rc); exit(1); } } while (0)
enum { CAPACITY = 1 << 20 };
int main(void) {
   setbuf(stdout, NULL);
   VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                            .pApplicationName = "gpup-transfer-test", .apiVersion = VK_API_VERSION_1_0};
   VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
   VkInstance instance;
   CALL(vkCreateInstance(&ci, NULL, &instance));
   uint32_t n = 1;
   VkPhysicalDevice p;
   CALL(vkEnumeratePhysicalDevices(instance, &n, &p));
   if (n != 1) return 2;
   VkPhysicalDeviceProperties prop;
   vkGetPhysicalDeviceProperties(p, &prop);
   printf("device %s\n", prop.deviceName);
   if (prop.vendorID != 0x8086 || prop.deviceID != 0x7d67 || !strstr(prop.deviceName, "copy queue only"))
      return 3;
   VkQueueFamilyProperties family;
   vkGetPhysicalDeviceQueueFamilyProperties(p, &n, &family);
   if (n != 1 || family.queueFlags != VK_QUEUE_TRANSFER_BIT || family.queueCount != 1)
      return 4;
   float priority = 1.0f;
   VkDeviceQueueCreateInfo qc = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                 .queueCount = 1, .pQueuePriorities = &priority};
   VkDeviceCreateInfo dc = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                            .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc};
   VkDevice dev;
   CALL(vkCreateDevice(p, &dc, NULL, &dev));
   VkQueue q;
   vkGetDeviceQueue(dev, 0, 0, &q);
   VkBuffer buffer[2];
   VkDeviceMemory memory[2];
   uint8_t *ptr[2];
   for (unsigned i = 0; i < 2; i++) {
      VkBufferCreateInfo bc = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .usage = i ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT, .size = CAPACITY};
      CALL(vkCreateBuffer(dev, &bc, NULL, &buffer[i]));
      VkMemoryRequirements req;
      vkGetBufferMemoryRequirements(dev, buffer[i], &req);
      if (req.memoryTypeBits != 1 || req.size != CAPACITY) return 5;
      VkMemoryAllocateInfo mc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size};
      CALL(vkAllocateMemory(dev, &mc, NULL, &memory[i]));
      CALL(vkBindBufferMemory(dev, buffer[i], memory[i], 0));
      void *mapped;
      CALL(vkMapMemory(dev, memory[i], 0, VK_WHOLE_SIZE, 0, &mapped));
      ptr[i] = mapped;
   }
   VkCommandPoolCreateInfo pc = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
   VkCommandPool pool;
   CALL(vkCreateCommandPool(dev, &pc, NULL, &pool));
   const VkBufferCopy tests[] = {{0,0,64}, {64,128,4352}, {4096,65536,49152}, {0,0,CAPACITY}};
   for (unsigned i = 0; i < sizeof tests/sizeof tests[0]; i++) {
      VkCommandBufferAllocateInfo ac = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .commandPool = pool, .commandBufferCount = 1};
      VkCommandBuffer cmd;
      CALL(vkAllocateCommandBuffers(dev, &ac, &cmd));
      VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      CALL(vkBeginCommandBuffer(cmd, &bi));
      vkCmdCopyBuffer(cmd, buffer[0], buffer[1], 1, tests+i);
      CALL(vkEndCommandBuffer(cmd));
      VkSubmitInfo info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
                           .pCommandBuffers = &cmd};
      for (unsigned pass = 0; pass < 4; pass++) {
         for (unsigned j = 0; j < CAPACITY; j++)
            ptr[0][j] = (j*131u + (j >> 9) + 59*pass + (j >> 16)) & 255;
         memset(ptr[1], 0x9d, CAPACITY);
         CALL(vkQueueSubmit(q, 1, &info, VK_NULL_HANDLE));
         CALL(vkQueueWaitIdle(q));
         for (unsigned j = 0; j < CAPACITY; j++) {
            unsigned dst = tests[i].dstOffset;
            uint8_t wanted = j >= dst && j < dst+tests[i].size ? ptr[0][tests[i].srcOffset+j-dst] : 0x9d;
            if (ptr[1][j] != wanted) {
               fprintf(stderr, "copy %u pass %u mismatch offset %u\n", i, pass, j);
               return 6;
            }
         }
      }
      printf("bytes=%lu repeats=4 guard+contents exact\n", (unsigned long)tests[i].size);
      vkFreeCommandBuffers(dev, pool, 1, &cmd);
   }
   CALL(vkDeviceWaitIdle(dev));
   vkDestroyCommandPool(dev, pool, NULL);
   for (unsigned i = 0; i < 2; i++) {
      vkUnmapMemory(dev, memory[i]);
      vkDestroyBuffer(dev, buffer[i], NULL);
      vkFreeMemory(dev, memory[i], NULL);
   }
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(instance, NULL);
   return 0;
}
