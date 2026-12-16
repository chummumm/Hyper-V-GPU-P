#define _GNU_SOURCE
#include "gbm_backend_abi.h"
#include "link.h"
#include "gem.h"
#include <pthread.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <sys/stat.h>
#include <drm.h>
#include <drm_fourcc.h>
struct nv_device {
   struct gbm_device base;
   pthread_mutex_t mutex;
   struct nv_bo *first;
};
struct nv_bo {
   struct gbm_bo base;
   struct nv_bo *next;
   int fd;
   uint64_t mod,len;
};
static struct nv_bo *nv(struct gbm_bo *b){return (struct nv_bo*)b;}
static void dispose(struct gbm_bo *b){
   struct nv_device *d=(void*)b->gbm;
   pthread_mutex_lock(&d->mutex);
   struct nv_bo **slot=&d->first;
   while (*slot && *slot!=nv(b)) slot=&(*slot)->next;
   if(*slot)*slot=nv(b)->next;
   struct nv_bo *other=d->first;
   while(other && other->base.v0.handle.u32!=b->v0.handle.u32)other=other->next;
   if (!other)put_gem(d->base.v0.fd,b->v0.handle.u32);
   pthread_mutex_unlock(&d->mutex);
   close(nv(b)->fd);free(b);
}
static struct gbm_bo *wrap(struct gbm_device *g,unsigned w,unsigned h,unsigned pitch,int fd,uint64_t mod){
   struct nv_bo *b=calloc(1,sizeof(*b));
   if(!b){close(fd);return NULL;}
   struct nv_device *d=(void*)g;
   pthread_mutex_lock(&d->mutex);
   struct drm_prime_handle prime={.fd=fd};
   if(ioctl(g->v0.fd,DRM_IOCTL_PRIME_FD_TO_HANDLE,&prime)){
      pthread_mutex_unlock(&d->mutex);close(fd);free(b);return NULL;
   }
   b->base.gbm=g;b->fd=fd;b->mod=mod;b->len=mod?4096:(uint64_t)pitch*(h+(h+1)/2);
   b->base.v0=(struct gbm_bo_v0){.width=w,.height=h,.format=mod==DXG_RGBA_MOD?GBM_FORMAT_ABGR8888:mod==LOCAL_DXG_P010_MOD?DRM_FORMAT_P010:GBM_FORMAT_NV12,.stride=pitch,.handle.u32=prime.handle};
   b->next=d->first;
   d->first=b;
   pthread_mutex_unlock(&d->mutex);
   return &b->base;
}
static int supported(struct gbm_device *g,uint32_t fmt,uint32_t usage){
   if(getenv("GBM_AUDIT"))fprintf(stderr,"GBM supp %08x use=%x\n",fmt,usage);
   if(fmt==GBM_FORMAT_ABGR8888 && dxg_window())return !(usage&(GBM_BO_USE_CURSOR|GBM_BO_USE_PROTECTED|GBM_BO_USE_WRITE|GBM_BO_USE_LINEAR));
   /* Linear NV12 is CPU staging only. Skia cannot render into its planes
    * through EGL. Reject linear scanout at allocation time so clients can
    * choose a mappable upload before they submit an empty frame. Keep
    * private-modifier decode imports and ordinary linear uploads working. */
   if (fmt == GBM_FORMAT_NV12 && (usage & GBM_BO_USE_LINEAR) &&
       (usage & GBM_BO_USE_SCANOUT))
      return 0;
   return (fmt==GBM_FORMAT_NV12||fmt==DRM_FORMAT_P010)&&!(usage&(GBM_BO_USE_CURSOR|GBM_BO_USE_RENDERING|GBM_BO_USE_PROTECTED));
}
static int planes(struct gbm_device *g,uint32_t fmt,uint64_t m){if(fmt==GBM_FORMAT_ABGR8888&&dxg_window()&&m==DXG_RGBA_MOD)return 1;if(fmt==DRM_FORMAT_P010)return m==LOCAL_DXG_P010_MOD?2:0;return fmt==GBM_FORMAT_NV12&&(m==0||m==LOCAL_DXG_NV12_MOD)?2:0;}
static struct gbm_bo *create(struct gbm_device *g,uint32_t w,uint32_t h,uint32_t fmt,uint32_t use,const uint64_t *mods,unsigned count){
   if(getenv("GBM_AUDIT"))fprintf(stderr,"GBM create %08x %ux%u use=%x mods=%u\n",fmt,w,h,use,count);
   if(!supported(g,fmt,use)||!w||!h||w>8192||h>8192)return NULL;
   if(fmt==GBM_FORMAT_ABGR8888) {
      if(count){unsigned i=0;while(i<count&&mods[i]!=DXG_RGBA_MOD)i++;if(i==count)return NULL;}
      int fd=alloc_linear(g->v0.fd,4ull*w*h);
      return fd<0?NULL:wrap(g,w,h,w*4,fd,DXG_RGBA_MOD);
   }
   if(fmt==DRM_FORMAT_P010)return NULL;
   if(count){unsigned i=0;while(i<count&&mods[i])i++;if(i==count)return NULL;}
   uint32_t pitch=(w+63)&~63;
   if((w|h)&1)return NULL;
   int fd=alloc_linear(g->v0.fd,(uint64_t)pitch*(h+h/2));
   return fd<0?NULL:wrap(g,w,h,pitch,fd,0);
}
static struct gbm_bo *import(struct gbm_device *g,uint32_t type,void *buffer,uint32_t flags){
   if(type!=GBM_BO_IMPORT_FD_MODIFIER||!buffer)return NULL;
   struct gbm_import_fd_modifier_data *p=buffer;
   if(getenv("GBM_AUDIT"))fprintf(stderr,"GBM import %08x %ux%u use=%x planes=%u\n",p->format,p->width,p->height,flags,p->num_fds);
   if(p->format==GBM_FORMAT_ABGR8888 && p->modifier==DXG_RGBA_MOD && dxg_window()){
      struct stat st;
      if(!supported(g,p->format,flags)||p->num_fds!=1||p->offsets[0]||!p->width||!p->height||
         p->width>8192||p->height>8192||p->strides[0]!=(int)p->width*4||
         fstat(p->fds[0],&st)||st.st_size<(int64_t)4*p->width*p->height)return NULL;
      int fd=fcntl(p->fds[0],F_DUPFD_CLOEXEC,3);
      return fd<0?NULL:wrap(g,p->width,p->height,p->width*4,fd,DXG_RGBA_MOD);
   }
   if(!supported(g,p->format,flags)||!p->width||!p->height||
      p->width>8192||p->height>8192||((p->width|p->height)&1))return NULL;
   if(p->num_fds!=2 && !(p->num_fds==1&&!p->modifier))return NULL;
   struct stat a,b;
   if(fstat(p->fds[0],&a))return NULL;
   if(p->num_fds==2 && (fstat(p->fds[1],&b)||a.st_ino!=b.st_ino||a.st_dev!=b.st_dev))return NULL;
   const int ten=p->format==DRM_FORMAT_P010;
   if (!p->modifier) {
      if(ten)return NULL;
      unsigned pitch=p->strides[0];
      uint64_t off=(uint64_t)pitch*p->height;
      if((pitch & 1)||pitch<p->width||pitch>65536||pitch!=(unsigned)p->strides[1]||
         p->offsets[0]||p->offsets[1]<0||off!=(unsigned)p->offsets[1]||
         a.st_size<0||(uint64_t)a.st_size<off+off/2)return NULL;
      int fd=fcntl(p->fds[0],F_DUPFD_CLOEXEC,3);
      return fd<0?NULL:wrap(g,p->width,p->height,pitch,fd,0);
   }
   if(p->modifier!=(ten?LOCAL_DXG_P010_MOD:LOCAL_DXG_NV12_MOD))return NULL;
   int (*lookup)(int,unsigned *,unsigned *)=gpup_sym(ten?"open_p010":"open_nv12");
   unsigned w=0,h=0;
   int s=lookup?lookup(p->fds[0],&w,&h):-1;
   if(s<0)return NULL;
   close(s);
   if (w>8192||h>8192||w<p->width||h<p->height||((w|h)&1)||
      a.st_size<0||(uint64_t)a.st_size<(uint64_t)w*(h+h/2)*(1u+ten)||
      p->offsets[0]||p->offsets[1]||
      p->strides[0]!=w*(1u+ten)||p->strides[1]!=w*(1u+ten))return NULL;
   int fd=fcntl(p->fds[0],F_DUPFD_CLOEXEC,3);
   return fd>=0?wrap(g,p->width,p->height,w*(1u+ten),fd,p->modifier):NULL;
}
static uint32_t pitch(struct gbm_bo*b,int p){return p>=0&&p<(nv(b)->mod==DXG_RGBA_MOD?1:2)?b->v0.stride:0;}
static uint32_t offset(struct gbm_bo*b,int p){return p==1&&!nv(b)->mod?b->v0.stride*b->v0.height:0;}
static int count(struct gbm_bo*b){return nv(b)->mod==DXG_RGBA_MOD?1:2;}
static int dupfd(struct gbm_bo*b){return fcntl(nv(b)->fd,F_DUPFD_CLOEXEC,3);}
static int plane_fd(struct gbm_bo*b,int p){return p>=0&&p<(nv(b)->mod==DXG_RGBA_MOD?1:2)?dupfd(b):-1;}
static union gbm_bo_handle handle(struct gbm_bo*b,int p){return b->v0.handle;}
static uint64_t mod(struct gbm_bo*b){return nv(b)->mod;}
struct nv_mapping { void *ptr; unsigned access; };
static void *map(struct gbm_bo*b,uint32_t x,uint32_t y,uint32_t w,uint32_t h,uint32_t flags,uint32_t *stride,void**data){
   if(nv(b)->mod||!stride||!data||!w||!h||w>b->v0.width||h>b->v0.height||
      x>b->v0.width-w||y>b->v0.height-h||!(flags&GBM_BO_TRANSFER_READ_WRITE))return NULL;
   struct nv_mapping *m=calloc(1,sizeof(*m));
   if(!m)return NULL;
   m->access=(flags&GBM_BO_TRANSFER_READ?DMA_BUF_SYNC_READ:0)|
             (flags&GBM_BO_TRANSFER_WRITE?DMA_BUF_SYNC_WRITE:0);
   int prot=(flags&GBM_BO_TRANSFER_READ?PROT_READ:0)|
            (flags&GBM_BO_TRANSFER_WRITE?PROT_WRITE:0);
   m->ptr=mmap(NULL,nv(b)->len,prot,MAP_SHARED,nv(b)->fd,0);
   if(m->ptr==MAP_FAILED){free(m);return NULL;}
   if(sync_dma(nv(b)->fd,DMA_BUF_SYNC_START|m->access)){
      munmap(m->ptr,nv(b)->len);free(m);return NULL;
   }
   *stride=b->v0.stride;*data=m;
   return (char*)m->ptr+y*(*stride)+x;
}
static void unmap(struct gbm_bo*b,void *opaque){
   struct nv_mapping *m=opaque;
   if(!m)return;
   if(sync_dma(nv(b)->fd,DMA_BUF_SYNC_END|m->access))
      fprintf(stderr,"DXG GBM sync failed\n");
   munmap(m->ptr,nv(b)->len);free(m);
}
static int wr(struct gbm_bo*b,const void*ptr,size_t n){errno=ENOSYS;return -1;}
static void drop(struct gbm_device*g){pthread_mutex_destroy(&((struct nv_device*)g)->mutex);free(g);}
static struct gbm_surface* surface(struct gbm_device*g,uint32_t w,uint32_t h,uint32_t format,uint32_t flags,const uint64_t*mods,unsigned n){errno=ENOSYS;return NULL;}
static struct gbm_device *device(int fd,uint32_t ver){
   if(!is_name(fd,"dxgdrm") && !(gpup_on()&&is_name(fd,"vgem")))return NULL;
   struct nv_device *d=calloc(1,sizeof(*d));if(!d)return NULL;
   if(pthread_mutex_init(&d->mutex,NULL)){free(d);return NULL;}
   struct gbm_device*g=&d->base;
   g->v0=(struct gbm_device_v0){.backend_version=ver,.name="gpup",.fd=fd,.destroy=drop,.is_format_supported=supported,.get_format_modifier_plane_count=planes,
     .bo_create=create,.bo_import=import,.bo_map=map,.bo_unmap=unmap,.bo_write=wr,.bo_get_fd=dupfd,.bo_get_planes=count,.bo_get_handle=handle,
     .bo_get_plane_fd=plane_fd,.bo_get_stride=pitch,.bo_get_offset=offset,.bo_get_modifier=mod,.bo_destroy=dispose,.surface_create=surface};
   if(getenv("BR_AUDIT"))fprintf(stderr,"GPP GBM device\n");
   return g;
}
static struct gbm_backend backend={.v0={.backend_version=GBM_BACKEND_ABI_VERSION,.backend_name="gpup",.create_device=device}};
struct gbm_backend *gbmint_get_backend(const struct gbm_core*c){return &backend;}






