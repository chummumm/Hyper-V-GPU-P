// Standalone test. Never transfers the decoded frame to host memory.
#include <stdint.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_vaapi.h>
static AVBufferRef *dev;
static AVCodecContext *codec;
static AVFrame *frame;
static AVPacket *packet;
static AVFormatContext *format;
static int stream, draining;
static enum AVPixelFormat select_va(AVCodecContext *ctx, const enum AVPixelFormat *fmts) {
    for (; *fmts != AV_PIX_FMT_NONE; fmts++) {
        if (*fmts == AV_PIX_FMT_VAAPI) return *fmts;
    }
    return AV_PIX_FMT_NONE;
}
#define CHECK(x) do { int rc = (x); if (rc<0) return rc; } while(0)
int start(const char *path, void **display) {
    CHECK(avformat_open_input(&format, path, NULL, NULL));
    CHECK(avformat_find_stream_info(format,NULL));
    const AVCodec *dec = NULL;
    stream=av_find_best_stream(format,AVMEDIA_TYPE_VIDEO,-1,-1,&dec,0);
    CHECK(stream);
    if(dec->id==AV_CODEC_ID_AV1) dec=avcodec_find_decoder_by_name("av1");
    if(!dec) return AVERROR_DECODER_NOT_FOUND;
    CHECK(av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_VAAPI, "/dev/dri/renderD128", NULL,0));
    AVHWDeviceContext *hw=(void *)dev->data;
    AVVAAPIDeviceContext *va=hw->hwctx;
    *display=va->display;
    packet=av_packet_alloc();
    frame=av_frame_alloc();
    codec=avcodec_alloc_context3(dec);
    if (!packet || !frame || !codec) return AVERROR(ENOMEM);
    CHECK(avcodec_parameters_to_context(codec,format->streams[stream]->codecpar));
    codec->hw_device_ctx=av_buffer_ref(dev);
    codec->get_format=select_va;
    CHECK(avcodec_open2(codec,dec,NULL));
    return 0;
}
int next_frame(unsigned *id, int *w, int *h) {
    av_frame_unref(frame);
    for (;;) {
        int rc = avcodec_receive_frame(codec,frame);
        if (rc==AVERROR_EOF) return 0;
        if (rc==0) break;
        if (rc!=AVERROR(EAGAIN) || draining) return rc;
        do {
            av_packet_unref(packet);
            rc=av_read_frame(format,packet);
        } while (rc==0 && packet->stream_index!=stream);
        if (rc<0 && rc!=AVERROR_EOF) return rc;
        draining=(rc==AVERROR_EOF);
        CHECK(avcodec_send_packet(codec,draining?NULL:packet));
    }
    if (!frame->hw_frames_ctx || frame->format!=AV_PIX_FMT_VAAPI) return AVERROR(EINVAL);
    *id=(uintptr_t)frame->data[3];
    *w=frame->width;
    *h=frame->height;
    return 1;
}
void end_decode(void) {
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&codec);
    avformat_close_input(&format);
    av_buffer_unref(&dev);
}

// Keep the current surface alive until the consumer acknowledges its fence.
static AVFrame *held;
int hold_frame(void) {
    if (held || !frame || !frame->hw_frames_ctx) return -1;
    held=av_frame_clone(frame);
    return held ? 0 : -1;
}
void release_frame(void) { av_frame_free(&held); }
