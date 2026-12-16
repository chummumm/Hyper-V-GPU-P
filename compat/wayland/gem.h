// SPDX-License-Identifier: MIT
#pragma once
#include <fcntl.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <linux/dma-buf.h>
#include <sys/sysmacros.h>
#include <drm_mode.h>
#include "dxgdrm.h"

static inline int is_name(int fd,const char *name) {
   char tag[32]={0};
   struct drm_version v={.name_len=sizeof(tag)-1,.name=tag};
   return ioctl(fd,DRM_IOCTL_VERSION,&v)==0 && v.name_len==strlen(name) && !strcmp(tag,name);
}
static inline void put_gem(int fd,uint32_t handle) {
   struct drm_gem_close p={.handle=handle};
   ioctl(fd,DRM_IOCTL_GEM_CLOSE,&p);
}
static inline int export_gem(int fd,uint32_t handle) {
   struct drm_prime_handle p={.handle=handle,.flags=DRM_CLOEXEC|DRM_RDWR,.fd=-1};
   int r=ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD,&p);
   int saved=errno;
   put_gem(fd,handle);
   errno=saved;
   return r?-1:p.fd;
}
static inline int alloc_gpu(int fd,uint64_t bytes) {
   if(!bytes || bytes>DXGDRM_MAX_SIZE){errno=EINVAL;return -1;}
   if(is_name(fd,"dxgdrm")){
      struct dxgdrm_create c={.size=bytes};
      if(ioctl(fd,DRM_IOCTL_DXGDRM_CREATE,&c))return -1;
      return export_gem(fd,c.handle);
   }
   if(!is_name(fd,"vgem")){errno=ENODEV;return -1;}
   struct drm_mode_create_dumb c={.width=1024,.height=(bytes+4095)/4096,.bpp=32};
   if(ioctl(fd,DRM_IOCTL_MODE_CREATE_DUMB,&c))return -1;
   if(c.size<bytes){put_gem(fd,c.handle);errno=ERANGE;return -1;}
   return export_gem(fd,c.handle);
}
static inline int alloc_linear_keep(int fd,uint64_t bytes,int *keep) {
   int out=alloc_gpu(fd,bytes);
   if(out>=0 || !is_name(fd,"vgem"))return out;
   /* Only visit a primary node belonging to this vgem render device. */
   struct stat node,owner,peer;
   char p[96];
   if(fstat(fd,&node) || !S_ISCHR(node.st_mode))return -1;
   snprintf(p,sizeof p,"/sys/dev/char/%u:%u/device",major(node.st_rdev),minor(node.st_rdev));
   if(stat(p,&owner))return -1;
   for(unsigned i=0;i<64;i++){
      snprintf(p,sizeof p,"/sys/class/drm/card%u/device",i);
      if(stat(p,&peer)||peer.st_ino!=owner.st_ino||peer.st_dev!=owner.st_dev)continue;
      snprintf(p,sizeof p,"/dev/dri/card%u",i);
      int primary=open(p,O_RDWR|O_CLOEXEC);
      if(primary<0)return -1;
      if(is_name(primary,"vgem"))out=alloc_gpu(primary,bytes);
      int saved=errno;
      if(out>=0 && keep)*keep=primary;
      else close(primary);
      errno=saved;
      return out;
   }
   errno=ENODEV;
   return -1;
}
static inline int alloc_linear(int fd,uint64_t bytes){
   return alloc_linear_keep(fd,bytes,NULL);
}
static inline int sync_dma(int fd,uint64_t flags){
   struct dma_buf_sync s={.flags=flags};
   int rc;do rc=ioctl(fd,DMA_BUF_IOCTL_SYNC,&s);while(rc<0 && errno==EINTR);
   return rc;
}



