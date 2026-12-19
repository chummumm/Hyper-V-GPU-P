// SPDX-License-Identifier: MIT
#pragma once

#include "vk_format.h"

/* The GPUP import ioctl accepts only native objects on this DRM device.
 * For implicit dma-buf images both peers must agree on this layout even
 * across different Mesa builds. No auxiliary plane, one level and layer,
 * linear pixels, 256 byte pitch alignment, base at the binding offset.
 * External producers with other layouts must use explicit modifiers. */
static inline bool
gpup_linear_exchange(VkImageType type, VkFormat format,
                     VkImageCreateFlags2KHR flags, VkImageUsageFlags2KHR usage)
{
   const VkImageUsageFlags2KHR supported = VK_IMAGE_USAGE_2_TRANSFER_SRC_BIT_KHR |
      VK_IMAGE_USAGE_2_TRANSFER_DST_BIT_KHR | VK_IMAGE_USAGE_2_SAMPLED_BIT_KHR;
   if (type != VK_IMAGE_TYPE_2D || flags || !usage || (usage & ~supported))
      return false;

   switch (format) {
   case VK_FORMAT_R8_UNORM:
   case VK_FORMAT_R8G8_UNORM:
   case VK_FORMAT_R16_UNORM:
   case VK_FORMAT_R16G16_UNORM:
   case VK_FORMAT_R8G8B8A8_UNORM:
   case VK_FORMAT_B8G8R8A8_UNORM:
   case VK_FORMAT_R8G8B8A8_SRGB:
   case VK_FORMAT_B8G8R8A8_SRGB:
   case VK_FORMAT_R16G16B16A16_SFLOAT:
      return true;
   default:
      return false;
   }
}
