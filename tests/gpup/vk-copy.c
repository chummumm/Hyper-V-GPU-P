// SPDX-License-Identifier: MIT
// Link only against the OS Vulkan loader. Require the private transfer probe.
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define CALL(fn) do { VkResult rc = (fn); if (rc != VK_SUCCESS) { \
   fprintf(stderr, "%s failed (%d)\n", #fn, rc); exit(1); } } while (0)
enum { CAPACITY = 8 << 20 };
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
   if (prop.vendorID != 0x8086 || prop.deviceID != 0x7d67 || !strstr(prop.deviceName, "offscreen probe"))
      return 3;
   VkQueueFamilyProperties family;
   vkGetPhysicalDeviceQueueFamilyProperties(p, &n, &family);
   if (n != 1 || family.queueFlags != (VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT) || family.queueCount != 1)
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
   const VkBufferCopy tests[] = {{0,0,64}, {64,128,4352}, {4096,65536,49152}, {0,0,1<<20}, {0,0,CAPACITY}};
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
   VkImage im[2];
   VkDeviceMemory mem[2];
   VkExtent3D dim[2] = {{93,53,1},{320,180,1}};
   VkImageSubresourceRange range = {.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT,.levelCount=1,.layerCount=1};
   VkImageSubresourceLayers layers = {.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT,.layerCount=1};
   VkImageMemoryBarrier barriers[2] = {0};
   for (unsigned i=0; i<2; i++) {
      VkImageCreateInfo ic = {.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType=VK_IMAGE_TYPE_2D,
          .format=VK_FORMAT_B8G8R8A8_UNORM, .extent=dim[i], .mipLevels=1, .arrayLayers=1,
          .samples=VK_SAMPLE_COUNT_1_BIT, .tiling=VK_IMAGE_TILING_OPTIMAL,
          .usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
      CALL(vkCreateImage(dev,&ic,NULL,&im[i]));
      VkMemoryRequirements req;
      vkGetImageMemoryRequirements(dev,im[i],&req);
      VkMemoryAllocateInfo mc = {.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=req.size};
      CALL(vkAllocateMemory(dev,&mc,NULL,&mem[i]));
      CALL(vkBindImageMemory(dev,im[i],mem[i],0));
      barriers[i]=(VkImageMemoryBarrier){.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .newLayout=VK_IMAGE_LAYOUT_GENERAL,.image=im[i],.subresourceRange=range,
         .dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED};
   }
   VkFence fence;
   VkFenceCreateInfo fc={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   CALL(vkCreateFence(dev,&fc,NULL,&fence));
   for (int pass=0; pass<8; pass++) {
      if (vkGetFenceStatus(dev,fence)!=VK_NOT_READY || vkWaitForFences(dev,1,&fence,1,0)!=VK_TIMEOUT)
         return 8;
      VkCommandBufferAllocateInfo ac={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool=pool,.commandBufferCount=1};
      VkCommandBuffer cmd;
      CALL(vkAllocateCommandBuffers(dev,&ac,&cmd));
      VkCommandBufferBeginInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      CALL(vkBeginCommandBuffer(cmd,&bi));
      vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0,0,NULL,0,NULL,2,barriers);
      VkClearColorValue color[2]={{{1,pass%2,0,1}},{{0,0,1,1}}};
      for (unsigned i=0; i<2; i++)
         vkCmdClearColorImage(cmd,im[i],VK_IMAGE_LAYOUT_GENERAL,&color[i],1,&range);
      VkImageMemoryBarrier ready[2]={barriers[0],barriers[1]};
      for (unsigned i=0; i<2; i++) {
         ready[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
         ready[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
         ready[i].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
      }
      vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0,0,NULL,0,NULL,2,ready);
      // Mark an off-centre region of the source with the background color.
      // Checking a solid source alone cannot detect flipped or unscaled UVs.
      VkImageBlit patch={.srcSubresource=layers,.dstSubresource=layers,.srcOffsets={{0,0,0},{320,180,1}},
                         .dstOffsets={{19,11,0},{67,39,1}}};
      vkCmdBlitImage(cmd,im[1],VK_IMAGE_LAYOUT_GENERAL,im[0],VK_IMAGE_LAYOUT_GENERAL,1,&patch,VK_FILTER_NEAREST);
      ready[1].srcAccessMask |= VK_ACCESS_TRANSFER_READ_BIT;
      vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0,0,NULL,0,NULL,2,ready);
      int x0=5+pass*11, y0=10+pass, x1=280-pass*5, y1=158+pass;
      VkImageBlit blit={.srcSubresource=layers,.dstSubresource=layers,.srcOffsets={{0,0,0},{93,53,1}},
                        .dstOffsets={{x0,y0,0},{x1,y1,1}}};
      vkCmdBlitImage(cmd,im[0],VK_IMAGE_LAYOUT_GENERAL,im[1],VK_IMAGE_LAYOUT_GENERAL,1,&blit,VK_FILTER_NEAREST);
      vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0,0,NULL,0,NULL,1,ready+1);
      VkBufferImageCopy cp={.imageSubresource=layers,.imageExtent=dim[1]};
      vkCmdCopyImageToBuffer(cmd,im[1],VK_IMAGE_LAYOUT_GENERAL,buffer[1],1,&cp);
      CALL(vkEndCommandBuffer(cmd));
      VkSubmitInfo info={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
      memset(ptr[1],0x9d,CAPACITY);
      CALL(vkQueueSubmit(q,1,&info,fence));
      CALL(vkWaitForFences(dev,1,&fence,1,2000000000ull));
      CALL(vkGetFenceStatus(dev,fence));
      for (int j=0; j<CAPACITY/4; j++) {
         int x=j%320, y=j/320;
         uint32_t actual=((uint32_t *)ptr[1])[j];
         uint32_t expected=y>=180 ? 0x9d9d9d9d : x>=x0 && y>=y0 && x<x1 && y<y1 ?
                           (pass%2 ? 0xffffff00 : 0xffff0000) : 0xff0000ff;
         if (x>=x0 && y>=y0 && x<x1 && y<y1) {
            int sx=(2*(x-x0)+1)*93/(2*(x1-x0));
            int sy=(2*(y-y0)+1)*53/(2*(y1-y0));
            if (sx>=19 && sx<67 && sy>=11 && sy<39)
               expected=0xff0000ff;
         }
         if (actual!=expected) {
            fprintf(stderr,"pass=%d pos=%d,%d expected=%08x actual=%08x\n",pass,x,y,expected,actual);
            return 9;
         }
      }
      CALL(vkResetFences(dev,1,&fence));
      vkFreeCommandBuffers(dev,pool,1,&cmd);
   }
   puts("offscreen BGRA 320x180 scaled patterns=8 pixels=460800 guards+fences exact");
   vkDestroyFence(dev,fence,NULL);
   for (unsigned i=0; i<2; i++) {
      vkDestroyImage(dev,im[i],NULL);
      vkFreeMemory(dev,mem[i],NULL);
   }
   const VkExtent3D sizes[]={{93,53,1},{854,480,1},{1366,768,1},{1920,1080,1}};
   for (unsigned pass=0;pass<sizeof sizes/sizeof *sizes;pass++) {
      VkExtent3D d=sizes[pass];
      unsigned row=(d.width+15)&~15u;
      for (unsigned i=0;i<2;i++) {
         VkImageCreateInfo ic={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,
            .format=VK_FORMAT_B8G8R8A8_UNORM,.extent=d,.mipLevels=1,.arrayLayers=1,
            .samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,
            .usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT};
         CALL(vkCreateImage(dev,&ic,NULL,&im[i]));
         VkMemoryRequirements req;
         vkGetImageMemoryRequirements(dev,im[i],&req);
         VkMemoryAllocateInfo mc={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=req.size};
         CALL(vkAllocateMemory(dev,&mc,NULL,&mem[i]));
         CALL(vkBindImageMemory(dev,im[i],mem[i],0));
         barriers[i].image=im[i];
      }
      VkCommandBufferAllocateInfo ac={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool=pool,.commandBufferCount=1};
      VkCommandBuffer cmd;
      CALL(vkAllocateCommandBuffers(dev,&ac,&cmd));
      VkCommandBufferBeginInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      CALL(vkBeginCommandBuffer(cmd,&bi));
      vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0,0,NULL,0,NULL,2,barriers);
      VkBufferImageCopy cp={.imageSubresource=layers,.imageExtent=d,.bufferOffset=128,.bufferRowLength=row};
      vkCmdCopyBufferToImage(cmd,buffer[0],im[0],VK_IMAGE_LAYOUT_GENERAL,1,&cp);
      VkImageCopy copy={.srcSubresource=layers,.dstSubresource=layers,.extent=d};
      for (unsigned i=0;i<2;i++) {
         VkImageMemoryBarrier ready=barriers[i];
         ready.oldLayout=ready.newLayout;
         ready.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
         ready.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
         vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0,0,NULL,0,NULL,1,&ready);
         if (!i) vkCmdCopyImage(cmd,im[0],VK_IMAGE_LAYOUT_GENERAL,im[1],VK_IMAGE_LAYOUT_GENERAL,1,&copy);
      }
      cp.bufferOffset=64;
      vkCmdCopyImageToBuffer(cmd,im[1],VK_IMAGE_LAYOUT_GENERAL,buffer[1],1,&cp);
      CALL(vkEndCommandBuffer(cmd));
      VkSubmitInfo info={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
      for (unsigned j=0;j<CAPACITY/4;j++) ((uint32_t*)ptr[0])[j]=j*0x1354abcdu+pass;
      memset(ptr[1],0x7a,CAPACITY);
      CALL(vkQueueSubmit(q,1,&info,VK_NULL_HANDLE));
      CALL(vkQueueWaitIdle(q));
      for (unsigned j=0;j<CAPACITY/4;j++) {
         unsigned pixel=j-16;
         uint32_t expected=pixel<row*d.height && pixel%row<d.width ?
            ((uint32_t*)ptr[0])[pixel+32]:0x7a7a7a7a;
         if (((uint32_t*)ptr[1])[j]!=expected) {
            fprintf(stderr,"round-trip pass=%u pixel=%u mismatch\n",pass,j);
            return 10;
         }
      }
      printf("BGRA upload+copy+download %ux%u row=%u guards+pixels exact\n",d.width,d.height,row);
      vkFreeCommandBuffers(dev,pool,1,&cmd);
      for (unsigned i=0;i<2;i++) {
         vkDestroyImage(dev,im[i],NULL);
         vkFreeMemory(dev,mem[i],NULL);
      }
   }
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
