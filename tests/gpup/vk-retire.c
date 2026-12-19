// SPDX-License-Identifier: MIT
// A controlled guest-only loss of a render file opened by this test.
// Run as a standalone client with no inherited DRM files and a timeout.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include "gpup_drm.h"

#ifndef F_DUPFD_QUERY
#define F_DUPFD_QUERY 1027 /* Linux 6.10+, not yet in older libc headers. */
#endif
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "failed: %s\n", #c); return 1; } } while (0)
#define TYPE(x) .sType = VK_STRUCTURE_TYPE_##x

static int find_client(dev_t rdev)
{
   DIR *dir = opendir("/proc/self/fd");
   if (!dir) return -2;
   struct dirent *e;
   int client = -1;
   while ((e = readdir(dir))) {
      char *end;
      long fd = strtol(e->d_name, &end, 10);
      struct stat st;
      if (*end || fd < 0 || fd > INT32_MAX || fstat(fd, &st) ||
          !S_ISCHR(st.st_mode) || st.st_rdev != rdev)
         continue;
      struct gpup_health health = {0};
      if (ioctl(fd, DRM_IOCTL_GPUP_HEALTH, &health) || health.abi != GPUP_ABI ||
          health.error || !health.bound_bytes)
         continue;
      if (client != -1 && fcntl(client, F_DUPFD_QUERY, (int)fd) != 1) {
         client = -2;
         break;
      }
      client = (int)fd;
   }
   closedir(dir);
   return client;
}

struct wait {
   pthread_barrier_t *barrier;
   VkDevice dev;
   VkFence fence;
   VkSemaphore timeline;
   VkResult result;
};
static void *blocked(void *data)
{
   struct wait *w = data;
   pthread_barrier_wait(w->barrier);
   if (w->fence) {
      w->result = vkWaitForFences(w->dev, 1, &w->fence, VK_TRUE, UINT64_MAX);
   } else {
      const uint64_t target = 1;
      VkSemaphoreWaitInfo info = {TYPE(SEMAPHORE_WAIT_INFO), .semaphoreCount = 1,
                                  .pSemaphores = &w->timeline, .pValues = &target};
      w->result = vkWaitSemaphores(w->dev, &info, UINT64_MAX);
   }
   return NULL;
}

int main(void)
{
   struct stat st;
   CHECK(!stat("/dev/dri/renderD128", &st) && S_ISCHR(st.st_mode));
   CHECK(find_client(st.st_rdev) == -1);
   VkApplicationInfo app = {TYPE(APPLICATION_INFO), .apiVersion = VK_API_VERSION_1_2};
   VkInstanceCreateInfo create = {TYPE(INSTANCE_CREATE_INFO), .pApplicationInfo = &app};
   VkInstance instance;
   CHECK(vkCreateInstance(&create, NULL, &instance) == VK_SUCCESS);
   VkPhysicalDevice physical;
   uint32_t count = 1;
   CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS && count == 1);
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(physical, &props);
   CHECK(props.vendorID == 0x8086 && strstr(props.deviceName, "GPU-P"));
   const float priority = 1;
   VkDeviceQueueCreateInfo queue = {TYPE(DEVICE_QUEUE_CREATE_INFO), .queueCount = 1,
                                    .pQueuePriorities = &priority};
   VkPhysicalDeviceTimelineSemaphoreFeatures tl = {TYPE(PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES),
                                                  .timelineSemaphore = VK_TRUE};
   VkDeviceCreateInfo config = {TYPE(DEVICE_CREATE_INFO), .pNext = &tl, .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue};
   VkDevice dev;
   CHECK(vkCreateDevice(physical, &config, NULL, &dev) == VK_SUCCESS);
   int fd = find_client(st.st_rdev);
   CHECK(fd >= 0);
   VkDevice peer;
   CHECK(vkCreateDevice(physical, &config, NULL, &peer) == VK_SUCCESS);
   CHECK(find_client(st.st_rdev) == -2); /* distinct DRM open files */
   VkFenceCreateInfo fc = {TYPE(FENCE_CREATE_INFO)};
   VkSemaphoreTypeCreateInfo type = {TYPE(SEMAPHORE_TYPE_CREATE_INFO),
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
   VkSemaphoreCreateInfo sc = {TYPE(SEMAPHORE_CREATE_INFO), .pNext = &type};
   pthread_barrier_t barrier;
   CHECK(!pthread_barrier_init(&barrier, NULL, 3));
   struct wait waits[] = {{.barrier = &barrier, .dev = dev}, {.barrier = &barrier, .dev = dev}};
   CHECK(vkCreateFence(dev, &fc, NULL, &waits[0].fence) == VK_SUCCESS);
   CHECK(vkCreateSemaphore(dev, &sc, NULL, &waits[1].timeline) == VK_SUCCESS);
   CHECK(vkWaitForFences(dev, 1, &waits[0].fence, VK_TRUE, 130000000) == VK_TIMEOUT);
   pthread_t threads[2];
   for (int i = 0; i < 2; i++)
      CHECK(!pthread_create(&threads[i], NULL, blocked, &waits[i]));
   pthread_barrier_wait(&barrier);
   usleep(175000);
   CHECK(!ioctl(fd, DRM_IOCTL_GPUP_RETIRE));
   struct timespec until;
   CHECK(!clock_gettime(CLOCK_REALTIME, &until));
   until.tv_sec += 2;
   for (int i = 0; i < 2; i++) {
      CHECK(!pthread_timedjoin_np(threads[i], NULL, &until));
      CHECK(waits[i].result == VK_ERROR_DEVICE_LOST);
   }
   pthread_barrier_destroy(&barrier);
   vkDestroySemaphore(dev, waits[1].timeline, NULL);
   vkDestroyFence(dev, waits[0].fence, NULL);
   vkDestroyDevice(dev, NULL);
   VkQueue live;
   vkGetDeviceQueue(peer, 0, 0, &live);
   CHECK(vkQueueWaitIdle(live) == VK_SUCCESS);
   int survivor = find_client(st.st_rdev);
   CHECK(survivor >= 0);
   vkDestroyDevice(peer, NULL);
   vkDestroyInstance(instance, NULL);
   CHECK(find_client(st.st_rdev) == -1);
   puts("GPU-P guest retire: finite timeout intact, fence and timeline both returned DEVICE_LOST, peer survived");
   return 0;
}
