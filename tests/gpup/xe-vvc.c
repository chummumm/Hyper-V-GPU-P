// SPDX-License-Identifier: MIT
// Assemble and inspect commands in ordinary RAM. Never pass test addresses
// or captured records to a render node. Optional inputs from vvc-ffmpeg.c.
#include <stdarg.h>
#include <sys/ioctl.h>
static int submit_mock(int, unsigned long, ...);
#define ioctl submit_mock
#include "../../native/gpup/driver.c"
#undef ioctl
#include "gpup_policy.h"
#ifdef GPUP_TEST_VVCP_MASKS
#include "vvcp-masks.h"
#endif

static struct session *active;
static __u64 timeline;


static unsigned frames, slices, maximum, types[3], rejected, resized, weighted;

static struct session *start(unsigned version, unsigned w, unsigned h, bool tenbit) {
   struct session *s=calloc(1,sizeof *s);
   assert(s && pthread_mutex_init(&s->lock,NULL)==0);
   s->hw=gpup_lookup(0x8086,version==200 ? 0x64a0 : version==300 ? 0xb080 : 0xd750);
   assert(s->hw && s->hw->family->verx10==version);
   s->packets=packets_for(s->hw->family->video);
   assert(s->packets && s->packets->decode_vvc);
   s->video=video_backend(s->hw->family->video);
   s->gpu.hw=s->hw;
   s->gpu.role=s->gpu.purpose=GPUP_DECODE;
   s->gpu.fd=27;
   s->gpu.context.v=1;
   s->gpu.fence.info.monitored_fence.fence_gpu_virtual_address=UINT64_C(0x80000000);
   s->gpu.fence.info.monitored_fence.fence_cpu_virtual_address=&timeline;
   assert(!active && s->video);
   active=s;
   timeline=0;
   s->gpu.extended_decode=s->can_decode=true;
   s->dec.depth=1;
   s->codec=VVC_CONFIG;
   s->tenbit=tenbit;
   s->width=align_to(w,16);
   s->height=align_to(h,16);
   s->pitch=align_to(s->width*(1+tenbit),128);
   s->uv=align_to(s->height,32);
   s->surface=align_to(s->pitch*(s->uv+align_to(s->height/2,32)),UNIT);
   s->gpu.span=vvc_memory(s->width,s->height,&s->stride);
   s->gpu.mem=aligned_alloc(UNIT,s->gpu.span);
   assert(s->gpu.mem);
   memset(s->gpu.mem+marker_offset(&s->gpu)-4,0,16);
   for (unsigned i=1; i<=MAX_SURFACES; ++i) {
      s->used[i]=true;
      s->destinations[i].fd=-1;
      s->views[i].layout=(struct video_layout){
         .width=s->width,.height=s->height,.tenbit=tenbit,.pitch=s->pitch,
         .uv=s->uv*s->pitch,.size=s->surface,
      };
      s->frames[i].addr=UINT64_C(0x100000000)+i*UINT64_C(0x2000000);
      s->frames[i].alloc.v=i;
      s->frames[i].size=s->surface;
   }
   return s;
}
static void clear(struct session *s) {
   struct VADriverContext c={.pDriverData=s};
   for (unsigned i=1; i<SLOTS; ++i)
      if (s->b[i].data) assert(!drop_buffer(&c,i));
   s->ready=false;
   assert(!s->target);
}
static void finish(struct session *s) {
   assert(active==s && !retire_decodes(s,s->dec.count,VA_TIMEOUT_INFINITE));
   assert(timeline==s->gpu.done && !s->gpu.pending);
   if (s->target) s->target=0; // rejected input
   clear(s);
   active=NULL;
   free(s->gpu.mem);
   pthread_mutex_destroy(&s->lock);
   free(s);
}
static void add(struct session *s, unsigned id, VABufferType type, void *p, unsigned len) {
   struct VADriverContext c={.pDriverData=s};
   VABufferID buf;
   assert(id && id<=MAX_SURFACES && (!s->target || s->target==id));
   if (!s->target) assert(!begin(&c,1,id));
   assert(!buffer(&c,1,type,len,1,p,&buf) && !render(&c,1,&buf,1));
}
static uint64_t addr(const uint32_t *dw) {
   return (uint64_t)dw[1]<<32 | dw[0];
}
static void verify(const struct session *s, unsigned words) {
   const uint32_t *base=(void *)s->gpu.mem, *p=base, *end=p+words;
   assert(words>335 && words<=VVC_WORDS);
   assert((end[-1]&0x800110)==0x800110);
   while (p<end && *p!=0x73ca0001) ++p;
   assert(p+11<end && p[1]==1 && p[4]==0x73c00004 && p[5]==96);
#ifdef GPUP_TEST_VVCP_MASKS
   // The two MFX_WAIT packets around PIPE_MODE_SELECT are genxml commands.
   assert(vvcp_validate(p,end-p)==3 && vvcp_validate(p+4,end-p-4)==6);
   const uint32_t *packet=p+11;
   while (packet<end-2) packet+=vvcp_validate(packet,end-2-packet);
   assert(packet==end-2);
#endif
   p+=11;
   unsigned surfaces=0;
   while (p+5<end && *p==0x73c10003) {
      assert(p[1]==((s->pitch-1) | (surfaces?16+surfaces:0)<<27));
      assert(p[2]==(s->uv | (s->tenbit?13u:4u)<<27));
      p+=5;
      ++surfaces;
   }
   assert((surfaces==1 || surfaces==16) && p+184+4+91+33<end && *p==0x73c200b6);
   assert(addr(p+1)==s->frames[s->target].addr);
   for (unsigned i=0; i<61; ++i) {
      uintptr_t a=addr(p+1+3*i);
      assert(!(a%(unsigned)UNIT) && p[3+3*i]==(i<16 ? 0x6002u : 2u));
      if (i<16) {
         unsigned j=1;
         for (;j<=MAX_SURFACES && s->frames[j].addr!=a; ++j) {}
         assert(j<=MAX_SURFACES && (j==s->target || (s->dec.reads&(1u<<(j-1)))));
      } else {
         assert(a>=(uintptr_t)base+VVC_POOL && a<(uintptr_t)base+s->gpu.span);
      }
   }
   p+=184;
   assert(*p==0x73c30002 && addr(p+1)==(uintptr_t)base+VVC_INPUT);
   p+=4;
   assert(*p==0x73c40059);
   for (unsigned i=0;i<15;++i) resized+=p[5+6*i]!=0x40004000;
   p+=91;
   const VAPictureParameterBufferVVC *pic=(void *)s->b[s->par].data;
   assert(*p==0x73d0001f && p[9]==(pic->pps_pic_width_in_luma_samples |
          (uint32_t)pic->pps_pic_height_in_luma_samples<<16));
   p+=33;
   unsigned datasets=0, states=0, tiles=0;
   for (;p<end-5;) {
      unsigned length=(*p&4095)+2;
      assert(length<=(unsigned)(end-5-p));
      switch (*p) {
      case 0x73d4002e:
         assert((p[1]>>31)==(states+1==s->ns));
         states++;
         break;
      case 0x73d2000f: break;
      case 0x73d3002e: weighted++; break;
      case 0x73e00001: {
         assert(datasets<s->nd);
         const struct buffer *data=s->b+s->vvc.request.data[datasets];
         const VASliceParameterBufferVVC *sl=(void *)s->b[s->vvc.request.slice[datasets]].data;
         assert(p[1] && p[1]<=VVC_STREAM_SIZE && p[2]<=VVC_STREAM_SIZE-p[1]);
         assert(p[1]==sl->slice_data_size-sl->slice_data_byte_offset);
         assert(!memcmp(s->gpu.mem+VVC_INPUT+p[2],
                        data->data+sl->slice_data_offset+sl->slice_data_byte_offset,p[1]));
         datasets++;
         break;
      }
      case 0x73d50003: assert(p[2]>>16 && (p[2]&65535)); tiles++; break;
      default: assert(!"unexpected VVCP opcode");
      }
      p+=length;
   }
   assert(p==end-5 && p[0]==0x73ca0001 && p[2]==4);
   assert(states==s->ns && datasets==states && tiles>=states);
   slices+=states;
   if (states>maximum) maximum=states;
}

// Emulate only the final WDDM submission and completion. Use the real
// BeginPicture/RenderPicture/EndPicture, retirement and marker checks.
static int submit_mock(int fd, unsigned long op, ...) {
   assert(active && fd==27 && op==DRM_IOCTL_GPUP_SUBMIT);
   va_list args;
   va_start(args,op);
   struct gpup_request *r=va_arg(args,struct gpup_request *);
   va_end(args);
   assert(r->operation==GPUP_OP_SUBMITCOMMAND);
   const struct d3dkmt_submitcommand *q=(const void *)(uintptr_t)r->payload;
   struct gpu *g=&active->gpu;
   assert(q->broadcast_context_count==1 && q->broadcast_context[0].v==g->context.v);
   assert(q->command_buffer==(uintptr_t)g->mem && q->command_length>=36 &&
          q->command_length<marker_offset(g) && !(q->command_length&7));
   const uint8_t *header=(const void *)(uintptr_t)q->priv_drv_data;
   assert(gpup_header_ok(header,q->priv_drv_data_size,1,q->command_buffer,q->command_length));
   __u64 signal[2];
   memcpy(signal,header+48,sizeof signal);
   assert(signal[0]==g->fence.info.monitored_fence.fence_gpu_virtual_address && signal[1]==timeline+1);
   const uint32_t *cmd=(const void *)g->mem;
   unsigned words=q->command_length/4-8;
   if (cmd[words]!=0x13004003) words--;
   assert(cmd[words]==0x13004003 && cmd[words+5]==0x05000000);
   assert(addr(cmd+words+1)==(uintptr_t)g->mem+marker_offset(g));
   assert(cmd[words+3]==signal[1] && cmd[words+4]==0x13579bdf);
   verify(active,words);
   memcpy(g->mem+marker_offset(g),cmd+words+3,8);
   timeline=signal[1];
   return 0;
}

static bool attempt(struct session *s) {
   struct VADriverContext c={.pDriverData=s};
   unsigned id=s->target, previous=s->vvc.active;
   const VASliceParameterBufferVVC *sl=(void *)s->b[s->sl[0]].data;
   // The VA VVC numbering is B=0, P=1, I=2. The driver counts P, B, I.
   unsigned type=sl->sh_slice_type<2 ? 1-sl->sh_slice_type : sl->sh_slice_type;
   unsigned submitted=type<3?s->submitted[type]:0;
   __u64 before=timeline;
   assert(s->ready && !s->vvc.refs[id].w);
   if (end(&c,1)) {
      assert(!s->vvc.refs[id].w && s->vvc.active==previous && timeline==before);
      rejected++;
      s->ready=true; // synthetic tests retry a rejected frame with corrected parameters
      return false;
   }
   assert(type<3 && s->submitted[type]==submitted+1);
   assert(timeline==before+1 && s->vvc.active!=previous);
   assert(s->valid[id] && s->vvc.refs[id].w==s->frame_width && s->vvc.refs[id].h==s->frame_height);
   types[type]++;
   frames++;
   clear(s);
   return true;
}
static void synthetic(unsigned version, bool ten) {
   struct session *s=start(version,3840,2160,ten);
   VAPictureParameterBufferVVC p={.CurrPic.picture_id=1,.pps_pic_width_in_luma_samples=3840,
      .pps_pic_height_in_luma_samples=2160,.sps_chroma_format_idc=1,.sps_bitdepth_minus8=ten?2:0,
      .sps_log2_ctu_size_minus5=2,.PicMiscFlags.fields.IntraPicFlag=1};
   uint8_t data[32]={2,5,3};
   VASliceParameterBufferVVC sl={.slice_data_size=32,.slice_data_byte_offset=3,.sh_slice_type=2};
   for (unsigned id=1; id<=2; ++id) {
      add(s,id,VAPictureParameterBufferType,&p,sizeof p);
      add(s,id,VASliceParameterBufferType,&sl,sizeof sl);
      add(s,id,VASliceDataBufferType,data,sizeof data);
      struct VADriverContext c={.pDriverData=s};
      VABufferID tile;
      uint16_t dims[]={29,16};
      assert(!buffer(&c,1,VATileBufferType,sizeof(uint16_t),2,dims,&tile));
      assert(!render(&c,1,&tile,1));
      if (id==1) {
         VAAlfDataVVC sets[2]={{.aps_adaptation_parameter_set_id=3},
                                {.aps_adaptation_parameter_set_id=5}};
         VABufferID alf;
         assert(!buffer(&c,1,VAAlfBufferType,sizeof(*sets),2,sets,&alf));
         assert(!render(&c,1,&alf,1));
         // Simulate a lost submission after a valid batch is built.
         unsigned type;
         assert(s->packets->decode_vvc(s,&type));
         assert(!s->vvc.active && !s->vvc.refs[1].w && !s->vvc.sets[0].alf_mask);
         assert(s->vvc.sets[1].alf_mask==40);
      }
      VASliceParameterBufferVVC *a=(void *)s->b[s->sl[0]].data;
      VAPictureParameterBufferVVC *b=(void *)s->b[s->par].data;
      a->slice_data_size=UINT32_MAX; assert(!attempt(s)); *a=sl;
      a->slice_data_byte_offset=32; assert(!attempt(s)); *a=sl;
      a->sh_slice_address=1; assert(!attempt(s)); *a=sl;
      a->sh_num_alf_aps_ids_luma=8; assert(!attempt(s)); *a=sl;
      b->sps_bitdepth_minus8=4; assert(!attempt(s)); *b=p;
      b->sps_log2_ctu_size_minus5=99; assert(!attempt(s)); *b=p;
      if (id==2) {
         a->RefPicList[0][0]=16; assert(!attempt(s)); *a=sl;
         b->ReferenceFrames[0].picture_id=2; assert(!attempt(s)); *b=p;
         b->ReferenceFrames[0].pic_order_cnt=1; assert(!attempt(s)); *b=p;
      }
      assert(attempt(s));
      assert(s->vvc.sets[s->vvc.active].alf_mask==40);
      p.PicMiscFlags.fields.IntraPicFlag=0;
      p.CurrPic.picture_id=2;
      p.CurrPic.pic_order_cnt=1;
      p.ReferenceFrames[0]=(VAPictureVVC){.picture_id=1};
      sl.sh_slice_type=1;
      sl.NumRefIdxActive[0]=1;
   }
   finish(s);
}
// Size the shared test pool to this stream's largest coded picture. The
// reference-picture resampling cases can change both axes mid-stream.
static bool read_header(FILE *in, uint32_t h[3]) {
   size_t n=fread(h,1,sizeof(*h)*3,in);
   if (!n && feof(in)) return false;
   assert(n==sizeof(*h)*3);
   assert((h[1]==UINT32_MAX && !h[2]) ||
          (h[1]!=UINT32_MAX && h[2] && h[2]<=VVC_STREAM_SIZE));
   return true;
}
static struct session *stream_pool(FILE *in, unsigned version) {
   uint32_t h[3];
   unsigned width=0, height=0, bits=0;
   while (read_header(in,h)) {
      if (h[1]!=VAPictureParameterBufferType) {
         assert(!fseek(in,h[2],SEEK_CUR));
         continue;
      }
      VAPictureParameterBufferVVC p;
      assert(h[2]==sizeof p && fread(&p,sizeof p,1,in)==1);
      assert(!bits || bits==8u+p.sps_bitdepth_minus8);
      bits=8+p.sps_bitdepth_minus8;
      if (width<p.pps_pic_width_in_luma_samples) width=p.pps_pic_width_in_luma_samples;
      if (height<p.pps_pic_height_in_luma_samples) height=p.pps_pic_height_in_luma_samples;
   }
   assert(width && width<=3840 && height && height<=2176 && (bits==8 || bits==10));
   assert(!fseek(in,0,SEEK_SET));
   return start(version,width,height,bits==10);
}
static bool replay(unsigned version,const char *path) {
   FILE *in=fopen(path,"rb");
   assert(in);
   struct session *s=stream_pool(in,version);
   uint32_t h[3];
   unsigned count=0;
   bool ok=true;
   while (read_header(in,h)) {
      if (h[1]==UINT32_MAX) {
         if (!attempt(s)) {
            fprintf(stderr,"gfx%u %s rejected frame %u\n",version,strrchr(path,'/')?strrchr(path,'/')+1:path,count);
            ok=false;
            break;
         }
         count++;
         continue;
      }
      void *p=malloc(h[2]);
      assert(p && fread(p,h[2],1,in)==1);
      add(s,h[0],h[1],p,h[2]);
      free(p);
   }
   assert(!ok || !s->target);
   finish(s);
   fclose(in);
   return ok && count;
}
int main(int argc, char **argv) {
   bool ok=true;
   assert(!gfx12_packets.decode_vvc && !gfx125_packets.decode_vvc);
   for (unsigned v=200; v<=350; v+=v==200?100:50) {
      if (argc==1) {synthetic(v,false); synthetic(v,true);}
      for (int i=1;i<argc;++i) if (!replay(v,argv[i])) ok=false;
   }
   printf("Xe2+Xe3+Xe3P VVC: %u frames (I/P/B %u/%u/%u), %u slices, max %u, %u weighted lists, "
          "%u scaled refs, %u rejected\n",frames,types[2],types[0],types[1],slices,maximum,weighted,resized,rejected);
   return ok?0:1;
}
