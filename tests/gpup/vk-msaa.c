// SPDX-License-Identifier: MIT
// Keep two VkDevices alive on the same physical GPU. Use the legacy EXT
// priority spelling on just one. Resolve odd-sized MSAA images and check
// both results after each pair of submissions. Inspect the real tiling
// separately with INTEL_DEBUG=bat,nocolor on platforms that use Tile64.
#include <stdbool.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define VK(expr) do { VkResult r = (expr); if (r != VK_SUCCESS) { \
   fprintf(stderr, "%s returned %d\n", #expr, r); exit(1); } } while (0)
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); exit(2); } } while (0)
#define TYPE(t) .sType = VK_STRUCTURE_TYPE_##t
static unsigned width = 509, height = 277;

static unsigned parse_count(const char *arg, unsigned minimum, unsigned maximum)
{
   char *end;
   unsigned long n = strtoul(arg, &end, 10);
   CHECK(end != arg && !*end && n >= minimum && n <= maximum);
   return (unsigned)n;
}

struct target {
   VkDevice d;
   VkQueue queue;
   VkImage image[2];
   VkImageView view[2];
   VkDeviceMemory backing[2], read_mem;
   VkBuffer buffer;
   VkCommandPool pool;
   VkCommandBuffer cmd;
   VkFence fence;
   VkRect2D rect;
   uint8_t *pixels;
   unsigned channel;
};
static const VkImageSubresourceRange color = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

static VkDeviceMemory allocate(VkPhysicalDevice pd, VkDevice d,
                               VkMemoryRequirements req, VkMemoryPropertyFlags flags)
{
   VkPhysicalDeviceMemoryProperties props;
   vkGetPhysicalDeviceMemoryProperties(pd, &props);
   for (unsigned i = 0; i < props.memoryTypeCount; i++) {
      if (!(req.memoryTypeBits & (1u << i)) || (props.memoryTypes[i].propertyFlags & flags) != flags)
         continue;
      VkMemoryAllocateInfo info = {TYPE(MEMORY_ALLOCATE_INFO),
         .allocationSize = req.size, .memoryTypeIndex = i};
      VkDeviceMemory memory;
      VK(vkAllocateMemory(d, &info, NULL, &memory));
      return memory;
   }
   fprintf(stderr, "no matching memory type\n");
   exit(1);
}

static void init(VkPhysicalDevice pd, struct target *t, bool low)
{
   float weight = 1.0f;
   const char *ext = VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME;
   VkDeviceQueueGlobalPriorityCreateInfoEXT legacy = {
      TYPE(DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_EXT),
      .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_EXT};
   VkDeviceQueueCreateInfo q = {TYPE(DEVICE_QUEUE_CREATE_INFO),
      .pNext = low ? &legacy : NULL, .queueCount = 1, .pQueuePriorities = &weight};
   VkPhysicalDeviceVulkan13Features f = {TYPE(PHYSICAL_DEVICE_VULKAN_1_3_FEATURES),
      .dynamicRendering = VK_TRUE};
   VkDeviceCreateInfo device = {TYPE(DEVICE_CREATE_INFO), .pNext = &f,
      .queueCreateInfoCount = 1, .pQueueCreateInfos = &q, .enabledExtensionCount = low,
      .ppEnabledExtensionNames = low ? &ext : NULL};
   VK(vkCreateDevice(pd, &device, NULL, &t->d));
   VkDevice d = t->d;
   vkGetDeviceQueue(d, 0, 0, &t->queue);
   for (int i = 0; i < 2; ++i) {
      VkImageCreateInfo info = {TYPE(IMAGE_CREATE_INFO), .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {width, height, 1}, .mipLevels = 1,
         .arrayLayers = 1, .samples = i ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                    (i ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0)};
      VK(vkCreateImage(d, &info, NULL, &t->image[i]));
      VkMemoryRequirements req;
      vkGetImageMemoryRequirements(d, t->image[i], &req);
      t->backing[i] = allocate(pd, d, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      VK(vkBindImageMemory(d, t->image[i], t->backing[i], 0));
      VkImageViewCreateInfo view = {TYPE(IMAGE_VIEW_CREATE_INFO), .image = t->image[i],
         .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = info.format, .subresourceRange = color};
      VK(vkCreateImageView(d, &view, NULL, &t->view[i]));
   }
   VkBufferCreateInfo buf = {TYPE(BUFFER_CREATE_INFO), .size = 4 * width * height,
                             .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
   VK(vkCreateBuffer(d, &buf, NULL, &t->buffer));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(d, t->buffer, &req);
   t->read_mem = allocate(pd, d, req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   VK(vkBindBufferMemory(d, t->buffer, t->read_mem, 0));
   void *mapped;
   VK(vkMapMemory(d, t->read_mem, 0, 4 * width * height, 0, &mapped));
   t->pixels = mapped;
   VkCommandPoolCreateInfo pool = {TYPE(COMMAND_POOL_CREATE_INFO)};
   VK(vkCreateCommandPool(d, &pool, NULL, &t->pool));
   VkCommandBufferAllocateInfo alloc = {TYPE(COMMAND_BUFFER_ALLOCATE_INFO),
      .commandPool = t->pool, .commandBufferCount = 1};
   VK(vkAllocateCommandBuffers(d, &alloc, &t->cmd));
   VkFenceCreateInfo fence = {TYPE(FENCE_CREATE_INFO)};
   VK(vkCreateFence(d, &fence, NULL, &t->fence));
}


static void submit(struct target *t, unsigned index)
{
   VK(vkResetCommandPool(t->d, t->pool, 0));
   VK(vkResetFences(t->d, 1, &t->fence));
   VkCommandBuffer cmd = t->cmd;
   VkCommandBufferBeginInfo begin = {TYPE(COMMAND_BUFFER_BEGIN_INFO)};
   VK(vkBeginCommandBuffer(cmd, &begin));
   VkImageMemoryBarrier barriers[2];
   for (int i = 0; i < 2; i++)
      barriers[i] = (VkImageMemoryBarrier){TYPE(IMAGE_MEMORY_BARRIER),
         .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = t->image[i], .subresourceRange = color};
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 2, barriers);
   VkRenderingAttachmentInfo attachment = {TYPE(RENDERING_ATTACHMENT_INFO),
      .imageView = t->view[0], .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT, .resolveImageView = t->view[1],
      .resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .clearValue.color.float32 = {0, 0, 0, 1}};
   VkRenderingInfo render = {TYPE(RENDERING_INFO), .layerCount = 1,
      .renderArea.extent = {width, height}, .colorAttachmentCount = 1, .pColorAttachments = &attachment};
   vkCmdBeginRendering(cmd, &render);
   t->channel = index % 3;
   t->rect = (VkRect2D){{(int)(13 * index % 127), (int)(33 * index % 63)},
                        {width - 127, height - 63}};
   VkClearAttachment clear = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .clearValue.color.float32 = {0, 0, 0, 1}};
   clear.clearValue.color.float32[t->channel] = 1;
   VkClearRect rect = {.rect = t->rect, .layerCount = 1};
   vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
   vkCmdEndRendering(cmd);
   barriers[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   barriers[1].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &barriers[1]);
   VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                             .imageExtent = {width, height, 1}};
   vkCmdCopyImageToBuffer(cmd, t->image[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->buffer, 1, &copy);
   VkMemoryBarrier host = {TYPE(MEMORY_BARRIER), .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                        0, 1, &host, 0, NULL, 0, NULL);
   VK(vkEndCommandBuffer(cmd));
   VkSubmitInfo work = {TYPE(SUBMIT_INFO), .commandBufferCount = 1, .pCommandBuffers = &cmd};
   VK(vkQueueSubmit(t->queue, 1, &work, t->fence));
}

static void verify(struct target *t)
{
   VK(vkWaitForFences(t->d, 1, &t->fence, VK_TRUE, 3000000000ull));
   for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
         bool inside = x - t->rect.offset.x < t->rect.extent.width &&
                       y - t->rect.offset.y < t->rect.extent.height;
         uint8_t expected[] = {0, 0, 0, 255};
         if (inside) expected[t->channel] = 255;
         if (memcmp(t->pixels + 4 * (y * width + x), expected, 4)) {
            fprintf(stderr, "wrong channel %u at %u,%u\n", t->channel, x, y);
            exit(2);
         }
      }
   }
}

static void finish(struct target *t)
{
   VkDevice d = t->d;
   vkDestroyFence(d, t->fence, NULL);
   vkDestroyCommandPool(d, t->pool, NULL);
   vkUnmapMemory(d, t->read_mem);
   vkDestroyBuffer(d, t->buffer, NULL);
   vkFreeMemory(d, t->read_mem, NULL);
   for (int i = 0; i < 2; ++i) {
      vkDestroyImageView(d, t->view[i], NULL);
      vkDestroyImage(d, t->image[i], NULL);
      vkFreeMemory(d, t->backing[i], NULL);
   }
   vkDestroyDevice(d, NULL);
}

int main(int argc, char **argv)
{
   CHECK(argc == 1 || argc == 2 || argc == 4);
   const unsigned rounds = argc > 1 ? parse_count(argv[1], 1, 1024) : 16;
   if (argc == 4) {
      // Retain a nonempty interior as the scissor moves across the surface.
      width = parse_count(argv[2], 128, 3840);
      height = parse_count(argv[3], 64, 2160);
   }
   VkApplicationInfo app = {TYPE(APPLICATION_INFO), .apiVersion = VK_API_VERSION_1_3};
   VkInstanceCreateInfo info = {TYPE(INSTANCE_CREATE_INFO), .pApplicationInfo = &app};
   VkInstance instance;
   VK(vkCreateInstance(&info, NULL, &instance));
   uint32_t count = 1;
   VkPhysicalDevice pd;
   VK(vkEnumeratePhysicalDevices(instance, &count, &pd));
   CHECK(count == 1);
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   CHECK(strstr(props.deviceName, "GPU-P"));
   struct target low = {0}, normal = {0};
   init(pd, &low, true);
   init(pd, &normal, false);
   for (unsigned i = 0; i < rounds; ++i) {
      submit(&low, 2 * i);
      submit(&normal, 2 * i + 1);
      verify(&normal);
      verify(&low);
   }
   finish(&low);
   submit(&normal, 2 * rounds);
   verify(&normal);
   finish(&normal);
   vkDestroyInstance(instance, NULL);
   printf("EXT LOW + default: %u MSAA4 resolves, %ux%u, %" PRIu64 " pixels, peer survived teardown\n",
          2 * rounds + 1, width, height, (uint64_t)(2 * rounds + 1) * width * height);
   return 0;
}
