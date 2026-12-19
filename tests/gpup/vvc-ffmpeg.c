// SPDX-License-Identifier: MIT
// Test only. Use FFmpeg's actual H.266 parser, DPB and vaapi_vvc code.
// The linker redirects the VA output boundary to a stream of parameter
// records for xe-vvc. No display is initialized and no pixels are decoded.
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <libavformat/avformat.h>
#include <libavcodec/vaapi_decode.h>

static unsigned frames, active[33];
static void release(void *unused, uint8_t *id) { active[(uintptr_t)id]=0; }
static int acquire(AVCodecContext *ctx, AVFrame *frame, int flags) {
   for (uintptr_t id=1;id<=32;id++) if (!active[id]) {
      active[id]=1;
      frame->data[3]=(void *)id;
      frame->buf[0]=av_buffer_create((uint8_t *)id,0,release,NULL,0);
      return frame->buf[0]?0:AVERROR(ENOMEM);
   }
   return AVERROR(ENOSPC);
}
static enum AVPixelFormat choose(AVCodecContext *ctx,const enum AVPixelFormat *p) {
   for (;*p!=AV_PIX_FMT_NONE;p++) if (*p==AV_PIX_FMT_VAAPI) return *p;
   return AV_PIX_FMT_NONE;
}
int __wrap_ff_vaapi_decode_init(AVCodecContext *ctx) { return 0; }
int __wrap_ff_vaapi_decode_uninit(AVCodecContext *ctx) { return 0; }
void __wrap_ff_vaapi_decode_free_frame_priv(AVRefStructOpaque opaque,void *priv) {}
int __wrap_ff_vaapi_decode_cancel(AVCodecContext *ctx,VAAPIDecodePicture *pic) {
   return AVERROR_INVALIDDATA;
}
int __wrap_ff_vaapi_decode_make_param_buffer(AVCodecContext *ctx,VAAPIDecodePicture *pic,
                                             int type,const void *data,size_t bytes) {
   assert(bytes<=UINT32_MAX && pic->output_surface && pic->output_surface<=32);
   const uint32_t header[]={pic->output_surface,type,bytes};
   if (fwrite(header,sizeof header,1,stdout)!=1 ||
       (bytes && fwrite(data,bytes,1,stdout)!=1)) return AVERROR(EIO);
   return 0;
}
int __wrap_ff_vaapi_decode_make_slice_buffer(AVCodecContext *ctx,VAAPIDecodePicture *pic,
                                             const void *p,int n,size_t size,
                                             const void *data,size_t bytes) {
   assert(n==1 && size==sizeof(VASliceParameterBufferVVC));
   int rc=__wrap_ff_vaapi_decode_make_param_buffer(ctx,pic,VASliceParameterBufferType,p,size);
   return rc?rc:__wrap_ff_vaapi_decode_make_param_buffer(ctx,pic,VASliceDataBufferType,data,bytes);
}
int __wrap_ff_vaapi_decode_issue(AVCodecContext *ctx,VAAPIDecodePicture *pic) {
   frames++;
   return __wrap_ff_vaapi_decode_make_param_buffer(ctx,pic,-1,NULL,0);
}
int main(int argc,char **argv) {
   if (argc!=2 || isatty(fileno(stdout))) return 2;
   AVFormatContext *in=NULL;
   const AVCodec *codec=avcodec_find_decoder(AV_CODEC_ID_VVC);
   AVCodecContext *ctx=avcodec_alloc_context3(codec);
   AVPacket *p=av_packet_alloc();
   AVFrame *f=av_frame_alloc();
   assert(ctx && codec && p && f);
   const AVInputFormat *format=av_find_input_format("vvc");
   assert(format && avformat_open_input(&in,argv[1],format,NULL)>=0);
   assert(avcodec_parameters_to_context(ctx,in->streams[0]->codecpar)>=0);
   ctx->get_format=choose;
   ctx->get_buffer2=acquire;
   ctx->hw_device_ctx=av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_VAAPI);
   assert(ctx->hw_device_ctx && avcodec_open2(ctx,codec,NULL)>=0);
   int rc;
   do {
      int read=av_read_frame(in,p);
      assert(read>=0 || read==AVERROR_EOF);
      rc=avcodec_send_packet(ctx,read<0?NULL:p);
      av_packet_unref(p);
      if (rc<0) break;
      while (!(rc=avcodec_receive_frame(ctx,f))) av_frame_unref(f);
      if (read<0) break;
   } while (rc==AVERROR(EAGAIN));
   av_packet_free(&p);
   av_frame_free(&f);
   avcodec_free_context(&ctx);
   avformat_close_input(&in);
   for (unsigned i=1;i<=32;i++) assert(!active[i]);
   if (rc!=AVERROR_EOF || !frames || fflush(stdout)) return 1;
   fprintf(stderr,"FFmpeg VVC VA parameters: %u pictures\n",frames);
   return 0;
}
