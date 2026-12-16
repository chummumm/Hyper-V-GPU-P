// SPDX-License-Identifier: MIT
// Private offscreen probe. Only single-mip, single-layer BGRA transfer images.
#pragma once
#include <math.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <time.h>
struct VkImage_T {
   VkDevice dev;
   uint32_t width, height, size, offset;
   VkImageUsageFlags usage;
   VkImageLayout layout;
   bool bound;
};
struct VkFence_T { int fd; };
static VkResult d_CreateFence(VkDevice d, const VkFenceCreateInfo *ci,
                              const VkAllocationCallbacks *a, VkFence *out) {
   if (a || ci->pNext || (ci->flags & ~VK_FENCE_CREATE_SIGNALED_BIT)) return VK_ERROR_FEATURE_NOT_PRESENT;
   VkFence f = calloc(1, sizeof *f);
   if (!f) return VK_ERROR_OUT_OF_HOST_MEMORY;
   f->fd = eventfd(!!ci->flags, EFD_CLOEXEC | EFD_NONBLOCK);
   if (f->fd < 0) {
      free(f);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   *out = f;
   return VK_SUCCESS;
}
static void d_DestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks *a) {
   if (f) {
      close(f->fd);
      free(f);
   }
}
static VkResult d_GetFenceStatus(VkDevice d, VkFence f) {
   if (d->lost) return VK_ERROR_DEVICE_LOST;
   struct pollfd p = {f->fd, POLLIN, 0};
   return poll(&p, 1, 0) == 1 && (p.revents & POLLIN) ? VK_SUCCESS : VK_NOT_READY;
}
static VkResult d_ResetFences(VkDevice d, uint32_t n, const VkFence *fs) {
   for (uint32_t i = 0; i < n; i++) {
      eventfd_t value;
      if (eventfd_read(fs[i]->fd, &value) && errno != EAGAIN) return VK_ERROR_DEVICE_LOST;
   }
   return VK_SUCCESS;
}
static VkResult d_WaitForFences(VkDevice d, uint32_t n, const VkFence *fs, VkBool32 all, uint64_t ns) {
   if (d->lost) return VK_ERROR_DEVICE_LOST;
   if (!n || n > 64) return VK_ERROR_FEATURE_NOT_PRESENT;
   struct pollfd fds[64];
   for (unsigned i=0; i<n; i++) fds[i]=(struct pollfd){fs[i]->fd,POLLIN,0};
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   uint64_t start = t.tv_sec*1000000000ull + t.tv_nsec;
   unsigned remaining=n;
   while (remaining) {
      clock_gettime(CLOCK_MONOTONIC, &t);
      uint64_t elapsed = t.tv_sec*1000000000ull + t.tv_nsec - start;
      uint64_t left = elapsed >= ns ? 0 : ns-elapsed;
      int ms = ns == UINT64_MAX ? -1 : left > 1000000000000ull ? 1000000 : (int)((left+999999)/1000000);
      int rc = poll(fds,n,ms);
      if (rc < 0 && errno == EINTR) continue;
      if (rc < 0) return VK_ERROR_DEVICE_LOST;
      if (!rc && !left) return VK_TIMEOUT;
      for (unsigned i=0; i<n; i++) {
         if (fds[i].revents & POLLIN) {
            if (!all) return VK_SUCCESS;
            fds[i].fd = -1;
            remaining--;
         } else if (fds[i].revents) return VK_ERROR_DEVICE_LOST;
      }
   }
   return VK_SUCCESS;
}

static bool image_supported(VkFormat fmt, VkImageType type, VkImageTiling tiling,
                            VkImageUsageFlags usage, VkImageCreateFlags flags) {
   return !flags && fmt == VK_FORMAT_B8G8R8A8_UNORM && type == VK_IMAGE_TYPE_2D &&
          tiling == VK_IMAGE_TILING_OPTIMAL && usage &&
          !(usage & ~(VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
}
static VkResult d_CreateImage(VkDevice d, const VkImageCreateInfo *ci,
                              const VkAllocationCallbacks *a, VkImage *out) {
   unsigned w = ci->extent.width, h = ci->extent.height;
   if (a || ci->pNext || !image_supported(ci->format,ci->imageType,ci->tiling,ci->usage,ci->flags) ||
       ci->arrayLayers != 1 || ci->mipLevels != 1 || ci->samples != VK_SAMPLE_COUNT_1_BIT ||
       ci->extent.depth != 1 || ci->initialLayout != VK_IMAGE_LAYOUT_UNDEFINED ||
       !w || !h || w > 2048 || h > 2048 || w*h*4 > MAX_RESOURCE) return VK_ERROR_FORMAT_NOT_SUPPORTED;
   VkImage im = calloc(1, sizeof *im);
   if (!im) return VK_ERROR_OUT_OF_HOST_MEMORY;
   *im = (struct VkImage_T){.dev=d,.width=w,.height=h,.usage=ci->usage,.size=((w+15)&~15u)*4*h};
   if (im->size > MAX_RESOURCE) {
      free(im);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   *out = im;
   return VK_SUCCESS;
}
static void d_DestroyImage(VkDevice d, VkImage im, const VkAllocationCallbacks *a) { free(im); }
static void d_GetImageMemoryRequirements(VkDevice d, VkImage im, VkMemoryRequirements *req) {
   *req = (VkMemoryRequirements){.size=im->size,.alignment=64,.memoryTypeBits=1};
}
static VkResult d_BindImageMemory(VkDevice d, VkImage im, VkDeviceMemory mem, VkDeviceSize off) {
   if (im->bound || im->dev != d || mem->dev != d || off % 64 ||
       off > mem->size || im->size > mem->size-off) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   im->offset = mem->base + off;
   im->bound = true;
   return VK_SUCCESS;
}
static bool color_only(VkImageSubresourceRange r) {
   return r.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && !r.baseMipLevel && !r.baseArrayLayer &&
          (r.layerCount == 1 || r.layerCount == VK_REMAINING_ARRAY_LAYERS) &&
          (r.levelCount == 1 || r.levelCount == VK_REMAINING_MIP_LEVELS);
}
static bool single_layer(VkImageSubresourceLayers l) {
   return l.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && !l.mipLevel && !l.baseArrayLayer && l.layerCount == 1;
}
static bool record_image(VkCommandBuffer c, VkImage im, VkImageUsageFlags usage) {
   return c->state == RECORDING && c->count < MAX_COPIES && im->bound &&
          im->dev == c->pool->dev && (im->usage & usage) == usage;
}
static bool layout_ok(VkImageLayout l) {
   return l == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || l == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
          l == VK_IMAGE_LAYOUT_GENERAL;
}
static void d_CmdPipelineBarrier(VkCommandBuffer c, VkPipelineStageFlags src, VkPipelineStageFlags dst,
     VkDependencyFlags flags, uint32_t nm, const VkMemoryBarrier *mb, uint32_t nb,
     const VkBufferMemoryBarrier *bb, uint32_t ni, const VkImageMemoryBarrier *barriers) {
   // Each operation drains the GPU queue and flushes the render target.
   if (flags || nm || nb) { c->state = INVALID; return; }
   for (unsigned i=0; i<ni; i++) {
      const VkImageMemoryBarrier *b = &barriers[i];
      if (!record_image(c,b->image,0) || !color_only(b->subresourceRange) ||
          !layout_ok(b->newLayout) || b->srcQueueFamilyIndex != b->dstQueueFamilyIndex) {
         c->state = INVALID;
         return;
      }
      c->copies[c->count++] = (struct copy){.kind=TRANSITION,.target=b->image,
         .before=b->oldLayout,.after=b->newLayout};
   }
}
static uint32_t unorm(float x) {
   return !(x>0) ? 0 : x>=1 ? 255 : (uint32_t)(x*255.0f+0.5f);
}
static void d_CmdClearColorImage(VkCommandBuffer c, VkImage im, VkImageLayout layout,
      const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *ranges) {
   if (!record_image(c,im,VK_IMAGE_USAGE_TRANSFER_DST_BIT) || n != 1 || !color_only(*ranges) ||
       (layout != VK_IMAGE_LAYOUT_GENERAL && layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)) {
      c->state = INVALID;
      return;
   }
   uint32_t color=unorm(v->float32[2]) | unorm(v->float32[1])<<8 |
                  unorm(v->float32[0])<<16 | unorm(v->float32[3])<<24;
   c->copies[c->count++] = (struct copy){.kind=DRAW,.target=im,.after=layout,
      .rect={.dst=im->offset,.dst_width=im->width,.dst_height=im->height,
             .width=im->width,.height=im->height,.clear=true,.color=color}};
}
static void d_CmdBlitImage(VkCommandBuffer c,VkImage src,VkImageLayout sl,VkImage dst,VkImageLayout dl,
                           uint32_t n,const VkImageBlit *regions,VkFilter filter) {
   for (unsigned i=0;i<n;i++) {
      const VkImageBlit *r = &regions[i];
      VkOffset3D a=r->srcOffsets[0], b=r->srcOffsets[1], u=r->dstOffsets[0], v=r->dstOffsets[1];
      if (filter != VK_FILTER_NEAREST || !record_image(c,src,VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
          !record_image(c,dst,VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !single_layer(r->srcSubresource) ||
          !single_layer(r->dstSubresource) || src == dst || a.x || a.y || a.z || b.z!=1 ||
          b.x!=(int)src->width || b.y!=(int)src->height || u.x<0 || u.y<0 || u.z || v.z!=1 ||
          v.x<=u.x || v.y<=u.y || v.x>(int)dst->width || v.y>(int)dst->height ||
          (sl!=VK_IMAGE_LAYOUT_GENERAL && sl!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
          (dl!=VK_IMAGE_LAYOUT_GENERAL && dl!=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)) {
         c->state = INVALID;
         return;
      }
      c->copies[c->count++] = (struct copy){.kind=DRAW,.source=src,.target=dst,.before=sl,.after=dl,
         .rect={.src=src->offset,.dst=dst->offset,.src_width=src->width,.src_height=src->height,
                .dst_width=dst->width,.dst_height=dst->height,.x=u.x,.y=u.y,
                .width=v.x-u.x,.height=v.y-u.y}};
   }
}
// Full BGRA subresources. Dense aligned copies use the copy engine. If an
// image has padding, sample only active texels so the padding stays intact.
static void copy_pixels(VkCommandBuffer c, VkImage src, VkImage dst, VkImageLayout sl,
                        VkImageLayout dl, uint32_t from, uint32_t to, uint32_t w, uint32_t h) {
   unsigned size=((w+15)&~15u)*h*4;
   if (from<to+size && to<from+size) {
      c->state=INVALID;
      return;
   }
   struct copy op={.source=src,.target=dst,.before=sl,.after=dl,.src=from,.dst=to,.size=size};
   if (w%16) {
      op.kind=DRAW;
      op.rect=(struct gpup_rect){.src=from,.dst=to,.src_width=w,.src_height=h,.dst_width=w,
                                  .dst_height=h,.width=w,.height=h};
   }
   c->copies[c->count++]=op;
}
static bool full_image(VkCommandBuffer c, VkImage im, VkImageLayout layout, bool read,
                       VkImageSubresourceLayers layer, VkOffset3D off, VkExtent3D size) {
   return record_image(c,im,read?VK_IMAGE_USAGE_TRANSFER_SRC_BIT:VK_IMAGE_USAGE_TRANSFER_DST_BIT) &&
          (layout==VK_IMAGE_LAYOUT_GENERAL ||
           layout==(read?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)) &&
          single_layer(layer) && !off.x && !off.y && !off.z && size.width==im->width &&
          size.height==im->height && size.depth==1;
}
static void copy_buffer_image(VkCommandBuffer c, VkImage im, VkImageLayout layout, VkBuffer buf,
                              bool read, uint32_t n, const VkBufferImageCopy *r) {
   if (n!=1 || !full_image(c,im,layout,read,r->imageSubresource,r->imageOffset,r->imageExtent) ||
       !buf->mem || buf->dev!=im->dev ||
       !(buf->usage & (read?VK_BUFFER_USAGE_TRANSFER_DST_BIT:VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) ||
       r->bufferOffset%64 || r->bufferOffset>buf->size || im->size>buf->size-r->bufferOffset ||
       (r->bufferRowLength?r->bufferRowLength:im->width)!=((im->width+15)&~15u) ||
       (r->bufferImageHeight && r->bufferImageHeight<im->height)) {
      c->state=INVALID;
      return;
   }
   unsigned off=buf->offset+r->bufferOffset;
   copy_pixels(c,read?im:NULL,read?NULL:im,layout,layout,read?im->offset:off,
               read?off:im->offset,im->width,im->height);
}
static void d_CmdCopyImageToBuffer(VkCommandBuffer c,VkImage src,VkImageLayout sl,VkBuffer dst,
                                   uint32_t n,const VkBufferImageCopy *r) {
   copy_buffer_image(c,src,sl,dst,true,n,r);
}
static void d_CmdCopyBufferToImage(VkCommandBuffer c,VkBuffer src,VkImage dst,VkImageLayout dl,
                                   uint32_t n,const VkBufferImageCopy *r) {
   copy_buffer_image(c,dst,dl,src,false,n,r);
}
static void d_CmdCopyImage(VkCommandBuffer c,VkImage src,VkImageLayout sl,VkImage dst,VkImageLayout dl,
                           uint32_t n,const VkImageCopy *r) {
   if (n!=1 || !full_image(c,src,sl,true,r->srcSubresource,r->srcOffset,r->extent) ||
       !full_image(c,dst,dl,false,r->dstSubresource,r->dstOffset,r->extent)) {
      c->state=INVALID;
      return;
   }
   copy_pixels(c,src,dst,sl,dl,src->offset,dst->offset,src->width,src->height);
}
