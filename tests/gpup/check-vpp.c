// SPDX-License-Identifier: MIT
// Standalone VA test. No media file, application profile or private driver API.
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_vpp.h>

#define VA(call) do { VAStatus rc = (call); if (rc) { \
   fprintf(stderr,"%d %s: %s\n",__LINE__,#call,vaErrorStr(rc)); exit(1); } } while (0)
enum { W = 320, H = 192 };
static VADisplay display;
static VAContextID ctx;
static unsigned frames, samples, peak;

static VASurfaceID surface(unsigned format) {
   VASurfaceID s;
   VA(vaCreateSurfaces(display, format, W, H, &s, 1, NULL, 0));
   return s;
}

static VAImage image(uint32_t fourcc) {
   VAImageFormat fmt = {.fourcc = fourcc};
   VAImage i;
   VA(vaCreateImage(display, &fmt, W, H, &i));
   return i;
}

// Four quadrants surrounded by a bright border outside the requested crop.
static int pattern(int x, int y, int c, int pq) {
   if (x < 32 || x >= W-32 || y < 16 || y >= H-16) return 235;
   if (c) return pq ? 128 : c == 1 ? 96 : 152;
   return 48 + (x >= W/2)*40 + (y >= H/2)*80;
}

static void fill(VASurfaceID s, int ten, int pq, int layer) {
   VAImage i = image(layer ? VA_FOURCC_BGRA : ten ? VA_FOURCC_P010 : VA_FOURCC_NV12);
   void *ptr;
   VA(vaMapBuffer(display, i.buf, &ptr));
   for (int p = 0; p < (layer ? 1 : 2); p++)
      for (int y = 0; y < H >> p; y++) {
         uint8_t *row = (uint8_t *)ptr + i.offsets[p] + y*i.pitches[p];
         for (int x = 0; x < W; x++) {
            int v = pattern(x, y << p, p ? 1+(x&1) : 0, pq);
            if (layer) ((uint32_t *)row)[x] = x < 64 && y < 64 ? 0xffff0000 : 0;
            else if (ten) ((uint16_t *)row)[x] = v << 8;
            else row[x] = v;
         }
      }
   VA(vaUnmapBuffer(display, i.buf));
   VA(vaPutImage(display, s, i.image_id, 0, 0, W, H, 0, 0, W, H));
   VA(vaDestroyImage(display, i.image_id));
}

static VAStatus submit(VAProcPipelineParameterBuffer *p, VAProcPipelineParameterBuffer *layer) {
   VABufferID b[2];
   VA(vaCreateBuffer(display,ctx,VAProcPipelineParameterBufferType,sizeof *p,1,p,b));
   if (layer)
      VA(vaCreateBuffer(display,ctx,VAProcPipelineParameterBufferType,sizeof *layer,1,layer,b+1));
   VAStatus rc = vaRenderPicture(display,ctx,b,layer ? 2 : 1);
   VA(vaDestroyBuffer(display,b[0]));
   if (layer) VA(vaDestroyBuffer(display,b[1]));
   return rc;
}

static double gray_hdr(double code, int hlg) {
   if (hlg) {
      double v = (code-16)/219;
      double e = v <= .5 ? v*v/3 : (exp((v-.55991073)/.17883277)+.28466892)/12;
      double l = 1000*pow(e,1.2);
      return 16+219*pow(l/(l+100),1/2.4);
   }
   double t = pow((code-16)/219, 32./2523);
   double l = pow(fmax(0,t-3424./4096)/(2413./128-2392./128*t),16384./2610);
   return 16+219*pow(l/(l+.01),1./2.4);
}

static void check(VASurfaceID dst, int ten, int rot, int mirror, int matrix, int layer) {
   VAImage i = image(ten ? VA_FOURCC_P010 : VA_FOURCC_NV12);
   VA(vaGetImage(display,dst,0,0,W,H,i.image_id));
   void *ptr;
   VA(vaMapBuffer(display,i.buf,&ptr));
   for (int p = 0; p < 2; p++) {
      for (int y = 0; y < H >> p; y++) {
         uint8_t *row = (uint8_t *)ptr + i.offsets[p] + y*i.pitches[p];
         for (int x = 0; x < W; x++) {
            // Avoid the bilinear transition at the quadrant boundaries.
            int yy = y << p;
            if (abs(x-W/2)<4 || abs(yy-H/2)<4 || abs(yy-64)<4 || abs(x-64)<4) continue;
            int u = (x >= W/2) ^ (mirror == VA_MIRROR_HORIZONTAL);
            int v = (yy >= H/2) ^ (mirror == VA_MIRROR_VERTICAL);
            for (int r = 0; r < rot; r++) { int tmp = u; u = v; v = !tmp; }
            int c = p ? 1+(x&1) : 0;
            double l = pattern(64+u*160,32+v*96,0,matrix>=9);
            double val = pattern(64+u*160,32+v*96,c,matrix>=9);
            if (matrix >= 9 && !c) val = gray_hdr(l,matrix==18);
            if (matrix == 6 || matrix == 1 || (layer && x<64 && yy<64)) {
               double kr = matrix == 6 ? .299 : .2126, kb = matrix == 6 ? .114 : .0722;
               double a = (l-16)/219, r = a+2*(1-kr)*24/224, b = a-2*(1-kb)*32/224;
               double g = (a-kr*r-kb*b)/(1-kr-kb);
               if (layer && x<64 && yy<64) { r=1; g=b=0; }
               kr = matrix == 1 ? .299 : .2126;
               kb = matrix == 1 ? .114 : .0722;
               a = kr*r+(1-kr-kb)*g+kb*b;
               val = c == 1 ? 128+112*(b-a)/(1-kb) : c == 2 ? 128+112*(r-a)/(1-kr) : 16+219*a;
            }
            int got = ten ? ((uint16_t *)row)[x] : row[x];
            if (ten && (got & 63)) exit(3);
            got >>= ten ? 6 : 0;
            int ref = lround(val*(ten ? 4 : 1));
            unsigned err = abs(got-ref);
            if (err > (matrix ? 1u : 0u)) {
               fprintf(stderr,"frame %u p%d x%d y%d expected %d got %d\n",frames,p,x,y,ref,got);
               exit(4);
            }
            if (err > peak) peak = err;
            samples++;
         }
      }
   }
   VA(vaUnmapBuffer(display,i.buf));
   VA(vaDestroyImage(display,i.image_id));
   frames++;
}

int main(void) {
   int fd = open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC), major, minor;
   if (fd < 0 || !(display=vaGetDisplayDRM(fd))) return 2;
   VA(vaInitialize(display,&major,&minor));
   VAConfigID config;
   VA(vaCreateConfig(display,VAProfileNone,VAEntrypointVideoProc,NULL,0,&config));
   VA(vaCreateContext(display,config,W,H,VA_PROGRESSIVE,NULL,0,&ctx));
   VASurfaceID sub = surface(VA_RT_FORMAT_RGB32);
   fill(sub,0,0,1);
   VARectangle crop = {32,16,256,160}, full = {0,0,W,H};
   VABlendState alpha = {.flags=VA_BLEND_PREMULTIPLIED_ALPHA};
   VAProcPipelineParameterBuffer overlay = {.surface=sub,.blend_state=&alpha,.output_region=&full};
   int matrices[] = {0,6,1,9,18};
   for (int ten = 0; ten <= 1; ten++) {
      VASurfaceID dst = surface(ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420);
      for (int m = 0; m < 5; m++) {
         int mat = matrices[m], hdr = mat >= 9;
         VASurfaceID src = surface(hdr || !ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420);
         fill(src,hdr || !ten,hdr,0);
         if (!m) {
            VARectangle bad[] = {{1,0,256,160},{0,0,255,160},{0,0,256,0},{66,0,256,160}};
            for (unsigned j=0; j<sizeof bad/sizeof bad[0]; j++) {
               VAProcPipelineParameterBuffer invalid = {.surface=src,.surface_region=&bad[j]};
               VA(vaBeginPicture(display,ctx,dst));
               if (submit(&invalid,NULL) != VA_STATUS_ERROR_INVALID_PARAMETER ||
                   vaEndPicture(display,ctx) == VA_STATUS_SUCCESS) return 5;
            }
         }
         for (int r=0; r<4; r++) for (int j=0; j<3; j++) {
            VAProcPipelineParameterBuffer p = {
               .surface=src, .surface_region=&crop, .output_region=&full,
               .surface_color_standard=VAProcColorStandardExplicit,
               .output_color_standard=VAProcColorStandardExplicit,
               .input_color_properties={.colour_primaries=hdr?9:1,.transfer_characteristics=mat==18?18:hdr?16:1,
                  .matrix_coefficients=hdr?9:mat?mat:1,.color_range=VA_SOURCE_RANGE_REDUCED},
               .output_color_properties={.colour_primaries=1,.transfer_characteristics=1,
                  .matrix_coefficients=mat==1?6:1,.color_range=VA_SOURCE_RANGE_REDUCED},
               .rotation_state=r,.mirror_state=j,
            };
            if (mat==18 && !r && !j) {
               VAProcPipelineParameterBuffer hlg = p;
               hlg.input_color_properties.matrix_coefficients = 10;
               VA(vaBeginPicture(display,ctx,dst));
               if (submit(&hlg,NULL) != VA_STATUS_ERROR_UNSUPPORTED_FILTER ||
                   vaEndPicture(display,ctx) == VA_STATUS_SUCCESS) return 6;
            }
            VA(vaBeginPicture(display,ctx,dst));
            VA(submit(&p,mat && j ? &overlay : NULL));
            if (mat && !j) VA(submit(&overlay,NULL));
            VA(vaEndPicture(display,ctx));
            VASurfaceStatus state;
            VA(vaQuerySurfaceStatus(display,dst,&state));
            if (state!=VASurfaceReady && state!=VASurfaceRendering) return 6;
            VAStatus poll=vaSyncSurface2(display,dst,0);
            if (poll && poll!=VA_STATUS_ERROR_TIMEDOUT) return 7;
            if (state==VASurfaceReady && poll) return 8;
            VA(vaSyncSurface(display,dst));
            VA(vaQuerySurfaceStatus(display,dst,&state));
            if (state!=VASurfaceReady) return 9;
            check(dst,ten,r,j,mat,!!mat);
         }
         VA(vaDestroySurfaces(display,&src,1));
      }
      // Use the last result as input on this context, then recreate
      // the context and read the same surface via its surviving PRIME fd.
      VASurfaceID next = surface(ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420);
      VAProcPipelineParameterBuffer pass = {.surface=dst};
      for (int reopen=0; reopen<2; reopen++) {
         if (reopen) {
            VA(vaDestroyContext(display,ctx));
            VA(vaCreateContext(display,config,W,H,VA_PROGRESSIVE,NULL,0,&ctx));
         }
         VA(vaBeginPicture(display,ctx,next));
         VA(submit(&pass,NULL));
         VA(vaEndPicture(display,ctx));
         VA(vaSyncSurface(display,next));
         check(next,ten,3,2,18,1);
      }
      VA(vaDestroySurfaces(display,&next,1));
      VA(vaDestroySurfaces(display,&dst,1));
   }
   VA(vaDestroySurfaces(display,&sub,1));
   VA(vaDestroyContext(display,ctx));
   VA(vaDestroyConfig(display,config));
   VA(vaTerminate(display));
   close(fd);
   printf("frames=%u samples=%u peak=%u\n",frames,samples,peak);
   return 0;
}
