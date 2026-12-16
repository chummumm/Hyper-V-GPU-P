#define _GNU_SOURCE
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "gem.h"
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <pthread.h>
#include <sys/inotify.h>
#include <errno.h>
void *take_fence(void*);
void *retain_texture(void *);
void release_texture(void *);
void drop_fence(void*);
int finish_read(void*,uint64_t);
static uint64_t serial;
static pthread_cond_t ready=PTHREAD_COND_INITIALIZER;
struct shared {
   uint64_t cookie,values[4];
   unsigned pending,failed,rgb,ten;
   void *fences[4];
   void *texture, *sampled, *sampler;
   dev_t dev;
   ino_t ino;
   int dmabuf, nt, wd;
   unsigned width,height;
   struct shared *next;
};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct shared *head;
/* The browser can drop both its VA surface and GBM wrapper while a renderer
 * still owns a dup of the exported token. The DMA-BUF has one open file
 * description. A close notification follows its final file reference,
 * including references transferred via SCM_RIGHTS. No time-based eviction. */
static int watcher=-1,broken;
static unsigned live;
static void retire(int wd){
   pthread_mutex_lock(&lock);
   struct shared **slot=&head;
   while(*slot&&(*slot)->wd!=wd)slot=&(*slot)->next;
   struct shared *s=*slot;
   if(!s){pthread_mutex_unlock(&lock);return;}
   if(s->dmabuf>=0){broken=1;pthread_mutex_unlock(&lock);return;}
   *slot=s->next;--live;
   if(getenv("BR_AUDIT")&&!live)fprintf(stderr,"BR released all tokens\n");
   pthread_mutex_unlock(&lock);
   for(int i=0;i<4&&s->fences[i];i++)drop_fence(s->fences[i]);
   if(s->texture) release_texture(s->texture);
   if(s->sampled) release_texture(s->sampled);
   close(s->nt);free(s);
}
static void *collect(void *unused){
   (void)unused;
   struct inotify_event buf[64];
   for(;;){
      ssize_t bytes=read(watcher,buf,sizeof buf);
      if(bytes<0&&errno==EINTR)continue;
      if(bytes<=0)break;
      for(size_t i=0;i<(size_t)bytes/sizeof(*buf);i++){
         if(buf[i].mask&IN_Q_OVERFLOW)goto fail;
         if(buf[i].mask&IN_CLOSE)retire(buf[i].wd);
      }
   }
fail:
   pthread_mutex_lock(&lock);broken=1;pthread_mutex_unlock(&lock);
   fprintf(stderr,"BR failed token monitor\n");
   return NULL;
}
/* Runs under lock. libgpup-link is pinned for the GPU process lifetime. */
static int watch_token(int fd){
   if(broken||live>=384)return -1;
   if(watcher<0){
      pthread_t tid;
      watcher=inotify_init1(IN_CLOEXEC);
      if(watcher<0)return -1;
      if(pthread_create(&tid,NULL,collect,NULL)){
         close(watcher);watcher=-1;return -1;
      }
      pthread_detach(tid);
   }
   char path[64];
   snprintf(path,sizeof path,"/proc/self/fd/%d",fd);
   return inotify_add_watch(watcher,path,IN_CLOSE|IN_ONESHOT|IN_MASK_CREATE);
}

/* Keep only a validated, successfully used allocator. Handles are still
 * closed immediately after PRIME export. The fd is CLOEXEC and belongs
 * to this process, never to an application-provided GBM device. */
static pthread_mutex_t alloc_lock=PTHREAD_MUTEX_INITIALIZER;
static int alloc_token(uint64_t size){
   static int cached=-1;
   pthread_mutex_lock(&alloc_lock);
   int fd=-1;
   if(cached>=0){
      fd=alloc_gpu(cached,size);
      if(fd>=0)goto done;
      close(cached);cached=-1;
   }
   for(int i=128;i<144;i++){
      char path[48];snprintf(path,sizeof path,"/dev/dri/renderD%d",i);
      int d=open(path,O_RDWR|O_CLOEXEC);
      if(d<0)continue;
      int primary=-1;
      fd=alloc_linear_keep(d,size,&primary);
      if(fd<0){close(d);continue;}
      cached=primary>=0?primary:d;
      if(d!=cached)close(d);
      if(getenv("BR_AUDIT"))fprintf(stderr,"BR allocator node=%d primary=%d\n",i,primary>=0);
      break;
   }
done:
   pthread_mutex_unlock(&alloc_lock);
   return fd;
}
static void *link_420(int nt,unsigned width,unsigned height,int *token,unsigned ten){
   struct stat st;
   struct shared *s=calloc(1,sizeof(*s));
   if(!s)return NULL;
   // A private modifier names the D3D12 texture. Give its lazy GEM
   // object the logical size of both planes for PRIME size checks.
   if(!width||!height||width>8192||height>8192||((width|height)&1)){
      free(s);return NULL;
   }
   const uint64_t logical=(uint64_t)width*(height+height/2)*(1u+ten);
   int fd=alloc_token(logical);
   if(fd<0){free(s);return NULL;}
   if(fstat(fd,&st)){close(fd);free(s);return NULL;}
   s->dev=st.st_dev;s->ino=st.st_ino;
   s->dmabuf=fd;s->nt=nt;s->width=width;s->height=height;s->ten=ten;
   pthread_mutex_lock(&lock);
   s->wd=watch_token(fd);
   if(s->wd<0){
      pthread_mutex_unlock(&lock);
      close(fd);free(s);return NULL;
   }
   ++live;
   s->cookie=++serial;s->next=head;head=s;
   pthread_mutex_unlock(&lock);
   *token=fd;
   return s;
}
void *link_nv12(int nt,unsigned w,unsigned h,int *t){return link_420(nt,w,h,t,0);}
void *link_p010(int nt,unsigned w,unsigned h,int *t){return link_420(nt,w,h,t,1);}
/* The publisher still owns the PRIME token here. Retire drops our reference
 * only after the last fd is gone. Each importer gets its own COM reference. */
void bind_video_texture(void *link, void *texture)
{
   struct shared *s = link;
   pthread_mutex_lock(&lock);
   if (!broken && !s->rgb && !s->texture)
      s->texture = retain_texture(texture);
   pthread_mutex_unlock(&lock);
}

/* A different D3D12 device must open the shared handle once. Reuse its
 * validated import for the other plane and subsequent views. Keep at most
 * one consumer per token. A device mismatch always takes the fd path. */
void remember_video_import(uint64_t cookie, void *device, void *texture)
{
   pthread_mutex_lock(&lock);
   for (struct shared *s = head; s && !broken; s = s->next) {
      if (s->cookie == cookie && !s->rgb && !s->sampled) {
         s->sampled = retain_texture(texture);
         s->sampler = device; /* kept alive by sampled */
         break;
      }
   }
   pthread_mutex_unlock(&lock);
}

void *acquire_video_texture(uint64_t cookie, void *device)
{
   void *texture = NULL;
   pthread_mutex_lock(&lock);
   for (struct shared *s = head; s && !broken; s = s->next) {
      if (s->cookie != cookie || s->rgb)
         continue;
      void *candidate = s->sampler == device ? s->sampled : s->texture;
      if (candidate)
         texture = retain_texture(candidate);
      break;
   }
   pthread_mutex_unlock(&lock);
   return texture;
}

void unlink_nv12(void *arg){
   struct shared *s=arg;
   pthread_mutex_lock(&lock);
   struct shared **p=&head;
   while(*p&&*p!=s)p=&(*p)->next;
   int fd=-1;
   if(*p){fd=s->dmabuf;s->dmabuf=-1;}
   pthread_mutex_unlock(&lock);
   if(fd>=0)close(fd);
}
static int open_420(int fd,unsigned *width,unsigned *height,unsigned ten) {
   struct stat st;
   if(fstat(fd,&st))return -1;
   int result=-1;
   pthread_mutex_lock(&lock);
   for(struct shared *p=head;p;p=p->next){
      if(!p->rgb&&p->ten==ten&&!broken&&st.st_dev==p->dev&&st.st_ino==p->ino){
         if(p->dmabuf<0&&getenv("BR_AUDIT"))fprintf(stderr,"BR late import\n");
         *width=p->width;*height=p->height;
         result=fcntl(p->nt,F_DUPFD_CLOEXEC,3);
         break;
      }
   }
   pthread_mutex_unlock(&lock);
   return result;
}

int open_nv12(int fd,unsigned *w,unsigned *h){return open_420(fd,w,h,0);}
int open_p010(int fd,unsigned *w,unsigned *h){return open_420(fd,w,h,1);}
/* The caller retains its dup of the PRIME fd for the lifetime of the
 * new VA surface. This keeps the entry (and its GL reader fences) live. */
void *video_link_from_fd(int fd) {
   struct stat st;
   if(fstat(fd,&st))return NULL;
   struct shared *out=NULL;
   pthread_mutex_lock(&lock);
   for(struct shared *p=head;p;p=p->next)
      if(!broken&&!p->rgb&&st.st_dev==p->dev&&st.st_ino==p->ino){out=p;break;}
   pthread_mutex_unlock(&lock);
   return out;
}
uint64_t sampler_cookie(int fd){
   struct stat st;if(fstat(fd,&st))return 0;
   uint64_t id=0;
   pthread_mutex_lock(&lock);
   for(struct shared *p=head;p;p=p->next)
      if(!broken&&st.st_dev==p->dev&&st.st_ino==p->ino){id=p->cookie;break;}
   pthread_mutex_unlock(&lock);
   return id;
}
void read_batch(uint64_t id,int start,void *fence,uint64_t value){
   pthread_mutex_lock(&lock);
   for(struct shared *p=head;p;p=p->next){
      if(id!=p->cookie)continue;
      if(start){p->pending++;break;}
      if(!p->pending||!fence){p->failed=1;pthread_cond_broadcast(&ready);break;}
      int j=0;
      for(;j<4;j++){
         if(!p->fences[j])p->fences[j]=take_fence(fence);
         if(p->fences[j]==fence){
            if(p->values[j]<value)p->values[j]=value;
            break;
         }
      }
      if(j==4)p->failed=1;
      if(!--p->pending)pthread_cond_broadcast(&ready);
      break;
   }
   pthread_mutex_unlock(&lock);
}
/* The client serializes BeginPicture and DestroySurfaces. Never wait for
 * GPU completion under this lock. Check for new submissions after waiting. */
int before_write(void *arg){
   struct shared *s=arg;void *copy[4];uint64_t values[4];
   int total=0;
   struct timespec until;clock_gettime(CLOCK_REALTIME,&until);
   until.tv_sec++;
   for(int attempt=0;attempt<4;attempt++){
      pthread_mutex_lock(&lock);
      while(s->pending&&!s->failed)
         if(pthread_cond_timedwait(&ready,&lock,&until)){pthread_mutex_unlock(&lock);return -1;}
      if(s->failed){pthread_mutex_unlock(&lock);return -1;}
      if(attempt&&!memcmp(values,s->values,sizeof values)){pthread_mutex_unlock(&lock);return total;}
      memcpy(copy,s->fences,sizeof copy);memcpy(values,s->values,sizeof values);
      pthread_mutex_unlock(&lock);
      if(!copy[0])return -2;
      for(int j=0;j<4&&copy[j];j++){
         int n=finish_read(copy[j],values[j]);if(n<0)return -1;
         total+=n;
      }
   }
   return -1;
}




#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
extern int create_shared_rgba(void *,unsigned,unsigned);

static int private_endpoint(struct sockaddr_un *addr){
   const char *dir=getenv("XDG_RUNTIME_DIR");
   struct stat st;
   if(!dir||*dir!='/'||stat(dir,&st)||!S_ISDIR(st.st_mode)||
      st.st_uid!=geteuid()||(st.st_mode&0077))return -1;
   addr->sun_family=AF_UNIX;
   int n=snprintf(addr->sun_path,sizeof addr->sun_path,"%s/dxg-rt",dir);
   return n>0&&n<(int)sizeof addr->sun_path?0:-1;
}
static int local_peer(int conn){
   struct ucred peer; socklen_t n=sizeof(peer);
   struct timeval tv={.tv_usec=400000};
   return !getsockopt(conn,SOL_SOCKET,SO_PEERCRED,&peer,&n)&&peer.uid==geteuid()&&
      !setsockopt(conn,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv)&&
      !setsockopt(conn,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
}
static int exchange_fd(int s,int pass){
   union {struct cmsghdr align;unsigned char data[CMSG_SPACE(2*sizeof(int))];} hdr={0};
   char c='r';
   struct iovec iov={&c,1};
   struct msghdr msg={.msg_iov=&iov,.msg_iovlen=1,.msg_control=hdr.data,.msg_controllen=sizeof hdr.data};
   if(pass>=0){
      msg.msg_controllen=CMSG_SPACE(sizeof(int));
      struct cmsghdr *h=CMSG_FIRSTHDR(&msg);
      h->cmsg_level=SOL_SOCKET;h->cmsg_type=SCM_RIGHTS;h->cmsg_len=CMSG_LEN(sizeof(int));
      memcpy(CMSG_DATA(h),&pass,sizeof pass);
      return sendmsg(s,&msg,MSG_NOSIGNAL)==1?0:-1;
   }
   int received=-1;
   if(recvmsg(s,&msg,MSG_CMSG_CLOEXEC)!=1)return -1;
   int bad=c!='r'||(msg.msg_flags&(MSG_CTRUNC|MSG_TRUNC));
   for(struct cmsghdr *h=CMSG_FIRSTHDR(&msg);h;h=CMSG_NXTHDR(&msg,h)){
      if(h->cmsg_level!=SOL_SOCKET||h->cmsg_type!=SCM_RIGHTS)continue;
      for(size_t i=0;i+sizeof(int)<=h->cmsg_len-CMSG_LEN(0);i+=sizeof(int)){
         int fd; memcpy(&fd,CMSG_DATA(h)+i,sizeof(fd));
         if(received>=0){bad=1;close(fd);}else received=fd;
      }
   }
   if(bad&&received>=0){close(received);return -1;}
   return received;
}
static int lookup_rgba(const struct stat *st){
   for(struct shared *p=head;p;p=p->next)
      if(p->rgb&&p->dev==st->st_dev&&p->ino==st->st_ino)
         return fcntl(p->nt,F_DUPFD_CLOEXEC,3);
   return -1;
}
static void *deliver_rgba(void *arg){
   int sock=(int)(intptr_t)arg;
   for(;;){
      int peer=accept4(sock,NULL,NULL,SOCK_CLOEXEC);
      if(peer<0){if(errno==EINTR)continue;break;}
      if(local_peer(peer)){
         int token=exchange_fd(peer,-1);
         if(token>=0){
            struct stat st;
            if(!fstat(token,&st)){
               pthread_mutex_lock(&lock);
               int nt=lookup_rgba(&st);
               pthread_mutex_unlock(&lock);
               if(nt>=0){exchange_fd(peer,nt);close(nt);}
            }
            close(token);
         }
      }
      close(peer);
   }
   close(sock);return NULL;
}
static int listener_started;
int shared_rgba(int token,unsigned w,unsigned h,void *device,int role){
   struct sockaddr_un addr={0};
   struct stat st;
   int out=-1;
   if(private_endpoint(&addr)||fstat(token,&st)||st.st_size<(int64_t)4*w*h)return -1;
   if(role=='r'){
      int s=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
      if(s<0)return -1;
      if(!connect(s,(struct sockaddr*)&addr,sizeof addr)&&local_peer(s)&&!exchange_fd(s,token))
         out=exchange_fd(s,-1);
      close(s);
      if(out<0)fprintf(stderr,"DXRGB import unavailable\n");
      return out;
   }
   if(role!='w')return -1;
   pthread_mutex_lock(&lock);
   if(!listener_started){
      int s=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
      if(s<0)goto done;
      pthread_t tid;
      if(bind(s,(struct sockaddr*)&addr,sizeof addr)||listen(s,8)||
         pthread_create(&tid,NULL,deliver_rgba,(void*)(intptr_t)s)){
         close(s);goto done;
      }
      pthread_detach(tid);
      listener_started=1;
   }
   out=lookup_rgba(&st);
   if(out>=0)goto done;
   struct shared *item=calloc(1,sizeof(*item));
   if(!item)goto done;
   item->nt=create_shared_rgba(device,w,h);
   if(item->nt<0){free(item);goto done;}
   item->wd=watch_token(token);
   if(item->wd<0){close(item->nt);free(item);goto done;}
   item->rgb=1;item->dmabuf=-1;item->dev=st.st_dev;item->ino=st.st_ino;
   item->next=head;head=item;live++;
   out=fcntl(item->nt,F_DUPFD_CLOEXEC,3);
done:
   pthread_mutex_unlock(&lock);
   if(out<0)fprintf(stderr,"DXRGB export unavailable %d\n",errno);
   return out;
}


