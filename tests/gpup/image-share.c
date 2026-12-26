// SPDX-License-Identifier: MIT
/* Real DMA-BUF exchange. Input is already complete on entry (vaSyncSurface
 * or a completed Vulkan submit). CPU readbacks here are for verification. */
#define GL_GLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <gbm.h>
#include <vulkan/vulkan.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "image-share:%d %s\n", __LINE__, #c); exit(1); } } while (0)
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { \
   fprintf(stderr, "image-share:%d %s -> %d\n", __LINE__, #call, r_); exit(1); } } while (0)
#define ST(s) .sType = VK_STRUCTURE_TYPE_##s
#define DMA VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
#define BOTH (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
static const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
static struct {
   int fd;
   struct gbm_device *gbm;
   EGLDisplay egl;
   EGLContext ctx;
   PFNEGLCREATEIMAGEKHRPROC create;
   PFNEGLDESTROYIMAGEKHRPROC destroy;
   PFNEGLEXPORTDMABUFIMAGEMESAPROC export;
   PFNEGLEXPORTDMABUFIMAGEQUERYMESAPROC query;
   void (APIENTRY *target)(GLenum, void *);
   VkInstance instance;
   VkPhysicalDevice gpu;
   VkPhysicalDeviceMemoryProperties props;
} api;
struct device {
   VkDevice vk;
   VkQueue queue;
   VkCommandPool pool;
   PFN_vkGetMemoryFdKHR get_fd;
   PFN_vkGetMemoryFdPropertiesKHR fd_props;
};
static struct device reader;
struct format {
   uint32_t fourcc;
   VkFormat vk;
   GLenum gl, type;
   unsigned cpp;
};
static const struct format formats[] = {
   {DRM_FORMAT_R8, VK_FORMAT_R8_UNORM, GL_RED, GL_UNSIGNED_BYTE, 1},
   {DRM_FORMAT_GR88, VK_FORMAT_R8G8_UNORM, GL_RG, GL_UNSIGNED_BYTE, 2},
   {DRM_FORMAT_R16, VK_FORMAT_R16_UNORM, GL_RED, GL_UNSIGNED_SHORT, 2},
   {DRM_FORMAT_GR1616, VK_FORMAT_R16G16_UNORM, GL_RG, GL_UNSIGNED_SHORT, 4},
   {DRM_FORMAT_ABGR8888, VK_FORMAT_R8G8B8A8_UNORM, GL_RGBA, GL_UNSIGNED_BYTE, 4},
   {DRM_FORMAT_ARGB8888, VK_FORMAT_B8G8R8A8_UNORM, GL_BGRA, GL_UNSIGNED_BYTE, 4},
   {DRM_FORMAT_ABGR8888, VK_FORMAT_R8G8B8A8_SRGB, GL_RGBA, GL_UNSIGNED_BYTE, 4},
   {DRM_FORMAT_ARGB8888, VK_FORMAT_B8G8R8A8_SRGB, GL_BGRA, GL_UNSIGNED_BYTE, 4},
   {DRM_FORMAT_ABGR16161616F, VK_FORMAT_R16G16B16A16_SFLOAT, GL_RGBA, GL_HALF_FLOAT, 8},
};
struct plane {
   int fd;
   uint64_t mod;
   uint32_t pitch, offset, width, height;
   const struct format *fmt;
};

static void same_file(int a, int b)
{
   struct stat sa, sb;
   CHECK(a >= 0 && b >= 0 && !fstat(a, &sa) && !fstat(b, &sb));
   CHECK(sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino);
   close(b);
}

static void init_device(struct device *d)
{
   float normal = 1;
   VkDeviceQueueCreateInfo queue = {ST(DEVICE_QUEUE_CREATE_INFO), .queueCount = 1,
                                      .pQueuePriorities = &normal};
   const char *extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
      VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME};
   VkDeviceCreateInfo dev = {ST(DEVICE_CREATE_INFO), .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
      .enabledExtensionCount = sizeof(extensions) / sizeof(*extensions), .ppEnabledExtensionNames = extensions};
   VK(vkCreateDevice(api.gpu, &dev, NULL, &d->vk));
   vkGetDeviceQueue(d->vk, 0, 0, &d->queue);
   VkCommandPoolCreateInfo pool = {ST(COMMAND_POOL_CREATE_INFO)};
   VK(vkCreateCommandPool(d->vk, &pool, NULL, &d->pool));
   d->get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(d->vk, "vkGetMemoryFdKHR");
   d->fd_props = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(d->vk, "vkGetMemoryFdPropertiesKHR");
   CHECK(d->get_fd && d->fd_props);
}

static void close_device(struct device *d)
{
   vkDestroyCommandPool(d->vk, d->pool, NULL);
   vkDestroyDevice(d->vk, NULL);
}

void start_images(void)
{
   api.fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
   CHECK(api.fd >= 0);
   api.gbm = gbm_create_device(api.fd);
   CHECK(api.gbm);
   api.egl = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, api.gbm, NULL);
   CHECK(api.egl && eglInitialize(api.egl, NULL, NULL) && eglBindAPI(EGL_OPENGL_API));
   EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5,
                    EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
   api.ctx = eglCreateContext(api.egl, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attr);
   CHECK(api.ctx && eglMakeCurrent(api.egl, EGL_NO_SURFACE, EGL_NO_SURFACE, api.ctx));
   const char *renderer = (const char *)glGetString(GL_RENDERER);
   CHECK(renderer && strstr(renderer, "Intel"));
   printf("OpenGL %s on %s\n", glGetString(GL_VERSION), renderer);
#define LOAD(field, name) api.field = (__typeof__(api.field))eglGetProcAddress(name); CHECK(api.field)
   LOAD(create, "eglCreateImageKHR");
   LOAD(destroy, "eglDestroyImageKHR");
   LOAD(export, "eglExportDMABUFImageMESA");
   LOAD(query, "eglExportDMABUFImageQueryMESA");
   LOAD(target, "glEGLImageTargetTexture2DOES");
#undef LOAD
   glPixelStorei(GL_PACK_ALIGNMENT, 1);
   VkApplicationInfo app = {ST(APPLICATION_INFO), .apiVersion = VK_API_VERSION_1_2};
   VkInstanceCreateInfo init = {ST(INSTANCE_CREATE_INFO), .pApplicationInfo = &app};
   VK(vkCreateInstance(&init, NULL, &api.instance));
   uint32_t count = 1;
   VK(vkEnumeratePhysicalDevices(api.instance, &count, &api.gpu));
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(api.gpu, &props);
   CHECK(props.vendorID == 0x8086 && strstr(props.deviceName, "GPU-P"));
   vkGetPhysicalDeviceMemoryProperties(api.gpu, &api.props);
   init_device(&reader);
}

void finish_images(void)
{
   close_device(&reader);
   vkDestroyInstance(api.instance, NULL);
   CHECK(eglMakeCurrent(api.egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
   CHECK(eglDestroyContext(api.egl, api.ctx));
   eglTerminate(api.egl);
   gbm_device_destroy(api.gbm);
   close(api.fd);
}

static void gl_read(const struct plane *p, void *dst)
{
   EGLint attr[] = {
      EGL_WIDTH, p->width, EGL_HEIGHT, p->height, EGL_LINUX_DRM_FOURCC_EXT, p->fmt->fourcc,
      EGL_DMA_BUF_PLANE0_FD_EXT, p->fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, p->offset,
      EGL_DMA_BUF_PLANE0_PITCH_EXT, p->pitch, EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (uint32_t)p->mod,
      EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, p->mod >> 32, EGL_NONE,
   };
   EGLImageKHR img = api.create(api.egl, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attr);
   if (!img) fprintf(stderr, "EGL import error %#x\n", eglGetError());
   CHECK(img);
   EGLint fourcc = 0, num = 0, stride = 0, off = 0, fd = -1;
   EGLuint64KHR mod = 0;
   CHECK(api.query(api.egl, img, &fourcc, &num, &mod) && num == 1 && mod == p->mod);
   CHECK(api.export(api.egl, img, &fd, &stride, &off));
   same_file(p->fd, fd);
   CHECK((uint32_t)stride == p->pitch && (uint32_t)off == p->offset);
   GLuint tex;
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   api.target(GL_TEXTURE_2D, img);
   CHECK(glGetError() == GL_NO_ERROR);
   glGetTexImage(GL_TEXTURE_2D, 0, p->fmt->gl, p->fmt->type, dst);
   CHECK(glGetError() == GL_NO_ERROR);
   glDeleteTextures(1, &tex);
   CHECK(api.destroy(api.egl, img));
}

static uint32_t memory_type(uint32_t mask, VkMemoryPropertyFlags flags)
{
   for (unsigned i = 0; i < api.props.memoryTypeCount; i++)
      if ((mask & (1u << i)) && (api.props.memoryTypes[i].propertyFlags & flags) == flags)
         return i;
   CHECK(false);
}

static int export_fd(struct device *d, VkDeviceMemory mem)
{
   int fd = -1;
   VkMemoryGetFdInfoKHR export = {ST(MEMORY_GET_FD_INFO_KHR), .memory = mem, .handleType = DMA};
   VK(d->get_fd(d->vk, &export, &fd));
   CHECK(fd >= 0);
   return fd;
}

static VkImage make_image(struct device *d, const struct plane *p, bool explicit_layout,
                          bool dedicated, VkDeviceMemory *memory)
{
   VkSubresourceLayout layout = {.rowPitch = p->pitch};
   VkImageDrmFormatModifierExplicitCreateInfoEXT mod = {ST(IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT),
      .drmFormatModifier = p->mod, .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &layout};
   VkExternalMemoryImageCreateInfo ext = {ST(EXTERNAL_MEMORY_IMAGE_CREATE_INFO),
      .handleTypes = DMA, .pNext = explicit_layout ? &mod : NULL};
   VkImageCreateInfo info = {ST(IMAGE_CREATE_INFO), .pNext = &ext, .imageType = VK_IMAGE_TYPE_2D,
      .format = p->fmt->vk, .extent = {p->width,p->height,1}, .mipLevels = 1, .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT, .usage = BOTH,
      .tiling = explicit_layout ? VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT : VK_IMAGE_TILING_OPTIMAL};
   VkImage image;
   VK(vkCreateImage(d->vk, &info, NULL, &image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(d->vk, image, &req);
   CHECK(!(p->offset % req.alignment));
   VkMemoryDedicatedAllocateInfo dedicate = {ST(MEMORY_DEDICATED_ALLOCATE_INFO), .image = image};
   VkExportMemoryAllocateInfo export = {ST(EXPORT_MEMORY_ALLOCATE_INFO), .handleTypes = DMA,
                                        .pNext = dedicated ? &dedicate : NULL};
   VkImportMemoryFdInfoKHR import = {ST(IMPORT_MEMORY_FD_INFO_KHR), .handleType = DMA, .pNext = &export};
   VkMemoryAllocateInfo alloc = {ST(MEMORY_ALLOCATE_INFO), .pNext = &export,
                                  .allocationSize = req.size + p->offset};
   uint32_t types = req.memoryTypeBits;
   if (p->fd >= 0) {
      VkMemoryFdPropertiesKHR props = {ST(MEMORY_FD_PROPERTIES_KHR)};
      VK(d->fd_props(d->vk, DMA, p->fd, &props));
      types &= props.memoryTypeBits;
      struct stat st;
      CHECK(!fstat(p->fd, &st) && st.st_size > 0);
      if ((uint64_t)st.st_size < alloc.allocationSize)
         fprintf(stderr, "need %lu + %u, have %ld\n", req.size, p->offset, st.st_size);
      CHECK((uint64_t)st.st_size >= alloc.allocationSize);
      alloc.allocationSize = st.st_size;
      import.fd = fcntl(p->fd, F_DUPFD_CLOEXEC, 0);
      CHECK(import.fd >= 0);
      alloc.pNext = &import;
   }
   alloc.memoryTypeIndex = memory_type(types, 0);
   VK(vkAllocateMemory(d->vk, &alloc, NULL, memory));
   if (p->fd >= 0) same_file(p->fd, export_fd(d, *memory));
   VK(vkBindImageMemory(d->vk, image, *memory, p->offset));
   return image;
}

/* Release to/acquire from the external producer with the same layout.
 * Submit completion is the execution dependency across the two devices. */
static void transfer(struct device *d, VkImage image, const struct plane *p,
                     bool write, void *data)
{
   VkDeviceSize size = (VkDeviceSize)p->width * p->height * p->fmt->cpp;
   VkBufferCreateInfo create = {ST(BUFFER_CREATE_INFO), .size = size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
   VkBuffer buffer;
   VK(vkCreateBuffer(d->vk, &create, NULL, &buffer));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(d->vk, buffer, &req);
   VkMemoryAllocateInfo alloc = {ST(MEMORY_ALLOCATE_INFO), .allocationSize = req.size,
      .memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
   VkDeviceMemory memory;
   VK(vkAllocateMemory(d->vk, &alloc, NULL, &memory));
   VK(vkBindBufferMemory(d->vk, buffer, memory, 0));
   void *ptr = NULL;
   VK(vkMapMemory(d->vk, memory, 0, size, 0, &ptr));
   if (write) memcpy(ptr, data, size);

   VkCommandBufferAllocateInfo list = {ST(COMMAND_BUFFER_ALLOCATE_INFO), .commandPool = d->pool,
                                        .commandBufferCount = 1};
   VkCommandBuffer cmd;
   VK(vkAllocateCommandBuffers(d->vk, &list, &cmd));
   VkCommandBufferBeginInfo start = {ST(COMMAND_BUFFER_BEGIN_INFO)};
   VK(vkBeginCommandBuffer(cmd, &start));
   VkImageMemoryBarrier img = {ST(IMAGE_MEMORY_BARRIER), .image = image, .subresourceRange = range,
      .oldLayout = write ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL,
      .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = write ? 0 : VK_QUEUE_FAMILY_EXTERNAL,
      .dstQueueFamilyIndex = 0, .dstAccessMask = write ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT};
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                        0, NULL, 0, NULL, 1, &img);
   VkBufferImageCopy rect = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageExtent = {p->width,p->height,1}};
   if (write)
      vkCmdCopyBufferToImage(cmd, buffer, image, VK_IMAGE_LAYOUT_GENERAL, 1, &rect);
   else
      vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &rect);
   img.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
   img.srcQueueFamilyIndex = 0;
   img.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
   img.srcAccessMask = img.dstAccessMask;
   img.dstAccessMask = 0;
   VkMemoryBarrier host = {ST(MEMORY_BARRIER), .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                        write ? 0 : 1, &host, 0, NULL, 1, &img);
   VK(vkEndCommandBuffer(cmd));
   VkSubmitInfo submit = {ST(SUBMIT_INFO), .commandBufferCount = 1, .pCommandBuffers = &cmd};
   VK(vkQueueSubmit(d->queue, 1, &submit, VK_NULL_HANDLE));
   VK(vkQueueWaitIdle(d->queue));
   if (!write) memcpy(data, ptr, size);
   vkFreeCommandBuffers(d->vk, d->pool, 1, &cmd);
   vkUnmapMemory(d->vk, memory);
   vkDestroyBuffer(d->vk, buffer, NULL);
   vkFreeMemory(d->vk, memory, NULL);
}

static void vk_read(const struct plane *p, bool explicit_layout, bool dedicated, void *out)
{
   VkDeviceMemory mem;
   VkImage img = make_image(&reader, p, explicit_layout, dedicated, &mem);
   transfer(&reader, img, p, false, out);
   vkDestroyImage(reader.vk, img, NULL);
   vkFreeMemory(reader.vk, mem, NULL);
}

void read_plane(int fd, uint64_t mod, uint32_t pitch, uint32_t offset,
                uint32_t w, uint32_t h, uint32_t fourcc, void *gl, void *vk)
{
   const struct format *fmt = NULL;
   for (unsigned i = 0; i < 4; ++i)
      if (formats[i].fourcc == fourcc) fmt = &formats[i];
   CHECK(fmt && pitch >= w * fmt->cpp);
   const struct plane p = {fd, mod, pitch, offset, w, h, fmt};
   gl_read(&p, gl);
   vk_read(&p, true, false, vk);
}

void exchange_images(void)
{
   struct device writer;
   init_device(&writer);
   unsigned count = 0;
   for (unsigned i = 0; i < sizeof(formats)/sizeof(*formats); ++i) {
      const struct format *f = &formats[i];
      for (unsigned sub = 0; sub < 2; sub++) {
         struct plane p = {.fd = -1, .mod = DRM_FORMAT_MOD_LINEAR, .offset = sub * 65536,
                           .width = 257, .height = 67, .fmt = f};
         p.pitch = (p.width * f->cpp + 255) & ~255u;
         size_t n = p.width * p.height * f->cpp;
         unsigned char *data = malloc(n), *out = malloc(n);
         CHECK(data && out);
         for (size_t j = 0; j < n; j++)
            data[j] = (unsigned char)(j * 31 + j / 17 + i + sub);
         if (f->type == GL_HALF_FLOAT)
            for (size_t j = 1; j < n; j += 2) data[j] &= 0x3f;
         VkDeviceMemory mem;
         VkImage img = make_image(&writer, &p, false, !sub, &mem);
         transfer(&writer, img, &p, true, data);
         p.fd = export_fd(&writer, mem);
         vkDestroyImage(writer.vk, img, NULL);
         vkFreeMemory(writer.vk, mem, NULL);
         vk_read(&p, false, !sub, out);
         CHECK(!memcmp(data, out, n));
         /* A second consumer knows only the documented byte stride. */
         memset(out, 0, n);
         vk_read(&p, true, false, out);
         CHECK(!memcmp(data, out, n));
         memset(out, 0, n);
         gl_read(&p, out);
         CHECK(!memcmp(data, out, n));
         close(p.fd);
         free(out);
         free(data);
         count++;
      }
   }
   close_device(&writer);
   printf("DMA-BUF import after producer release: %u implicit/explicit Vulkan + EGL pixel matches\n",count);
}

/* Exercise a DRI window and a PRIME pixmap on the same default GBM device.
 * Do not force GBM_BACKEND=dri in this test. */
void check_display(void)
{
   CHECK(!strcmp(gbm_device_get_backend_name(api.gbm), "accelp"));
   EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                     EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
   EGLConfig configs[128], cfg = NULL;
   EGLint count;
   CHECK(eglChooseConfig(api.egl, attrs, configs, 128, &count));
   for (int i = 0; i < count; ++i) {
      EGLint native, samples;
      CHECK(eglGetConfigAttrib(api.egl, configs[i], EGL_NATIVE_VISUAL_ID, &native));
      CHECK(eglGetConfigAttrib(api.egl, configs[i], EGL_SAMPLES, &samples));
      if (native == GBM_FORMAT_XRGB8888 && samples == 0) {
         cfg = configs[i];
         break;
      }
   }
   CHECK(cfg);
   struct gbm_surface *gbm = gbm_surface_create(api.gbm, 320, 192, GBM_FORMAT_XRGB8888,
                                                GBM_BO_USE_RENDERING);
   CHECK(gbm);
   EGLSurface surf = eglCreatePlatformWindowSurface(api.egl, cfg, gbm, NULL);
   CHECK(surf && eglMakeCurrent(api.egl, surf, surf, api.ctx));
   glViewport(0, 0, 320, 192);
   glDrawBuffer(GL_BACK);
   glReadBuffer(GL_BACK);
   CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
   for (unsigned i = 0; i < 12; ++i) {
      glClearColor(i & 1, 1, !(i & 1), 1);
      glClear(GL_COLOR_BUFFER_BIT);
      unsigned char pixel[4] = {0};
      glReadPixels(119, 93, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
      GLenum error = glGetError();
      if (error || pixel[0] != (i & 1) * 255 || pixel[1] != 255 || pixel[2] != !(i & 1) * 255)
         fprintf(stderr, "swap=%u error=%#x pixel=%u,%u,%u,%u\n",
                 i, error, pixel[0], pixel[1], pixel[2], pixel[3]);
      CHECK(error == GL_NO_ERROR && pixel[0] == (i & 1) * 255 &&
            pixel[1] == 255 && pixel[2] == !(i & 1) * 255);
      CHECK(eglSwapBuffers(api.egl, surf));
      struct gbm_bo *front = gbm_surface_lock_front_buffer(gbm);
      CHECK(front && gbm_bo_get_width(front) == 320 && gbm_bo_get_height(front) == 192);
      gbm_surface_release_buffer(gbm, front);
   }
   CHECK(eglMakeCurrent(api.egl, EGL_NO_SURFACE, EGL_NO_SURFACE, api.ctx));
   CHECK(eglDestroySurface(api.egl, surf));
   gbm_surface_destroy(gbm);
   puts("GBM window: 12 swaps with pixel checks");

   struct gbm_bo *bo = gbm_bo_create(api.gbm, 256, 128, GBM_FORMAT_ABGR8888, GBM_BO_USE_LINEAR);
   CHECK(bo);
   void *cookie = NULL;
   uint32_t stride = 0;
   unsigned char *bytes = gbm_bo_map(bo, 0, 0, 256, 128, GBM_BO_TRANSFER_WRITE, &stride, &cookie);
   CHECK(bytes && stride >= 1024);
   for (int y = 0; y < 128; ++y)
      for (int x = 0; x < 1024; ++x)
         bytes[y*stride+x] = (unsigned char)(3*x+5*y);
   gbm_bo_unmap(bo, cookie);
   EGLImageKHR img = api.create(api.egl, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, bo, NULL);
   CHECK(img);
   GLuint tex;
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   api.target(GL_TEXTURE_2D, img);
   CHECK(glGetError() == GL_NO_ERROR);
   CHECK(api.destroy(api.egl, img));
   gbm_bo_destroy(bo);
   unsigned char *out = malloc(128*1024);
   CHECK(out);
   glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
   CHECK(glGetError() == GL_NO_ERROR);
   for (int y = 0; y < 128; ++y)
      for (int x = 0; x < 1024; ++x)
         CHECK(out[y*1024+x] == (unsigned char)(3*x+5*y));
   free(out);
   glDeleteTextures(1, &tex);
   puts("GBM native pixmap: 32768 pixels verified after GBM release");

   const char *source =
      "#version 450 core\nlayout(local_size_x=64) in;"
      "layout(std430,binding=0) buffer Out { uint a[]; };"
      "void main(){uint x=gl_GlobalInvocationID.x; a[x]=x*41u+7u;}";
   GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
   glShaderSource(shader, 1, &source, NULL);
   glCompileShader(shader);
   GLint done;
   glGetShaderiv(shader, GL_COMPILE_STATUS, &done);
   CHECK(done);
   GLuint prog = glCreateProgram(), buf;
   glAttachShader(prog, shader);
   glLinkProgram(prog);
   glGetProgramiv(prog, GL_LINK_STATUS, &done);
   CHECK(done);
   glUseProgram(prog);
   uint32_t data[4096] = {0};
   glGenBuffers(1, &buf);
   glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buf);
   glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(data), data, GL_DYNAMIC_READ);
   glDispatchCompute(64, 1, 1);
   glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
   glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(data), data);
   CHECK(glGetError() == GL_NO_ERROR);
   for (unsigned j = 0; j < 4096; ++j) CHECK(data[j] == 41*j+7);
   glUseProgram(0);
   glDeleteBuffers(1, &buf);
   glDeleteProgram(prog);
   glDeleteShader(shader);
   puts("GL compute: 4096 SSBO values verified");
}
