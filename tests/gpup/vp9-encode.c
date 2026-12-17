// SPDX-License-Identifier: MIT
// Raw 640x384 NV12 on stdin, 30 fps VP9 Profile 0 IVF on stdout.
// Use a regular input file. A short clip loops to exercise multiple GOPs.
#include <va/va.h>
#include <va/va_drm.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(op) do { VAStatus st=(op); if (st) { \
   fprintf(stderr,"%s failed: %s\n",#op,vaErrorStr(st)); exit(1); } } while (0)

static void put(const void *data, size_t n) {
   if (fwrite(data,1,n,stdout)!=n) exit(1);
}

int main(int argc, char **argv) {
   enum { W=640, H=384, FRAMES=180, FPS=30 };
   if (argc!=2) return 2;
   unsigned bps=strtoul(argv[1],NULL,10);
   int fd=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
   if (fd<0) return 1;
   VADisplay d=vaGetDisplayDRM(fd);
   int major,minor;
   if (!d) return 1;
   CHECK(vaInitialize(d,&major,&minor));
   VAConfigAttrib attr={VAConfigAttribRateControl,bps?VA_RC_CBR:VA_RC_CQP};
   VAConfigID cfg;
   CHECK(vaCreateConfig(d,VAProfileVP9Profile0,VAEntrypointEncSliceLP,&attr,1,&cfg));
   VASurfaceID surface[3];
   CHECK(vaCreateSurfaces(d,VA_RT_FORMAT_YUV420,W,H,surface,3,NULL,0));
   VAContextID ctx;
   CHECK(vaCreateContext(d,cfg,W,H,VA_PROGRESSIVE,surface,3,&ctx));
   VAImageFormat fmt={.fourcc=VA_FOURCC_NV12};
   VAImage image;
   CHECK(vaCreateImage(d,&fmt,W,H,&image));
   VABufferID coded;
   CHECK(vaCreateBuffer(d,ctx,VAEncCodedBufferType,W*H*2,1,NULL,&coded));
   const uint32_t ivf[]={0x46494b44,32<<16,0x30395056,W|(H<<16),FPS,1,FRAMES,0};
   put(ivf,sizeof ivf);
   uint64_t total=0;
   for (unsigned i=0;i<FRAMES;i++) {
      uint8_t *pixels;
      CHECK(vaMapBuffer(d,image.buf,(void **)&pixels));
      for (unsigned plane=0;plane<2;plane++) {
         for (unsigned y=0;y<((unsigned)H>>plane);y++) {
            uint8_t *row=pixels+image.offsets[plane]+y*image.pitches[plane];
            if (fread(row,1,W,stdin)!=W) {
               if (y || plane || !feof(stdin) || fseek(stdin,0,SEEK_SET) || fread(row,1,W,stdin)!=W) return 2;
            }
         }
      }
      CHECK(vaUnmapBuffer(d,image.buf));
      CHECK(vaPutImage(d,surface[0],image.image_id,0,0,W,H,0,0,W,H));
      CHECK(vaBeginPicture(d,ctx,surface[0]));
      VABufferID ids[4];
      int n=0;
      if (bps && !i) {
         struct { uint32_t type; VAEncMiscParameterRateControl value; } rate={
            .type=VAEncMiscParameterTypeRateControl,.value={.bits_per_second=bps,.target_percentage=100,.window_size=1000}};
         struct { uint32_t type; VAEncMiscParameterFrameRate value; } fps={
            .type=VAEncMiscParameterTypeFrameRate,.value={.framerate=FPS}};
         CHECK(vaCreateBuffer(d,ctx,VAEncMiscParameterBufferType,sizeof rate,1,&rate,&ids[n++]));
         CHECK(vaCreateBuffer(d,ctx,VAEncMiscParameterBufferType,sizeof fps,1,&fps,&ids[n++]));
      }
      int key=!(i%60);
      VAEncSequenceParameterBufferVP9 seq={.max_frame_width=W,.max_frame_height=H,.bits_per_second=bps};
      VAEncPictureParameterBufferVP9 p={.frame_width_src=W,.frame_height_src=H,.frame_width_dst=W,.frame_height_dst=H,
         .reconstructed_frame=surface[1+i%2],.coded_buf=coded,.refresh_frame_flags=key?255:1,.luma_ac_qindex=96};
      p.pic_flags.bits.frame_type=!key;
      p.pic_flags.bits.show_frame=1;
      p.pic_flags.bits.frame_parallel_decoding_mode=1;
      p.ref_flags.bits.ref_frame_ctrl_l0=!key;
      for (unsigned j=0;j<8;j++) p.reference_frames[j]=VA_INVALID_ID;
      if (!key) p.reference_frames[0]=surface[2-i%2];
      CHECK(vaCreateBuffer(d,ctx,VAEncSequenceParameterBufferType,sizeof seq,1,&seq,&ids[n++]));
      CHECK(vaCreateBuffer(d,ctx,VAEncPictureParameterBufferType,sizeof p,1,&p,&ids[n++]));
      CHECK(vaRenderPicture(d,ctx,ids,n));
      CHECK(vaEndPicture(d,ctx));
      CHECK(vaSyncBuffer(d,coded,VA_TIMEOUT_INFINITE));
      VACodedBufferSegment *out;
      CHECK(vaMapBuffer(d,coded,(void **)&out));
      if (!out || !out->buf || !out->size || out->next || out->bit_offset) return 1;
      const uint32_t frame[]={out->size,i,0};
      put(frame,sizeof frame);
      put(out->buf,out->size);
      total+=out->size;
      CHECK(vaUnmapBuffer(d,coded));
      for (int j=0;j<n;j++) CHECK(vaDestroyBuffer(d,ids[j]));
   }
   fprintf(stderr,"VP9 frames=%u target=%u measured=%lu\n",FRAMES,bps,(unsigned long)(total*8*FPS/FRAMES));
   CHECK(vaDestroyBuffer(d,coded));
   CHECK(vaDestroyImage(d,image.image_id));
   CHECK(vaDestroyContext(d,ctx));
   CHECK(vaDestroySurfaces(d,surface,3));
   CHECK(vaDestroyConfig(d,cfg));
   CHECK(vaTerminate(d));
   close(fd);
   return fflush(stdout)!=0;
}
