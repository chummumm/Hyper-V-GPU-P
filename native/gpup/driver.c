// SPDX-License-Identifier: MIT
// Progressive VA decoding, optional 3D video processing and AVC/HEVC/AV1/VP9 encoding.
#include <va/va_backend.h>
#include <va/va_backend_vpp.h>
#include "video_scale.h"
#include "render.h"
#include <va/va_drmcommon.h>
#include <pthread.h>
#include <stdatomic.h>
#include "device.h"
#include "shared.h"
static unsigned align_to(unsigned a, unsigned b) { return (a + b - 1) & ~(b - 1); }
#include "readback.h"
#include <drm_fourcc.h>
#include "stubs.h"
typedef VADriverContextP V;
typedef VAStatus Status;
#define REQ(ok)                                                                                         \
   do {                                                                                                 \
      if (!(ok)) {                                                                                      \
         fprintf(stderr, "native-video invalid %s %d\n", __func__, __LINE__);                           \
         return VA_STATUS_ERROR_INVALID_PARAMETER;                                                      \
      }                                                                                                 \
   } while (0)
struct buffer {
   uint8_t *data;
   unsigned bytes;
   VABufferType type;
   VAStatus error;
};
// One decode pool, up to three simultaneous video processing outputs
// (tone map, resize, blend), encoder reconstructions and a BGRA input.
// These are handles only. Image storage is allocated on first use.
enum { SCALE_CTX = 3, VPP_COUNT = 3, YUV_SLOTS = MAX_SURFACES * (VPP_COUNT + 2),
       VA_SLOTS = YUV_SLOTS + MAX_SURFACES, SLOTS = 64, DOWNLOADS = 16, MAX_SLICES = 16 };
// Some muxers need both AVC parameter sets before the first packet.
// Store the client's Annex B sequence separately from the raw VDEnc output.
struct avc_request {
   uint8_t prefix[4096];
   unsigned len, pending, frame_bits, poc_bits, base_qp;
   bool deblock;
};
struct hevc_request {
   VAEncSequenceParameterBufferHEVC seq;
   VAEncPictureParameterBufferHEVC pic;
   VAEncSliceParameterBufferHEVC slice;
   VAEncPackedHeaderParameterBuffer pending;
   unsigned prefix_len, slice_bits;
   uint8_t prefix[4096], header[512];
};
struct av1_enc_request {
   VASurfaceID older;
   unsigned seg_map_size;
   VAEncSequenceParameterBufferAV1 seq;
   VAEncPictureParameterBufferAV1 pic;
   VAEncTileGroupBufferAV1 slice;
   VAEncPackedHeaderParameterBuffer pending;
   unsigned prefix_len, header_len;
   uint8_t prefix[4096], header[512];
};
#include "frame_rate.h"
enum { CONFIG_SLOTS = 64, CONFIG_ATTRIBUTES = 12 };
struct active_config {
   VAConfigID kind;
   VAProfile profile;
   VAEntrypoint entry;
   VAConfigAttrib attrs[CONFIG_ATTRIBUTES];
   int count;
};
struct session {
   const struct video_ops *video;
   struct device_group group;
   struct device_group *shared;
   struct active_config configs[CONFIG_SLOTS];
   struct gpu gpu;
   struct gpup_frame frames[VA_SLOTS + 1];
   struct video_view views[VA_SLOTS + 1];
   struct scale_ctx {
      struct gpu *hw;
      VASurfaceID input, target, layer;
      struct scale_job {
         VASurfaceID src, dst;
         uint64_t caption_serial;
         float alpha;
         bool premultiplied, linked;
      } jobs[2];
      unsigned head, count;
      struct video_view src, dst;
      struct caption overlay;
      unsigned blends;
      struct video_plan plan;
   } vpp[VPP_COUNT];
   struct caption captions[VA_SLOTS + 1];
   uint64_t serial;
   unsigned scaled[VA_SLOTS + 1];
   unsigned width, height, pitch, uv, surface, stride, target;
   bool explicit_layout[YUV_SLOTS + 1], exported[YUV_SLOTS + 1];
   bool write_pool[YUV_SLOTS + 1];
   bool used[VA_SLOTS + 1], valid[VA_SLOTS + 1], sdr[VA_SLOTS + 1];
   struct buffer b[SLOTS];
   pthread_mutex_t lock;
   unsigned par, iq, ns, nd, sl[MAX_SLICES], input[MAX_SLICES], slices;
   bool ready, tenbit;
   unsigned codec, frame_width, frame_height;
   struct {
      struct decode_job { VASurfaceID output; uint32_t reads; } jobs[4];
      unsigned head, count, depth, offset;
      uint32_t reads;
   } dec;
   unsigned decode_peak, decode_busy, encode_peak, encode_busy, caption_hits;
   VADecPictureParameterBufferVP9 vp9_picture;
   bool serial_video, trace_pipeline, cpu_wait, single_vpp;
   unsigned gpu_waits[3], ready_inputs, cpu_waits, wait_errors, vpp_peak;
   unsigned deferred[3], pairs, triples;
   struct { bool shown, inter; unsigned parity; } vp9;
   struct av1_ref {
      uint8_t hint, saved[7];
      bool inter;
   } av1[MAX_SURFACES + 1];
   struct {
      const struct encoder_ops *ops;
      struct gpup_encoder *hw;
      VASurfaceID input, previous;
      struct encode_job {
         VABufferID output;
         VASurfaceID input;
         unsigned prefix_len, qp;
         bool key, linked;
         uint8_t prefix[4096];
      } jobs[2];
      unsigned head, queued;
      bool dual;
      bool external, combined;
      unsigned width, height, count, keys, crop_right;
      bool active, have_picture, have_slice, hevc, av1, vp9, tenbit;
      VAEncPictureParameterBufferVP9 v9;
      uint8_t vp9_ref_mask;
      struct avc_request avc;
      struct av1_enc_request a1;
      struct hevc_request req;
      struct frame_rate rate;
      VAEncPictureParameterBufferH264 picture;
      VAEncSliceParameterBufferH264 slice;
   } enc;
   atomic_uint images;
   unsigned uploads, gpu_uploads;
   struct readback rd, linear_out;
   struct va_target { int fd; bool tiled, imported; } destinations[MAX_SURFACES+1];
   unsigned submitted[3];
   struct {
      VAImage img;
      bool linear_gpu;
      uint8_t *data;
   } dl[DOWNLOADS];
};
// Only the active decoder owns these addresses and prediction data.
// Frames retained after context teardown remain usable by VA consumers.
// Only bitstreams, batches and row storage are per-slot. The common
// prediction pool follows the last slot and stays indexed by picture ID.
static uint8_t *decode_batch(struct session *s) { return s->gpu.mem + s->dec.offset; }
static bool decode_reference(const struct session *s, unsigned id) {
   return id && id <= MAX_SURFACES && id != s->target && s->valid[id] &&
          !s->scaled[id] && s->frames[id].alloc.v;
}
#include "mfx.h"
#include "hcp.h"
#include "vp9.h"
#include "av1.h"
#define SESSION struct session *s = c->pDriverData
static VAProfile supported[] = {VAProfileH264ConstrainedBaseline, VAProfileH264Main, VAProfileH264High, VAProfileHEVCMain10, VAProfileVP9Profile0, VAProfileVP9Profile2, VAProfileAV1Profile0, VAProfileHEVCMain, VAProfileNone};
static const VAImageFormat bgra = {
   .fourcc = VA_FOURCC_BGRA, .byte_order = VA_LSB_FIRST, .bits_per_pixel = 32, .depth = 32,
   .red_mask = 0xff0000, .green_mask = 0xff00, .blue_mask = 0xff, .alpha_mask = 0xff000000
};
static VAImageFormat nv = {.fourcc = VA_FOURCC_NV12, .byte_order = VA_LSB_FIRST, .bits_per_pixel = 12};
static VAImageFormat ten = {.fourcc = VA_FOURCC_P010, .byte_order = VA_LSB_FIRST, .bits_per_pixel = 24};
enum { AVC_CONFIG = 1, HEVC8_CONFIG, HEVC_CONFIG, VP9_CONFIG, VP9_10_CONFIG, AV1_CONFIG, ENCODE_CONFIG, HEVC_ENC_CONFIG, HEVC10_ENC_CONFIG, SCALE_CONFIG, AVC_AVBR_CONFIG, HEVC_AVBR_CONFIG, HEVC10_AVBR_CONFIG, AV1_ENC_CONFIG, AV1_AVBR_CONFIG, VP9_ENC_CONFIG, PROFILES = sizeof supported / sizeof supported[0] };
static unsigned config_id(VAProfile p) {
   switch (p) {
   case VAProfileAV1Profile0: return AV1_CONFIG;
   case VAProfileHEVCMain: return HEVC8_CONFIG;
   case VAProfileHEVCMain10: return HEVC_CONFIG;
   case VAProfileVP9Profile0: return VP9_CONFIG;
   case VAProfileVP9Profile2: return VP9_10_CONFIG;
   default: return AVC_CONFIG;
   }
}
static bool av1_encoder(unsigned id) { return id == AV1_ENC_CONFIG || id == AV1_AVBR_CONFIG; }
static bool ten_bit_config(unsigned id) { return id == HEVC_CONFIG || id == HEVC10_ENC_CONFIG || id == HEVC10_AVBR_CONFIG || id == VP9_10_CONFIG; }
static bool hevc_encoder(unsigned id) {
   return id == HEVC_ENC_CONFIG || id == HEVC10_ENC_CONFIG ||
          id == HEVC_AVBR_CONFIG || id == HEVC10_AVBR_CONFIG;
}
// A 64-line picture uses a second, cropped CTU row on this device.
enum { HEVC_MIN_W = 128, HEVC_MIN_H = 64 };
static Status profiles(V c, VAProfile *p, int *n) {
   memcpy(p, supported, sizeof supported);
   *n = PROFILES;
   return 0;
}
static Status entry(V c, VAProfile p, VAEntrypoint *e, int *n) {
   for (unsigned k = 0; k < PROFILES; k++)
      if (p == supported[k]) {
         e[0] = p == VAProfileNone ? VAEntrypointVideoProc : VAEntrypointVLD;
         *n = 1;
         if (p == VAProfileVP9Profile0 || p == VAProfileAV1Profile0 || p == VAProfileH264High || p == VAProfileHEVCMain || p == VAProfileHEVCMain10)
            e[(*n)++] = VAEntrypointEncSliceLP;
         return 0;
      }
   *n = 0;
   return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
}
static Status attrs(V c, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n) {
   if (p == VAProfileVP9Profile0 && e == VAEntrypointEncSliceLP) {
      for (int i=0; i<n; i++) {
         switch (a[i].type) {
         case VAConfigAttribRTFormat: a[i].value = VA_RT_FORMAT_YUV420; break;
         case VAConfigAttribRateControl: a[i].value = VA_RC_CQP | VA_RC_CBR; break;
         case VAConfigAttribEncMaxRefFrames: case VAConfigAttribEncMaxSlices: a[i].value = 1; break;
         case VAConfigAttribPredictionDirection: a[i].value = VA_PREDICTION_DIRECTION_PREVIOUS; break;
         case VAConfigAttribEncPackedHeaders: case VAConfigAttribEncInterlaced: a[i].value = 0; break;
         default: a[i].value = VA_ATTRIB_NOT_SUPPORTED; break;
         }
      }
      return 0;
   }
   if (p == VAProfileAV1Profile0 && e == VAEntrypointEncSliceLP) {
      const VAConfigAttribValEncAV1Ext1 filters = {.bits = {.interpolation_filter=1, .min_segid_block_size_accepted=16}};
      const VAConfigAttribValEncAV1Ext2 limits = {.bits = {
         .tile_size_bytes_minus1=3, .obu_size_bytes_minus1=3, .tx_mode_support=4}};
      for (int i=0; i<n; i++) {
         switch (a[i].type) {
         case VAConfigAttribRTFormat: a[i].value = VA_RT_FORMAT_YUV420 | VA_RT_FORMAT_YUV420_10; break;
         case VAConfigAttribRateControl: a[i].value = VA_RC_CQP | VA_RC_AVBR | VA_RC_CBR; break;
         case VAConfigAttribEncMaxRefFrames: a[i].value = 2; break;
         case VAConfigAttribEncMaxSlices: a[i].value = 1; break;
         case VAConfigAttribPredictionDirection: a[i].value = VA_PREDICTION_DIRECTION_PREVIOUS; break;
         case VAConfigAttribEncInterlaced: case VAConfigAttribEncAV1: a[i].value = 0; break;
         case VAConfigAttribEncAV1Ext1: a[i].value = filters.value; break;
         case VAConfigAttribEncAV1Ext2: a[i].value = limits.value; break;
         case VAConfigAttribEncPackedHeaders:
            a[i].value = VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_PICTURE | VA_ENC_PACKED_HEADER_MISC;
            break;
         default: a[i].value = VA_ATTRIB_NOT_SUPPORTED; break;
         }
      }
      return 0;
   }
   if ((p == VAProfileHEVCMain || p == VAProfileHEVCMain10) && e == VAEntrypointEncSliceLP) {
      const VAConfigAttribValEncHEVCBlockSizes sizes = {.bits = {
         .log2_max_coding_tree_block_size_minus3=3, .log2_min_coding_tree_block_size_minus3=3,
         .log2_max_luma_transform_block_size_minus2=3,
         .max_max_transform_hierarchy_depth_inter=2, .max_max_transform_hierarchy_depth_intra=2}};
      const VAConfigAttribValEncHEVCFeatures features = {.bits = {.amp=1}};
      for (int i = 0; i < n; i++) {
         switch (a[i].type) {
         case VAConfigAttribRTFormat:
            a[i].value = p == VAProfileHEVCMain10 ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420;
            break;
         case VAConfigAttribRateControl: a[i].value = VA_RC_CQP | VA_RC_AVBR | VA_RC_CBR; break;
         case VAConfigAttribEncMaxRefFrames: a[i].value = 1 | 1u<<16; break;
         case VAConfigAttribPredictionDirection:
            a[i].value = VA_PREDICTION_DIRECTION_PREVIOUS | VA_PREDICTION_DIRECTION_BI_NOT_EMPTY;
            break;
         case VAConfigAttribEncMaxSlices: a[i].value = 1; break;
         case VAConfigAttribEncInterlaced: a[i].value = 0; break;
         case VAConfigAttribEncHEVCBlockSizes: a[i].value = sizes.value; break;
         case VAConfigAttribEncHEVCFeatures: a[i].value = features.value; break;
         case VAConfigAttribEncPackedHeaders:
            a[i].value = VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_SLICE | VA_ENC_PACKED_HEADER_MISC;
            break;
         default: a[i].value = VA_ATTRIB_NOT_SUPPORTED; break;
         }
      }
      return 0;
   }
   if (e == VAEntrypointEncSliceLP && p == VAProfileH264High) {
      for (int i = 0; i < n; i++) {
         switch (a[i].type) {
         case VAConfigAttribRTFormat: a[i].value = VA_RT_FORMAT_YUV420; break;
         case VAConfigAttribRateControl: a[i].value = VA_RC_CQP | VA_RC_AVBR | VA_RC_CBR; break;
         case VAConfigAttribEncMaxRefFrames:
         case VAConfigAttribEncMaxSlices: a[i].value = 1; break;
         case VAConfigAttribEncPackedHeaders: a[i].value = VA_ENC_PACKED_HEADER_SEQUENCE; break;
         case VAConfigAttribEncInterlaced: a[i].value = 0; break;
         default: a[i].value = VA_ATTRIB_NOT_SUPPORTED; break;
         }
      }
      return 0;
   }
   if (p == VAProfileNone && e == VAEntrypointVideoProc) {
      for (int i = 0; i < n; i++)
         a[i].value = a[i].type == VAConfigAttribRTFormat ?
                         VA_RT_FORMAT_YUV420 | VA_RT_FORMAT_YUV420_10 | VA_RT_FORMAT_RGB32 :
                         VA_ATTRIB_NOT_SUPPORTED;
      return 0;
   }
   if (e != VAEntrypointVLD)
      return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
   for (int i = 0; i < n; i++)
      a[i].value = a[i].type == VAConfigAttribRTFormat ?
                       (p == VAProfileAV1Profile0 ? VA_RT_FORMAT_YUV420 | VA_RT_FORMAT_YUV420_10 :
                        ten_bit_config(config_id(p)) ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420) :
                       VA_ATTRIB_NOT_SUPPORTED;
   return 0;
}
static Status config_kind(V c, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n, VAConfigID *id) {
   VAEntrypoint expect[2];
   int count;
   REQ(!entry(c, p, expect, &count));
   if (e == VAEntrypointEncSliceLP && count == 2) {
      unsigned mode = 0;
      for (int i = 0; i < n; i++) {
         if (a[i].type == VAConfigAttribRateControl) {
            REQ(p != VAProfileVP9Profile0 || a[i].value != VA_RC_AVBR);
            REQ(!mode && (a[i].value == VA_RC_CQP ||
                          a[i].value == VA_RC_AVBR || (a[i].value == VA_RC_CBR &&
                          (p == VAProfileH264High || p == VAProfileHEVCMain || p == VAProfileHEVCMain10 ||
                           p == VAProfileAV1Profile0 || p == VAProfileVP9Profile0))));
            mode = a[i].value;
            continue;
         }
         if (p == VAProfileAV1Profile0 && a[i].type == VAConfigAttribRTFormat) {
            REQ(a[i].value && !(a[i].value & ~(VA_RT_FORMAT_YUV420 | VA_RT_FORMAT_YUV420_10)));
            continue;
         }
         VAConfigAttrib cap = {.type = a[i].type};
         REQ(!attrs(c, p, e, &cap, 1) && cap.value != VA_ATTRIB_NOT_SUPPORTED && (a[i].type == VAConfigAttribEncPackedHeaders ?
             (a[i].value & ~cap.value) == 0 : a[i].value == cap.value));
      }
      bool avbr = mode == VA_RC_AVBR;
      *id = p == VAProfileVP9Profile0 ? VP9_ENC_CONFIG :
            p == VAProfileAV1Profile0 ? (avbr ? AV1_AVBR_CONFIG : AV1_ENC_CONFIG) :
            p == VAProfileHEVCMain10 ? (avbr ? HEVC10_AVBR_CONFIG : HEVC10_ENC_CONFIG) :
            p == VAProfileHEVCMain ? (avbr ? HEVC_AVBR_CONFIG : HEVC_ENC_CONFIG) :
            avbr ? AVC_AVBR_CONFIG : ENCODE_CONFIG;
      return 0;
   }
   REQ(e == expect[0]);
   *id = p == VAProfileNone ? SCALE_CONFIG : config_id(p);
   return 0;
}
// The codec engine kind is shared by multiple profiles. Keep a separate
// handle for each client configuration so later queries return the actual
// profile, entry point and selected attributes, even with concurrent users.
static Status config(V c, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n, VAConfigID *out) {
   SESSION;
   if (!out || n<0 || (n && !a)) return VA_STATUS_ERROR_INVALID_PARAMETER;
   struct active_config cfg={.profile=p,.entry=e};
   Status rc=config_kind(c,p,e,a,n,&cfg.kind);
   if (rc) return rc;
   static const VAConfigAttribType query[]={
      VAConfigAttribRTFormat, VAConfigAttribRateControl, VAConfigAttribEncMaxRefFrames,
      VAConfigAttribEncMaxSlices, VAConfigAttribEncInterlaced, VAConfigAttribEncPackedHeaders,
      VAConfigAttribPredictionDirection, VAConfigAttribEncHEVCBlockSizes, VAConfigAttribEncHEVCFeatures,
      VAConfigAttribEncAV1, VAConfigAttribEncAV1Ext1, VAConfigAttribEncAV1Ext2
   };
   _Static_assert(sizeof query/sizeof *query<=CONFIG_ATTRIBUTES, "VA config capacity");
   for (unsigned i=0;i<sizeof query/sizeof *query;i++) {
      VAConfigAttrib attr={.type=query[i]};
      rc=attrs(c,p,e,&attr,1);
      if (rc) return rc;
      if (attr.value==VA_ATTRIB_NOT_SUPPORTED) continue;
      if (attr.type==VAConfigAttribRateControl) attr.value=VA_RC_CQP;
      for (int j=0;j<n;j++) if (a[j].type==attr.type) {
         if (attr.type==VAConfigAttribRTFormat && (!a[j].value || (a[j].value & ~attr.value)))
            return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
         attr.value=a[j].value;
      }
      cfg.attrs[cfg.count++]=attr;
   }
   pthread_mutex_lock(&s->lock);
   rc=VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
   for (unsigned i=1;i<CONFIG_SLOTS;i++) if (!s->configs[i].kind) {
      s->configs[i]=cfg;
      *out=i;
      rc=VA_STATUS_SUCCESS;
      break;
   }
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status get_config(V c, VAConfigID id, struct active_config *out) {
   SESSION;
   if (!id || id>=CONFIG_SLOTS) return VA_STATUS_ERROR_INVALID_CONFIG;
   pthread_mutex_lock(&s->lock);
   *out=s->configs[id];
   pthread_mutex_unlock(&s->lock);
   return out->kind ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_INVALID_CONFIG;
}
static Status query_config(V c, VAConfigID id, VAProfile *p, VAEntrypoint *e, VAConfigAttrib *a, int *n) {
   if (!p || !e || !a || !n) return VA_STATUS_ERROR_INVALID_PARAMETER;
   struct active_config cfg;
   Status rc=get_config(c,id,&cfg);
   if (rc) return rc;
   *p=cfg.profile;
   *e=cfg.entry;
   *n=cfg.count;
   memcpy(a,cfg.attrs,*n*sizeof *a);
   return VA_STATUS_SUCCESS;
}
static Status drop_config(V c, VAConfigID id) {
   SESSION;
   if (!id || id>=CONFIG_SLOTS) return VA_STATUS_ERROR_INVALID_CONFIG;
   pthread_mutex_lock(&s->lock);
   bool valid=s->configs[id].kind!=0;
   s->configs[id]=(struct active_config){0};
   pthread_mutex_unlock(&s->lock);
   return valid ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_INVALID_CONFIG;
}
static Status no_op(V c, unsigned id) { return 0; }
static Status attributes(V c, VAConfigID id, VASurfaceAttrib *a, unsigned *n) {
   if (!n) return VA_STATUS_ERROR_INVALID_PARAMETER;
   struct active_config cfg;
   Status rc=get_config(c,id,&cfg);
   if (rc) return rc;
   id=cfg.kind;
   const unsigned formats = id == SCALE_CONFIG ? 3 : (id == AV1_CONFIG || av1_encoder(id)) ? 2 : 1;
   unsigned capacity = a ? *n : 0;
   *n = formats + 5;
   if (!a) return VA_STATUS_SUCCESS;
   if (capacity < *n) return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
   const unsigned fourcc[] = {ten_bit_config(id) ? VA_FOURCC_P010 : VA_FOURCC_NV12,
                              VA_FOURCC_P010, VA_FOURCC_BGRA};
   for (unsigned i = 0; i < formats; i++)
      a[i] = (VASurfaceAttrib){.type = VASurfaceAttribPixelFormat,
         .flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE,
         .value = {.type = VAGenericValueTypeInteger, .value.i = fourcc[i]}};

   unsigned types=VA_SURFACE_ATTRIB_MEM_TYPE_VA;
   if (cfg.entry==VAEntrypointVLD)
      types|=VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME | VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
   a[formats+4]=(VASurfaceAttrib){.type=VASurfaceAttribMemoryType,
      .flags=VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE,
      .value={.type=VAGenericValueTypeInteger,.value.i=types}};
   // Clients use this list to admit profiles before creating a decoder.
   // The AV1 encoder requests 64-row alignment: 2160 visible rows
   // require a 2176-row surface. Match the bounds in create().
   const VASurfaceAttribType limits[] = {VASurfaceAttribMinWidth, VASurfaceAttribMinHeight,
                                         VASurfaceAttribMaxWidth, VASurfaceAttribMaxHeight};
   const bool vp9 = id == VP9_ENC_CONFIG;
   const bool enc = vp9 || hevc_encoder(id) || av1_encoder(id) || id == ENCODE_CONFIG || id == AVC_AVBR_CONFIG;
   const int minimum = id == SCALE_CONFIG ? 2 : 16;
   const int value[] = {vp9 ? 256 : enc ? 128 : minimum, enc ? (av1_encoder(id) || vp9 ? 128 : 64) : minimum,
                        vp9 ? 1920 : 3840, vp9 ? 1088 : av1_encoder(id) ? 2176 : 2160};
   for (unsigned i = 0; i < 4; i++)
      a[formats+i] = (VASurfaceAttrib){.type = limits[i], .flags = VA_SURFACE_ATTRIB_GETTABLE,
         .value = {.type = VAGenericValueTypeInteger, .value.i = value[i]}};
   return VA_STATUS_SUCCESS;
}
#include "vdenc.h"
static Status order_encoder_input(struct session *s, bool padding);
#include "va_encode.h"
#include "hevc_encode.h"
#include "av1_encode.h"
#include "vp9_encode.h"
#include "video_backend.h"
#include "va_pipeline.h"

// Discard stale output and reconstruction state after a lost queue. Never
// re-submit the failed batch or reuse previous pictures across an IDR.
static Status finish_encode(V c, struct session *s) {
   REQ(s->enc.active && s->enc.have_picture && s->enc.input);
   bool key;
   VABufferID id = s->enc.ops->output(s, &key);
   REQ(id && id < SLOTS && s->b[id].data && s->b[id].type == VAEncCodedBufferType &&
       s->b[id].bytes >= sizeof(VACodedBufferSegment));
   REQ(!encoder_dependency(s,id,false) && s->enc.queued<(s->enc.dual ? 2u : 1u));
   s->b[id].error = 0;
   memset(s->b[id].data, 0, sizeof(VACodedBufferSegment));
   struct gpup_encoder *e = s->enc.hw;
   if (e && (e->gpu.failed || (e->pad_hw && e->pad_hw->failed))) {
      retire_encodes(s,s->enc.queued,VA_TIMEOUT_INFINITE);
      s->enc.hw = NULL;
      s->enc.head=0;
      s->enc.previous = VA_INVALID_ID;
      if (s->video->close_encoder(e)) return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   if (!s->enc.hw && !key) return VA_STATUS_ERROR_OPERATION_FAILED;
   Status rc = s->enc.ops->submit(c, s);
   if (!rc) {
      struct encode_job *j=&s->enc.jobs[enc_slot(s)];
      j->input=s->enc.input;
      j->output=id;
      s->enc.queued++;
      if (s->enc.queued>s->encode_peak) s->encode_peak=s->enc.queued;
      if (s->serial_video || !private_picture(s,s->enc.input))
         rc=retire_encodes(s,s->enc.queued,VA_TIMEOUT_INFINITE);
      else
         record_submission(s,2);
   }
   s->enc.input = 0;
   e = s->enc.hw;
   if (rc && e && (e->gpu.failed || (e->pad_hw && e->pad_hw->failed))) {
      s->enc.previous = VA_INVALID_ID;
      retire_encodes(s,s->enc.queued,VA_TIMEOUT_INFINITE);
      if (rc == VA_STATUS_ERROR_INVALID_PARAMETER) rc = VA_STATUS_ERROR_OPERATION_FAILED;
   }
   return rc;
}
#include "va_scale.h"
#include "va_prime.h"
static int new_upload_frame(int, struct gpup_frame *, unsigned);
static Status surfaces_locked(V c, unsigned format, unsigned w, unsigned h, VASurfaceID *ids, unsigned n,
                       VASurfaceAttrib *a, unsigned ac) {
   SESSION;
   bool tenbit = format == VA_RT_FORMAT_YUV420_10;
   bool rgb = format == VA_RT_FORMAT_RGB32;
   unsigned fourcc = rgb ? VA_FOURCC_BGRA : tenbit ? VA_FOURCC_P010 : VA_FOURCC_NV12;
   REQ((rgb || tenbit || format == VA_RT_FORMAT_YUV420) && w && h && w <= 3840 && h <= (rgb ? 2160 : 2176) && n <= MAX_SURFACES);
   REQ(ids && n && (!ac || a));
   unsigned type=VA_SURFACE_ATTRIB_MEM_TYPE_VA;
   const void *external=NULL;
   const VADRMFormatModifierList *mods=NULL;
   for (unsigned i=0;i<ac;i++) {
      if (a[i].type==VASurfaceAttribPixelFormat) REQ(a[i].value.value.i==(int)fourcc);
      if (a[i].type==VASurfaceAttribMemoryType) {
         REQ(a[i].value.type==VAGenericValueTypeInteger);
         type=a[i].value.value.i;
      }
      if (a[i].type==VASurfaceAttribDRMFormatModifiers) {
         REQ(a[i].value.type==VAGenericValueTypePointer && !mods);
         mods=a[i].value.value.p;
         REQ(mods && mods->num_modifiers && mods->modifiers);
      }
      if (a[i].type==VASurfaceAttribExternalBufferDescriptor) {
         REQ(a[i].value.type==VAGenericValueTypePointer && !external);
         external=a[i].value.value.p;
      }
   }
   if (!!external != (type!=VA_SURFACE_ATTRIB_MEM_TYPE_VA)) return VA_STATUS_ERROR_INVALID_PARAMETER;
   bool linear=false;
   if (mods) {
      REQ(!external && !rgb);
      bool tiled=false;
      for (unsigned k=0;k<mods->num_modifiers;k++) {
         tiled |= mods->modifiers[k]==I915_FORMAT_MOD_4_TILED;
         linear |= mods->modifiers[k]==DRM_FORMAT_MOD_LINEAR;
      }
      if (tiled) linear=false;
      if (!tiled && !linear) return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
   }
   unsigned width = align_to(w, 16), height = align_to(h, 16);
   // Keep hardware reference indices in [1, MAX_SURFACES]. A second
   // pool can have a different format, size, pitch and chroma-plane offset.
   bool primary = !s->width || (width == s->width && height == s->height && tenbit == s->tenbit);
   // AV1 reconstruction pools use 64-pixel superblocks. The imported
   // source has its own pitch and extent, checked again against the
   // picture parameters and encoder allocation in av1_encode.h.
   bool av1_input = external && s->enc.active && s->enc.av1 &&
                    align_to(width,64)==align_to(s->enc.width,64) &&
                    align_to(height,64)==align_to(s->enc.height,64);
   if (linear && !primary) return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
   unsigned first = rgb ? YUV_SLOTS + 1 : primary ? 1 : MAX_SURFACES + 1;
   unsigned last = rgb ? VA_SLOTS : (external || linear) ? MAX_SURFACES : YUV_SLOTS;
   if (external && (rgb || n!=1 || (!primary && !av1_input) || h>2160))
      return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
   if (external) first=1;
   unsigned available = 0;
   for (unsigned i = first; i <= last; i++)
      available += !s->used[i];
   if (available < n) return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
   unsigned pitch = align_to(width * (tenbit ? 2 : 1), 128);
   unsigned uv = pitch * align_to(height, 32);
   unsigned size = align_to(uv + pitch * align_to(height / 2, 32), UNIT);
   struct gpup_frame targets[MAX_SURFACES];
   if (linear) {
      const struct drm_state *drm=c->drm_state;
      for (unsigned k=0;k<n;k++)
         if (!drm || new_upload_frame(drm->fd,targets+k,size)) {
            while (k) close(targets[--k].prime);
            return VA_STATUS_ERROR_ALLOCATION_FAILED;
         }
   }
   for (unsigned i = first; i <= last && n; i++)
      if (!s->used[i]) {
         const struct video_layout layout={width,height,pitch,uv,size,tenbit};
         if (external) {
            Status rc=prime_target(s,external,type,w,h,&layout,&s->destinations[i]);
            if (rc) return rc;
         } else if (linear) {
            s->destinations[i]=(struct va_target){.fd=targets[n-1].prime};
         }
         if (!rgb && !s->width) {
            s->width=width;
            s->height=height;
            s->tenbit=tenbit;
         }
         if (!rgb) s->explicit_layout[i]=!!mods;
         *ids++ = i;
         s->views[i] = (struct video_view){layout,w,h};
         if (rgb)
            s->captions[i] = (struct caption){.width=w, .height=h};
         s->used[i] = true;
         n--;
      }
   REQ(!n);
   return 0;
}
static Status surfaces(V c, unsigned format, unsigned w, unsigned h, VASurfaceID *ids, unsigned n,
                       VASurfaceAttrib *a, unsigned ac) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status rc = surfaces_locked(c, format, w, h, ids, n, a, ac);
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status surface_old(V c, int w, int h, int f, int n, VASurfaceID *ids) {
   return surfaces(c, f, w, h, ids, n, NULL, 0);
}
static Status drop_locked(struct session *s, VASurfaceID *ids, int n) {
   for (int i = 0; i < n; i++) {
      REQ(ids[i] && ids[i] <= VA_SLOTS);
      if (s->frames[ids[i]].size) {
         struct gpu *owner = s->scaled[ids[i]] ? s->vpp[s->scaled[ids[i]] - SCALE_CTX].hw : &s->gpu;
         REQ(owner || !s->frames[ids[i]].alloc.v);
         REQ(!release_frame(owner, &s->frames[ids[i]]));
      }
      if (ids[i]<=MAX_SURFACES && s->destinations[ids[i]].fd>=0) {
         close(s->destinations[ids[i]].fd);
         s->destinations[ids[i]]=(struct va_target){.fd=-1};
      }
      free(s->captions[ids[i]].pixels);
      s->captions[ids[i]] = (struct caption){0};
      s->sdr[ids[i]] = false;
      if (ids[i] <= YUV_SLOTS) s->exported[ids[i]] = s->write_pool[ids[i]] = false;
      s->scaled[ids[i]] = 0;
      s->used[ids[i]] = s->valid[ids[i]] = false;
   }
   return 0;
}
static Status drop_surfaces(V c, VASurfaceID *ids, int n) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status pending=0;
   for (int i=0;i<n;i++) {
      Status r=ready_picture(s,ids[i],true,VA_TIMEOUT_INFINITE);
      if (!pending) pending=r;
   }
   // A failed producer can still have readers queued on other engines.
   // Retire or stop them before releasing any of the referenced storage.
   if (pending) drain_pipeline(s);
   Status rc = drop_locked(s, ids, n);
   if (!rc) rc = pending;
   pthread_mutex_unlock(&s->lock);
   return rc;
}
// An empty render-target list lets the decoder allocate on demand.
// Pending encoder reconstructions and exported pictures retain their
// own views and must not dictate the geometry of the next decoder.
static void select_decode_layout(struct session *s, const struct active_config *cfg,
                                 unsigned w, unsigned h) {
   unsigned width=align_to(w,16), height=align_to(h,16);
   bool ten=ten_bit_config(cfg->kind);
   if (cfg->kind==AV1_CONFIG) {
      unsigned format=cfg->attrs[0].value;
      ten=format==VA_RT_FORMAT_YUV420_10 ||
          ((format & VA_RT_FORMAT_YUV420_10) && s->width==width &&
           s->height==height && s->tenbit);
   }
   s->width=width;
   s->height=height;
   s->tenbit=ten;
}
// Keep pool selection and context creation serialized with surface and
// context destruction on other VA clients sharing this display.
static Status create_locked(V c, const struct active_config *cfg, int w, int h, int n,
                            VAContextID *ctx) {
   SESSION;
   VAConfigID id=cfg->kind;
   if (id == SCALE_CONFIG) {
      const struct drm_state *drm = c->drm_state;
      REQ(drm && drm->fd >= 0);
      for (unsigned i = 0; i < VPP_COUNT; i++) {
         if (s->vpp[i].hw) continue;
         s->vpp[i].hw = s->video->open_scale(drm->fd,s->shared);
         REQ(s->vpp[i].hw);
         *ctx = SCALE_CTX + i;
         return 0;
      }
      return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
   }
   if (id == VP9_ENC_CONFIG || av1_encoder(id) || id == ENCODE_CONFIG || id == AVC_AVBR_CONFIG || hevc_encoder(id)) {
      if (hevc_encoder(id) && (w < HEVC_MIN_W || h < HEVC_MIN_H))
         return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
      REQ(!s->enc.active && w >= 128 && w <= 3840 && !(w % 2) &&
          h >= (av1_encoder(id) ? 128 : 64) && h <= (av1_encoder(id) ? 2176 : 2160) && !(h % 2));
      if (id == VP9_ENC_CONFIG && (w < 256 || w > 1920 || h < 128 || h > 1088 || w % 16 || h % 8))
         return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
      s->enc.vp9 = id == VP9_ENC_CONFIG;
      s->enc.av1 = av1_encoder(id);
      s->enc.hevc = hevc_encoder(id);
      s->enc.tenbit = ten_bit_config(id);
      s->enc.ops = s->enc.vp9 ? &s->video->vp9 : s->enc.av1 ? &s->video->av1 :
                   s->enc.hevc ? &s->video->hevc : &s->video->avc;
      s->enc.active = true;
      s->enc.rate.hevc = s->enc.hevc;
      s->enc.rate.av1 = s->enc.av1;
      s->enc.rate.vp9 = s->enc.vp9;
      for (int i = 0; i < cfg->count; i++)
         if (cfg->attrs[i].type == VAConfigAttribRateControl)
            s->enc.rate.cbr = cfg->attrs[i].value == VA_RC_CBR;
      s->enc.rate.active = s->enc.rate.cbr || id == AV1_AVBR_CONFIG || id == AVC_AVBR_CONFIG || id == HEVC_AVBR_CONFIG || id == HEVC10_AVBR_CONFIG;
      s->enc.width = align_to(w, 16);
      s->enc.crop_right = (s->enc.width - w) / 2;
      s->enc.height = h;
      // Software rate feedback and the 64-row padding pass depend on
      // the previous result. Never speculate past either one.
      const char *depth=getenv("GPUP_ENCODE_DEPTH");
      s->enc.dual=!s->serial_video && !s->enc.rate.active && !s->enc.av1 && !s->enc.vp9 &&
                  (!s->enc.hevc || h!=64) && (!depth || strcmp(depth,"1"));
      *ctx = ENCODE_CTX;
      return 0;
   }
   REQ(s->gpu.fd < 0 && w > 0 && w <= 3840 && h > 0 && h <= 2176 && n >= 0);
   if (!n) select_decode_layout(s,cfg,w,h);
   REQ(align_to(w, 16) == s->width && align_to(h, 16) == s->height);
   REQ(id == AV1_CONFIG || (id >= AVC_CONFIG && id <= VP9_10_CONFIG && ten_bit_config(id) == s->tenbit));
   s->codec = id == HEVC8_CONFIG ? HEVC_CONFIG : id;
   s->frame_width = s->frame_height = 0;
   memset(&s->vp9, 0, sizeof s->vp9);
   s->pitch = align_to(w * (s->tenbit ? 2 : 1), 128);
   s->uv = align_to(h, 32);
   s->surface = align_to(s->pitch * (s->uv + align_to(s->height / 2, 32)), UNIT);
   // Only the pictures leave the process. Motion vectors stay private.
   s->stride = align_to(s->width / 16 * (s->height / 16) * 128, UNIT);
   const struct drm_state *drm = c->drm_state;
   unsigned extra = MAX_SURFACES * s->stride;
   switch (s->codec) {
   case VP9_CONFIG:
   case VP9_10_CONFIG: extra = VP9_AUX; break;
   case HEVC_CONFIG: extra += HCP_AUX; break;
   case AV1_CONFIG:
      // Block-aligned MV storage followed by one aligned CDF table per picture.
      s->stride = align_to(((s->width+63)/64)*((s->height+63)/64)*1024, UNIT);
      extra = MAX_SURFACES * s->stride + AV1_AUX;
      memset(s->av1, 0, sizeof s->av1);
      break;
   }
   // Keep decode on VCS2 and encode on VIDEO. Only fall back during
   // creation, never replay a failed submission on another queue.
   memset(&s->dec,0,sizeof s->dec);
   // VP9 consumes probability state on the CPU. AV1 currently uses a
   // separate CDF layout. Both retain their single-slot path.
   unsigned depth=1;
   if (!s->serial_video && (s->codec==AVC_CONFIG || s->codec==HEVC_CONFIG)) {
      const char *limit=getenv("GPUP_DECODE_DEPTH");
      depth=limit && !strcmp(limit,"1") ? 1 : limit && !strcmp(limit,"2") ? 2 : 4;
   }
   s->dec.depth=depth;
   REQ(drm && drm->fd >= 0 && !init_queue(&s->gpu,drm->fd,depth*POOL+extra,GPUP_DECODE,s->shared));
   *ctx = 1;
   return 0;
}
static Status create(V c, VAConfigID id, int w, int h, int flags, VASurfaceID *targets, int n,
                     VAContextID *ctx) {
   SESSION;
   struct active_config cfg;
   Status config_rc=get_config(c,id,&cfg);
   if (config_rc) return config_rc;
   pthread_mutex_lock(&s->lock);
   Status rc=create_locked(c,&cfg,w,h,n,ctx);
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status destroy_locked(V c, VAContextID id) {
   SESSION;
   if (id >= SCALE_CTX && id < SCALE_CTX + VPP_COUNT) {
      struct scale_ctx *v = &s->vpp[id - SCALE_CTX];
      REQ(v->hw);
      struct gpup_3d_stats stats;
      gpup_3d_counters(v->hw, &stats);
      fprintf(stderr, "native-VA scale frames=%lu imports=%lu hits=%lu evictions=%lu mode=%s\n",
              stats.completions, stats.imports, stats.reuse, stats.evictions,
              v->plan.color == VIDEO_PQ709 ? "pq709" : v->plan.color == VIDEO_HLG709 ? "hlg709" :
              v->plan.linear ? "linear" : "nearest");
      int rc = 0;
      for (unsigned i = 1; i <= VA_SLOTS; i++)
         if (s->scaled[i] == id) {
            rc |= unbind_frame(v->hw, &s->frames[i]);
            // A future context may reuse the same numeric ID. The external
            // PRIME handle survives, but this local GPU binding does not.
            s->scaled[i] = 0;
         }
      rc |= s->video->close_scale(v->hw);
      if (v->blends)
         fprintf(stderr, "native-VA overlay frames=%u\n", v->blends);
      *v = (struct scale_ctx){0};
      REQ(!rc);
      return 0;
   }
   if (id == ENCODE_CTX) {
      REQ(s->enc.active);
      int rc = s->enc.hw ? s->video->close_encoder(s->enc.hw) : 0;
      fprintf(stderr, "native-VA %s encoded=%u IDR=%u %s=%u\n",
              s->enc.vp9 ? "VP9" : s->enc.av1 ? "AV1" : s->enc.hevc ? "HEVC" : "AVC", s->enc.count, s->enc.keys, s->enc.hevc ? "GPB" : "P",
              s->enc.count - s->enc.keys);
      const struct frame_rate *r = &s->enc.rate;
      if (r->active)
         fprintf(stderr, "native-VA %s target=%u fps=%u/%u window=%u qp=%u..%u\n", r->cbr ? "CBR" : "AVBR",
                 r->bps, r->num, r->den, r->window, r->lowest, r->highest);
      memset(&s->enc, 0, sizeof s->enc);
      REQ(!rc);
      return 0;
   }
   REQ(id == 1);
   fprintf(stderr, "native-video completed=%lu I=%u P=%u B=%u slices=%u downloads=%u\n", s->gpu.done,
           s->submitted[2], s->submitted[0], s->submitted[1], s->slices, s->images);
   int rc = release_readback(&s->linear_out);
   bool any=false;
   for (unsigned i=1;i<=MAX_SURFACES;i++) any |= s->used[i];
   if (!any) s->width=s->height=0;
   for (unsigned i = 1; i <= MAX_SURFACES; i++)
      if (!s->scaled[i]) {
         rc |= unbind_frame(&s->gpu, &s->frames[i]);
      }
   rc |= shutdown_hw(&s->gpu);
   REQ(!rc);
   return 0;
}
static Status destroy(V c, VAContextID id) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status pending = drain_pipeline(s);
   Status rc = destroy_locked(c, id);
   if (!rc) rc = pending;
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status buffer(V c, VAContextID ctx, VABufferType t, unsigned size, unsigned n, void *data,
                     VABufferID *id) {
   SESSION;
   if (t == VAEncCodedBufferType) {
      REQ(ctx == ENCODE_CTX && s->enc.active && n == 1 && size && size <= 64 * 1024 * 1024 && !data);
      size += sizeof(VACodedBufferSegment);
   } else {
      REQ(n == 1 && size && size <= 4 * 1024 * 1024);
   }
   uint8_t *payload = calloc(1, size);
   if (!payload)
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   if (data)
      memcpy(payload, data, size);
   pthread_mutex_lock(&s->lock);
   for (unsigned i = 1; i < SLOTS; i++)
      if (!s->b[i].data) {
         s->b[i] = (struct buffer){payload, size, t, 0};
         *id = i;
         pthread_mutex_unlock(&s->lock);
         return 0;
      }
   pthread_mutex_unlock(&s->lock);
   free(payload);
   return VA_STATUS_ERROR_ALLOCATION_FAILED;
}
static Status drop_buffer(V c, VABufferID id) {
   SESSION;
   REQ(id && id < SLOTS);
   pthread_mutex_lock(&s->lock);
   Status rc=retire_encodes(s,encoder_dependency(s,id,false),VA_TIMEOUT_INFINITE);
   uint8_t *payload = s->b[id].data;
   s->b[id] = (struct buffer){0};
   pthread_mutex_unlock(&s->lock);
   free(payload);
   return rc;
}
static Status map(V c, VABufferID id, void **ptr) {
   SESSION;
   REQ(id && id < SLOTS + DOWNLOADS);
   if (id < SLOTS && s->b[id].type == VAEncCodedBufferType) {
      pthread_mutex_lock(&s->lock);
      Status rc=retire_encodes(s,encoder_dependency(s,id,false),VA_TIMEOUT_INFINITE);
      if (!rc) rc=s->b[id].error;
      pthread_mutex_unlock(&s->lock);
      if (rc) return rc;
   }
   *ptr = id < SLOTS ? s->b[id].data : s->dl[id - SLOTS].data;
   REQ(*ptr);
   return 0;
}
static Status map2(V c, VABufferID id, void **ptr, uint32_t flags) { return map(c, id, ptr); }
static Status begin_locked(V c, VAContextID ctx, VASurfaceID id) {
   SESSION;
   // Reusing the same command storage needs completion. A different
   // engine can continue unless it reads or overwrites a busy picture.
   Status pending=0;
   if (ctx==ENCODE_CTX && s->enc.queued==(s->enc.dual ? 2u : 1u))
      pending=retire_encodes(s,1,VA_TIMEOUT_INFINITE);
   else if (ctx==1 && s->dec.count && s->dec.count==s->dec.depth)
      pending=retire_decodes(s,1,VA_TIMEOUT_INFINITE);
   else if (ctx>=SCALE_CTX && ctx<SCALE_CTX+VPP_COUNT) {
      struct scale_ctx *v=&s->vpp[ctx-SCALE_CTX];
      if (v->count==2) pending=retire_scale(s,v,1,VA_TIMEOUT_INFINITE);
   }
   if (pending) return pending;
   if (ctx!=ENCODE_CTX) {
      pending=ready_picture(s,id,true,VA_TIMEOUT_INFINITE);
      if (pending) return pending;
   }
   if (ctx >= SCALE_CTX && ctx < SCALE_CTX + VPP_COUNT) {
      struct scale_ctx *v = &s->vpp[ctx - SCALE_CTX];
      REQ(v->hw && id && id <= YUV_SLOTS && s->used[id] &&
          (id>MAX_SURFACES || !s->destinations[id].tiled) &&
          (!s->frames[id].alloc.v || s->scaled[id] == ctx));
      v->overlay = (struct caption){0};
      v->layer = 0;
      v->target = id;
      s->valid[id] = s->sdr[id] = false;
      v->input = 0;
      return 0;
   }
   if (ctx == ENCODE_CTX) {
      REQ(s->enc.active && id && id <= YUV_SLOTS && s->used[id]);
      // An imported surface may be produced by another process. Keep it in
      // the producer's layout. Internal decoder reconstructions stay tiled.
      s->enc.external = id <= MAX_SURFACES && s->destinations[id].imported && !s->valid[id];
      if (s->enc.external) {
         REQ(!s->enc.hevc && s->destinations[id].fd >= 0);
      } else {
         REQ(s->valid[id] && s->frames[id].size && s->frames[id].size == s->views[id].layout.size);
      }
      const struct video_layout *layout = &s->views[id].layout;
      if (s->enc.av1) {
         if (!s->enc.hw) s->enc.tenbit = layout->tenbit;
         s->enc.a1.pending.bit_length = 0;
         s->enc.a1.seg_map_size = 0;
         s->enc.a1.prefix_len = s->enc.a1.header_len = 0;
      } else if (s->enc.vp9) {
         // FFmpeg aligns the encode context to superblocks. Validate the
         // actual image against the VP9 picture parameters at EndPicture.
         REQ(!layout->tenbit);
      } else {
         REQ(layout->width == s->enc.width && layout->height == align_to(s->enc.height,16));
      }
      REQ(layout->tenbit == s->enc.tenbit);
      if (s->enc.hevc) {
         s->enc.req.pending.bit_length = 0;
         s->enc.req.prefix_len = s->enc.req.slice_bits = 0;
      }
      s->enc.avc.pending = 0;
      s->enc.input = id;
      s->enc.have_picture = s->enc.have_slice = false;
      return 0;
   }
   REQ(ctx == 1 && id && id <= MAX_SURFACES && s->used[id] && s->gpu.mem && !s->gpu.failed);
   const struct video_layout *target=&s->views[id].layout;
   REQ(target->pitch == s->pitch && target->width == s->width && target->height == s->height &&
       target->tenbit == s->tenbit && target->size == s->surface && target->uv == s->uv*s->pitch);
   // Chromium can return a completed VPP probe surface to the decoder.
   // Drop only its old GPU mapping, never the exported PRIME storage.
   if (s->scaled[id]) {
      struct scale_ctx *v = &s->vpp[s->scaled[id] - SCALE_CTX];
      REQ(v->target != id && v->input != id);
      if (unbind_frame(v->hw, &s->frames[id])) return VA_STATUS_ERROR_OPERATION_FAILED;
      s->scaled[id] = 0;
   }
   int backing=s->destinations[id].tiled ? s->destinations[id].fd : -1;
   if (bind_picture(&s->gpu,&s->frames[id],s->surface,backing))
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   s->dec.offset=((s->dec.head+s->dec.count)%s->dec.depth)*POOL;
   s->dec.reads=0;
   s->target = id;
   s->ready = false;
   s->valid[id] = false;
   s->par = s->iq = s->ns = s->nd = 0;
   return 0;
}
static Status begin(V c, VAContextID ctx, VASurfaceID id) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status rc=begin_locked(c,ctx,id);
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status render(V c, VAContextID id, VABufferID *ids, int n) {
   SESSION;
   if (id >= SCALE_CTX && id < SCALE_CTX + VPP_COUNT) {
      pthread_mutex_lock(&s->lock);
      Status rc = scale_params(s, id, ids, n);
      pthread_mutex_unlock(&s->lock);
      return rc;
   }
   if (id == ENCODE_CTX) {
      if (!s->enc.active || !s->enc.ops) return VA_STATUS_ERROR_INVALID_CONTEXT;
      return s->enc.ops->params(s, ids, n);
   }
   s->ready = false;
   REQ(id == 1 && s->target && n > 0);
   for (int i = 0; i < n; i++) {
      unsigned k = ids[i];
      REQ(k && k < SLOTS && s->b[k].data);
      unsigned len = s->b[k].bytes;
      switch (s->b[k].type) {
      case VAPictureParameterBufferType:
         REQ(!s->par && len == (s->codec == AV1_CONFIG ? sizeof(VADecPictureParameterBufferAV1) :
                     s->codec >= VP9_CONFIG ? sizeof(VADecPictureParameterBufferVP9) :
                     s->codec == HEVC_CONFIG ? sizeof(VAPictureParameterBufferHEVC) : sizeof(VAPictureParameterBufferH264)));
         s->par = k;
         break;
      case VAIQMatrixBufferType:
         REQ(!s->iq && s->codec <= HEVC_CONFIG && len == (s->codec == HEVC_CONFIG ? sizeof(VAIQMatrixBufferHEVC) : sizeof(VAIQMatrixBufferH264)));
         s->iq = k;
         break;
      case VASliceParameterBufferType:
         REQ(s->ns < MAX_SLICES && len == (s->codec == AV1_CONFIG ? sizeof(VASliceParameterBufferAV1) :
                     s->codec >= VP9_CONFIG ? sizeof(VASliceParameterBufferVP9) :
                     s->codec == HEVC_CONFIG ? sizeof(VASliceParameterBufferHEVC) : sizeof(VASliceParameterBufferH264)));
         s->sl[s->ns++] = k;
         break;
      case VASliceDataBufferType:
         REQ(s->nd < MAX_SLICES);
         s->input[s->nd++] = k;
         break;
      default:
         return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
      }
   }
   s->ready = true;
   return 0;
}
static Status end_locked(V c, VAContextID id) {
   SESSION;
   if (id >= SCALE_CTX && id < SCALE_CTX + VPP_COUNT) {
      unsigned dst = s->vpp[id - SCALE_CTX].target;
      Status rc = scale_end(s,id);
      if (!rc && dst<=MAX_SURFACES && s->destinations[dst].fd>=0) {
         rc = finish_target(c,dst);
         if (rc) s->valid[dst] = false;
      }
      return rc;
   }
   if (id == ENCODE_CTX) {
      return finish_encode(c,s);
   }
   REQ(id == 1 && s->ready && s->par && (s->codec != AVC_CONFIG || s->iq) && s->ns && s->ns == s->nd && s->target && !s->gpu.failed);
   s->ready = false;
   REQ(s->b[s->par].data && s->b[s->sl[0]].data);
   unsigned type;
   Status status = s->video->submit_decode(s, &type);
   if (status) {
      if (s->gpu.failed) retire_decodes(s,s->dec.count,VA_TIMEOUT_INFINITE);
      return status;
   }
   if (s->codec == VP9_CONFIG || s->codec == VP9_10_CONFIG) {
      const VADecPictureParameterBufferVP9 *vp = (void *)s->b[s->par].data;
      s->vp9_picture=*vp;
      s->frame_width = vp->frame_width;
      s->frame_height = vp->frame_height;
   } else if (s->codec == AV1_CONFIG) {
      const VADecPictureParameterBufferAV1 *av = (void *)s->b[s->par].data;
      s->frame_width = av->frame_width_minus1 + 1u;
      s->frame_height = av->frame_height_minus1 + 1u;
   }
   s->dec.jobs[s->dec.offset/POOL]=(struct decode_job){s->target,s->dec.reads};
   s->dec.count++;
   if (s->dec.count>s->decode_peak) s->decode_peak=s->dec.count;
   if (s->serial_video || !private_picture(s,s->target)) {
      Status rc=retire_decodes(s,s->dec.count,VA_TIMEOUT_INFINITE);
      if (!rc) rc=finish_target(c,s->target);
      if (rc) return rc;
   } else {
      record_submission(s,0);
   }
   s->submitted[type]++;
   s->slices += s->ns;
   s->valid[s->target] = true;
   s->target = 0;
   return 0;
}
static Status end(V c, VAContextID id) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status rc=end_locked(c,id);
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status sync2(V c, VASurfaceID id, uint64_t timeout) {
   SESSION;
   // FFmpeg synchronizes a fresh destination before vaPutImage. A surface
   // with no outstanding producer is idle, but cannot yet be read or exported.
   if (!lock_for_sync(s,&timeout)) return VA_STATUS_ERROR_TIMEDOUT;
   bool known=id && id<=VA_SLOTS && s->used[id] &&
              (s->valid[id] || s->captions[id].width || (!s->frames[id].alloc.v && !s->scaled[id]));
   Status rc=known ? ready_picture(s,id,true,timeout) : VA_STATUS_ERROR_INVALID_SURFACE;
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status query_surface(V c, VASurfaceID id, VASurfaceStatus *result) {
   if (!result) return VA_STATUS_ERROR_INVALID_PARAMETER;
   Status rc=sync2(c,id,0);
   if (rc && rc!=VA_STATUS_ERROR_TIMEDOUT) return rc;
   *result=rc ? VASurfaceRendering : VASurfaceReady;
   return 0;
}
static Status sync_surface(V c, VASurfaceID id) { return sync2(c, id, VA_TIMEOUT_INFINITE); }
static Status formats(V c, VAImageFormat *f, int *n) {
   *n = 3;
   f[2] = bgra;
   f[0] = nv;
   f[1] = ten;
   return 0;
}
// VAImage cannot directly represent a tiled reconstruction or an opaque
// PRIME destination. libva specifies OPERATION_FAILED for a surface without
// a direct CPU mapping, so clients can use CreateImage and PutImage.
static Status derive_image(V c, VASurfaceID id, VAImage *img) {
   SESSION;
   if (!img) return VA_STATUS_ERROR_INVALID_PARAMETER;
   if (!id || id > VA_SLOTS) return VA_STATUS_ERROR_INVALID_SURFACE;
   pthread_mutex_lock(&s->lock);
   bool exists = s->used[id];
   pthread_mutex_unlock(&s->lock);
   return exists ? VA_STATUS_ERROR_OPERATION_FAILED : VA_STATUS_ERROR_INVALID_SURFACE;
}
static Status image(V c, VAImageFormat *f, int w, int h, VAImage *img) {
   SESSION;
   bool p010 = f->fourcc == VA_FOURCC_P010;
   bool rgb = f->fourcc == VA_FOURCC_BGRA;
   REQ((rgb || p010 || f->fourcc == VA_FOURCC_NV12) && w > 0 && h > 0 && !(w % 2) && !(h % 2) &&
       w <= 3840 && h <= 2160);
   unsigned row = w * (p010 ? 2 : 1);
   *img = (VAImage){.format = p010 ? ten : nv,
                    .width = w,
                    .height = h,
                    .num_planes = 2,
                    .pitches = {row, row},
                    .offsets = {0, row * h},
                    .data_size = row * h * 3 / 2};
   if (rgb)
      *img = (VAImage){.format=bgra, .width=w, .height=h, .num_planes=1,
                       .pitches={w*4}, .data_size=w*h*4};
   // The download thread and decoder own disjoint buffer IDs.
   pthread_mutex_lock(&s->lock);
   for (unsigned i = 0; i < DOWNLOADS; i++)
      if (!s->dl[i].data) {
         const struct drm_state *drm = c->drm_state;
         uint8_t *payload = NULL;
         if (!i && !rgb && img->data_size >= 1024*1024 && drm && drm->fd >= 0)
            payload = reserve_readback(&s->rd, drm->fd, img);
         s->dl[i].linear_gpu = payload != NULL;
         if (!payload) payload = malloc(img->data_size);
         if (!payload) break;
         img->image_id = img->buf = SLOTS + i;
         s->dl[i].img = *img;
         s->dl[i].data = payload;
         pthread_mutex_unlock(&s->lock);
         return 0;
      }
   pthread_mutex_unlock(&s->lock);
   return VA_STATUS_ERROR_ALLOCATION_FAILED;
}
static Status drop_image(V c, VAImageID id) {
   SESSION;
   REQ(id >= SLOTS && id < SLOTS + DOWNLOADS);
   pthread_mutex_lock(&s->lock);
   uint8_t *ptr = s->dl[id - SLOTS].linear_gpu ? NULL : s->dl[id - SLOTS].data;
   s->dl[id - SLOTS].data = NULL;
   pthread_mutex_unlock(&s->lock);
   free(ptr);
   return 0;
}
// VA clients can supply software-filtered frames with vaPutImage. Keep the
// PRIME object unbound until a consumer imports it into its own GPU context.
static int new_upload_frame(int fd, struct gpup_frame *f, unsigned size) {
   struct dxgdrm_create create={.size=size};
   if (ioctl(fd, DRM_IOCTL_DXGDRM_CREATE, &create)) return -1;
   struct drm_prime_handle ph={.handle=create.handle,.flags=DRM_CLOEXEC|DRM_RDWR};
   struct drm_gem_close drop={.handle=create.handle};
   int rc=ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph);
   if (ioctl(fd, DRM_IOCTL_GEM_CLOSE, &drop) || rc) {
      if (!rc) close(ph.fd);
      return -1;
   }
   *f=(struct gpup_frame){.prime=ph.fd,.reservation=MAP_FAILED,.size=size};
   return 0;
}

static int copy_linear_image(uint8_t *linear, const VAImage *img, int fd,
                             const struct video_layout *layout, bool upload) {
   unsigned w=img->width, h=img->height;
   unsigned row_bytes=w*(layout->tenbit?2:1);
   uint8_t *tiles=mmap(NULL,layout->size,upload?PROT_WRITE:PROT_READ,MAP_SHARED,fd,0);
   if (tiles==MAP_FAILED) return -1;
   unsigned direction=upload?DMA_BUF_SYNC_WRITE:DMA_BUF_SYNC_READ;
   struct dma_buf_sync sync={.flags=DMA_BUF_SYNC_START|direction};
   if (ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)) {
      munmap(tiles,layout->size);
      return -1;
   }
   for (unsigned j=0;j<h+h/2;j++) {
      unsigned row=j<h?j:j-h+layout->uv/layout->pitch;
      unsigned start=(row/32)*layout->pitch*32+(row%32/8)*1024+(row%8/4)*256+(row%4)*16;
      unsigned offset=j<h?j*img->pitches[0]:img->offsets[1]+(j-h)*img->pitches[1];
      for (unsigned i=0;i<row_bytes;i+=16) {
         unsigned off=start+i/128*4096+i%128/64*512+(i%64/16)*64;
         unsigned len=row_bytes-i<16?row_bytes-i:16;
         if (upload) memcpy(tiles+off,linear+offset+i,len);
         else memcpy(linear+offset+i,tiles+off,len);
      }
   }
   sync.flags=DMA_BUF_SYNC_END|direction;
   int rc=ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync);
   munmap(tiles,layout->size);
   return rc;
}

static Status upload_video(V c, VASurfaceID id, unsigned index, unsigned w, unsigned h) {
   SESSION;
   struct gpup_frame *f=&s->frames[id];
   const struct video_layout *layout=&s->views[id].layout;
   const VAImage *img=&s->dl[index].img;
   uint8_t *pixels=s->dl[index].data;
   const struct drm_state *drm=c->drm_state;
   if (id<=MAX_SURFACES && s->destinations[id].fd>=0) return VA_STATUS_ERROR_UNIMPLEMENTED;
   REQ(drm && drm->fd>=0 && !s->scaled[id] && !f->alloc.v && pixels &&
       img->width==w && img->height==h && w<=layout->width && h<=layout->height &&
       align_to(w,16)==layout->width && align_to(h,16)==layout->height &&
       img->format.fourcc==(layout->tenbit?VA_FOURCC_P010:VA_FOURCC_NV12));
   s->valid[id]=s->sdr[id]=false;
   if (!f->size && new_upload_frame(drm->fd,f,layout->size)) return VA_STATUS_ERROR_ALLOCATION_FAILED;
   if (s->dl[index].linear_gpu && layout->pitch==img->pitches[0] && layout->uv==img->offsets[1] &&
       layout->size>=img->data_size) {
      struct readback *r=&s->rd;
      struct gpup_frame *dst=get_image(&r->gpu,&r->cache,f->prime,layout->size);
      if (!dst || convert_tiling(&r->gpu,(uintptr_t)pixels,dst->addr,w,h,layout->pitch,
                                 layout->uv/layout->pitch,layout->tenbit,true))
         return VA_STATUS_ERROR_OPERATION_FAILED;
      s->gpu_uploads++;
   } else if (copy_linear_image(pixels,img,f->prime,layout,true))
      return VA_STATUS_ERROR_OPERATION_FAILED;
   s->uploads++;
   s->valid[id]=true;
   return 0;
}

static bool blank_row(const uint8_t *p, unsigned pitch) {
   // An even BGRA width gives whole 64-bit words on each row.
   uint64_t nonzero = 0;
   for (unsigned x = 0; x < pitch; x += 8) {
      uint64_t word;
      memcpy(&word, p+x, sizeof word);
      nonzero |= word;
   }
   return !nonzero;
}

// The subtitle has its own lifetime. No video frame is mapped by this path.
static Status put_image_locked(V c, VASurfaceID id, VAImageID image, int x, int y,
                             unsigned w, unsigned h, int dx, int dy, unsigned dw, unsigned dh) {
   SESSION;
   REQ(id && id <= VA_SLOTS && s->used[id] &&
       !x && !y && !dx && !dy && w == dw && h == dh &&
       image >= SLOTS && image < SLOTS + DOWNLOADS);
   if (!s->captions[id].width) return upload_video(c,id,image-SLOTS,w,h);
   struct caption *a = &s->captions[id];
   const VAImage *img = &s->dl[image - SLOTS].img;
   const uint8_t *data = s->dl[image - SLOTS].data;
   REQ(data && !(w & 1) && img->format.fourcc == VA_FOURCC_BGRA && img->width == w && img->height == h &&
       a->width == w && a->height == h);
   if (!a->pixels)
      a->pixels = malloc(img->data_size);
   if (!a->pixels) return VA_STATUS_ERROR_ALLOCATION_FAILED;
   // PGS often changes only a few rows of a 4K canvas. Keep the original
   // coordinates for the sampler but do not copy full transparent margins.
   unsigned pitch = w * 4, first = 0, end = h;
   while (first < end && blank_row(data + first*pitch, pitch)) first++;
   while (end > first && blank_row(data + (end-1)*pitch, pitch)) end--;
   if (a->serial && a->first==first && a->end==end &&
       !memcmp(a->pixels + first*pitch, data + first*pitch, (end-first)*pitch)) {
      s->caption_hits++;
      s->valid[id]=true;
      return 0;
   }
   a->first = first;
   a->end = end;
   if (first < end)
      memcpy(a->pixels + first*pitch, data + first*pitch, (end-first)*pitch);
   a->serial = ++s->serial;
   s->valid[id] = true;
   return 0;
}
static Status put_image(V c, VASurfaceID id, VAImageID image, int x, int y,
                             unsigned w, unsigned h, int dx, int dy, unsigned dw, unsigned dh) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status rc = ready_picture(s,id,true,VA_TIMEOUT_INFINITE);
   if (!rc) rc = put_image_locked(c, id, image, x, y, w, h, dx, dy, dw, dh);
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status download(V c, VASurfaceID id, int x, int y, unsigned w, unsigned h, VAImageID image) {
   SESSION;
   REQ(!sync_surface(c, id) && s->valid[id] && s->frames[id].size && !x && !y && image >= SLOTS && image < SLOTS + DOWNLOADS &&
       w == s->dl[image - SLOTS].img.width && h == s->dl[image - SLOTS].img.height &&
       s->dl[image - SLOTS].data);
   const struct video_layout *layout = &s->views[id].layout;
   REQ(!s->captions[id].width && w <= layout->width && h <= layout->height &&
       s->dl[image - SLOTS].img.format.fourcc == (layout->tenbit ? VA_FOURCC_P010 : VA_FOURCC_NV12));
   // Tile4 to linear NV12/P010 for explicitly requested CPU downloads.
   const VAImage *img = &s->dl[image - SLOTS].img;
   int fd = s->frames[id].prime;
   uint8_t *dst = s->dl[image - SLOTS].data;
   if (s->dl[image-SLOTS].linear_gpu && layout->pitch == img->pitches[0] &&
       layout->uv == img->offsets[1] && layout->size >= img->data_size) {
      struct readback *r = &s->rd;
      struct gpup_frame *src_frame = get_image(&r->gpu,&r->cache,fd,layout->size);
      if (!src_frame || detile(&r->gpu,src_frame->addr,(uintptr_t)dst,w,h,
                                layout->pitch,layout->uv/layout->pitch,layout->tenbit))
         return VA_STATUS_ERROR_OPERATION_FAILED;
      s->images++;
      return 0;
   }
   if (copy_linear_image(dst,img,fd,layout,false)) return VA_STATUS_ERROR_OPERATION_FAILED;
   s->images++;
   return 0;
}
// A client may export a pool before the first decode. Allocate the PRIME
// storage once and attach it to the producer queue on the first submission.
static Status ensure_storage(V c, VASurfaceID id) {
   SESSION;
   REQ(id && id<=YUV_SLOTS && s->used[id]);
   if (s->frames[id].size) return 0;
   const struct drm_state *drm=c->drm_state;
   const struct video_layout *l=&s->views[id].layout;
   if (id>MAX_SURFACES || !s->destinations[id].tiled)
      return !drm || new_upload_frame(drm->fd,&s->frames[id],l->size) ?
         VA_STATUS_ERROR_ALLOCATION_FAILED : VA_STATUS_SUCCESS;
   int fd=fcntl(s->destinations[id].fd,F_DUPFD_CLOEXEC,3);
   if (fd<0) return VA_STATUS_ERROR_ALLOCATION_FAILED;
   s->frames[id]=(struct gpup_frame){.prime=fd,.size=l->size,.reservation=MAP_FAILED};
   return 0;
}
static Status export_locked(V c, VASurfaceID id, uint32_t type, uint32_t flags, void *desc) {
   SESSION;
   if (getenv("GPUP_TRACE_GBM"))
      fprintf(stderr,"gpup export id=%u type=%x flags=%x\n",id,type,flags);
   if (type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2)
      return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
   REQ(desc && id && id<=YUV_SLOTS && s->used[id] && s->target!=id &&
       !(flags & ~(VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_WRITE_ONLY |
                   VA_EXPORT_SURFACE_COMPOSED_LAYERS |
                   VA_EXPORT_SURFACE_SEPARATE_LAYERS)) &&
       !((flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) && (flags & VA_EXPORT_SURFACE_COMPOSED_LAYERS)));
   const struct video_layout *layout = &s->views[id].layout;
   // Reverse mapping lets a Vulkan producer write directly to an
   // encoder input. Never redirect a display export, decode reference,
   // active processing target or externally supplied pool to new storage.
   bool write = flags & VA_EXPORT_SURFACE_WRITE_ONLY;
   if (write) {
      if (!(flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) ||
          (flags & VA_EXPORT_SURFACE_READ_ONLY) || s->frames[id].alloc.v ||
          (s->frames[id].size && !s->write_pool[id]) ||
          s->scaled[id] || (id <= MAX_SURFACES && s->destinations[id].fd >= 0))
         return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
      for (unsigned i = 0; i < VPP_COUNT; i++)
         if (s->vpp[i].target == id || (s->vpp[i].target && s->vpp[i].input == id))
            return VA_STATUS_ERROR_SURFACE_BUSY;
   }
   // A display client may export separate R/GR textures before any decode.
   // Keep that linear output stable. Decode references remain in Tile4.
   // Explicitly negotiated or already allocated storage never changes layout.
   if (!write && (flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) && !s->explicit_layout[id] &&
       id<=MAX_SURFACES && s->destinations[id].fd<0 && !s->frames[id].size && !s->valid[id]) {
      struct gpup_frame blank;
      const struct drm_state *drm=c->drm_state;
      if (!drm || new_upload_frame(drm->fd,&blank,layout->size)) return VA_STATUS_ERROR_ALLOCATION_FAILED;
      s->destinations[id]=(struct va_target){.fd=blank.prime};
   }
   bool linear=id<=MAX_SURFACES && s->destinations[id].fd>=0 && !s->destinations[id].tiled;
   if (!linear) {
      Status rc=ensure_storage(c,id);
      if (rc) return rc;
   }
   int fd = fcntl(linear?s->destinations[id].fd:s->frames[id].prime,F_DUPFD_CLOEXEC,3);
   if (fd < 0)
      return VA_STATUS_ERROR_OPERATION_FAILED;
   VADRMPRIMESurfaceDescriptor *d = desc;
   *d = (VADRMPRIMESurfaceDescriptor){
       .fourcc = layout->tenbit ? VA_FOURCC_P010 : VA_FOURCC_NV12, .width = layout->width, .height = layout->height,
       .num_objects = 1, .objects = {{.fd = fd, .size = layout->size,
                                      .drm_format_modifier = linear ? DRM_FORMAT_MOD_LINEAR : I915_FORMAT_MOD_4_TILED}},
       .num_layers = 1, .layers = {{.drm_format = layout->tenbit ? DRM_FORMAT_P010 : DRM_FORMAT_NV12, .num_planes = 2,
                                   .offset = {0, layout->uv}, .pitch = {layout->pitch, layout->pitch}}}};
   if (flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) {
      d->num_layers = 2;
      d->layers[0].drm_format = layout->tenbit ? DRM_FORMAT_R16 : DRM_FORMAT_R8;
      d->layers[0].num_planes = d->layers[1].num_planes = 1;
      d->layers[1].drm_format = layout->tenbit ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88;
      d->layers[1].pitch[0] = layout->pitch;
      d->layers[1].offset[0] = layout->uv;
      d->layers[0].offset[1] = d->layers[0].pitch[1] = 0;
   }
   return 0;
}
static Status export_frame(V c,VASurfaceID id,uint32_t type,uint32_t flags,void *desc) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status rc = ready_picture(s,id,true,VA_TIMEOUT_INFINITE);
   if (!rc) rc=export_locked(c,id,type,flags,desc);
   if (!rc) {
      s->exported[id] = true;
      if (flags & VA_EXPORT_SURFACE_WRITE_ONLY) {
         // VA requires the client to complete external writes before
         // consuming the shared surface. No VA producer fence is pending.
         s->write_pool[id] = true;
         s->valid[id] = true;
         s->sdr[id] = false;
      }
   }
   pthread_mutex_unlock(&s->lock);
   return rc;
}
// Sharing is only valid when the VA and CL entry points resolve to this
// same loaded driver. The application holds the VA display and surface.
V gpup_va_context(VADisplay display) {
   VADisplayContextP d = display;
   if (!d || d->vadpy_magic != VA_DISPLAY_MAGIC) return NULL;
   V c = d->pDriverContext;
   return c && c->pDriverData && c->vtable && c->vtable->vaExportSurfaceHandle == export_frame ? c : NULL;
}
// A write submitted through the CL interface must target the very same
// unbound output storage that will later be imported by the encoder.
static bool same_storage(int a, int b) {
   struct stat x,y;
   return !fstat(a,&x) && !fstat(b,&y) && x.st_dev==y.st_dev && x.st_ino==y.st_ino;
}
int gpup_va_compute(VADisplay display,VASurfaceID src,int a,VASurfaceID dst,int b,bool done) {
   V c=gpup_va_context(display);
   if (!c || !src || src>YUV_SLOTS || !dst || dst>YUV_SLOTS || src==dst) return -1;
   SESSION;
   pthread_mutex_lock(&s->lock);
   bool ok=!ready_picture(s,src,false,VA_TIMEOUT_INFINITE) &&
      !ready_picture(s,dst,true,VA_TIMEOUT_INFINITE) &&
      s->used[src] && s->valid[src] && s->used[dst] && !s->scaled[dst] &&
      (dst>MAX_SURFACES || s->destinations[dst].fd<0) && !s->frames[dst].alloc.v &&
      s->views[src].layout.tenbit && !s->views[dst].layout.tenbit &&
      s->frames[src].size && s->frames[dst].size &&
      same_storage(a,s->frames[src].prime) && same_storage(b,s->frames[dst].prime);
   if (ok) s->valid[dst]=s->sdr[dst]=done;
   pthread_mutex_unlock(&s->lock);
   return ok ? 0 : -1;
}
static Status terminate(V c) {
   SESSION;
   if (s->trace_pipeline)
      fprintf(stderr,"native-VA encode depth=%u concurrent=%u caption_hits=%u\n",
              s->encode_peak,s->encode_busy,s->caption_hits);
   if (s->trace_pipeline)
      fprintf(stderr,"native-VA decode depth=%u concurrent=%u\n",s->decode_peak,s->decode_busy);
   if (s->trace_pipeline)
      fprintf(stderr,"native-VA fences decode_vpp=%u vpp_vpp=%u to_encode=%u ready=%u cpu=%u rejected=%u vpp_depth=%u\n",
              s->gpu_waits[0],s->gpu_waits[1],s->gpu_waits[2],s->ready_inputs,
              s->cpu_waits,s->wait_errors,s->vpp_peak);
   if (s->trace_pipeline)
      fprintf(stderr,"native-VA pipeline decode=%u vpp=%u encode=%u paired=%u triple=%u\n",
              s->deferred[0],s->deferred[1],s->deferred[2],s->pairs,s->triples);
   if (s->uploads) fprintf(stderr,"native-VA uploads=%u ve=%u\n",s->uploads,s->gpu_uploads);
   if (s->enc.active)
      destroy(c, ENCODE_CTX);
   for (unsigned i = 0; i < VPP_COUNT; i++)
      if (s->vpp[i].hw)
         destroy(c, SCALE_CTX+i);
   for (unsigned i = 1; i <= VA_SLOTS; i++)
      free(s->captions[i].pixels);
   if (s->gpu.fd >= 0)
      destroy(c, 1);
   for (unsigned i = 1; i <= VA_SLOTS; i++)
      release_frame(NULL, &s->frames[i]);
   for (unsigned i = 0; i < SLOTS; i++)
      free(s->b[i].data);
   for (unsigned i = 0; i < DOWNLOADS; i++)
      if (!s->dl[i].linear_gpu) free(s->dl[i].data);
   release_readback(&s->rd);
   release_readback(&s->linear_out);
   for (unsigned i=1;i<=MAX_SURFACES;i++)
      if (s->destinations[i].fd>=0) close(s->destinations[i].fd);
   pthread_mutex_destroy(&s->lock);
   free(s);
   c->pDriverData = NULL;
   return 0;
}
VAStatus __vaDriverInit_1_22(V c) {
   if (!c->drm_state || (c->display_type != VA_DISPLAY_DRM && c->display_type != VA_DISPLAY_DRM_RENDERNODES))
      return VA_STATUS_ERROR_OPERATION_FAILED;
   const struct drm_state *drm = c->drm_state;
   const struct gpup_backend *hw = open_backend(drm->fd, NULL);
   const struct video_ops *video = hw ? video_backend(hw->video) : NULL;
   if (!video) return VA_STATUS_ERROR_OPERATION_FAILED;
   struct session *s = calloc(1, sizeof *s);
   if (!s)
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   if (pthread_mutex_init(&s->lock, NULL)) {
      free(s);
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   }
   for (unsigned i=1;i<=MAX_SURFACES;i++) s->destinations[i].fd=-1;
   s->video = video;
   s->shared=getenv("GPUP_SEPARATE_DEVICES") ? NULL : &s->group;
   s->serial_video = getenv("GPUP_SERIAL_VIDEO") != NULL;
   s->cpu_wait = s->serial_video || !s->shared || getenv("GPUP_CPU_WAIT");
   const char *depth = getenv("GPUP_VPP_DEPTH");
   s->single_vpp = s->serial_video || !s->shared || (depth && !strcmp(depth,"1"));
   s->trace_pipeline = getenv("GPUP_TRACE_PIPELINE") != NULL;
   atomic_init(&s->images, 0);
   s->gpu.fd = -1;
   c->pDriverData = s;
   c->version_major = 1;
   c->version_minor = 22;
   c->max_profiles = PROFILES;
   c->max_entrypoints = 2;
   c->max_attributes = CONFIG_ATTRIBUTES;
   c->max_image_formats = 3;
   c->max_subpic_formats = c->max_display_attributes = 1;
   c->str_vendor = hw->va_name;
   struct VADriverVTable *t = c->vtable;
   set_stubs(t);
   if (c->vtable_vpp) {
      c->vtable_vpp->version = VA_DRIVER_VTABLE_VPP_VERSION;
      c->vtable_vpp->vaQueryVideoProcFilters = scale_filters;
      c->vtable_vpp->vaQueryVideoProcFilterCaps = filter_caps;
      c->vtable_vpp->vaQueryVideoProcPipelineCaps = pipeline_caps;
   }
   t->vaTerminate = terminate;
   t->vaQueryConfigProfiles = profiles;
   t->vaQueryConfigEntrypoints = entry;
   t->vaGetConfigAttributes = attrs;
   t->vaCreateConfig = config;
   t->vaQueryConfigAttributes = query_config;
   t->vaDestroyConfig = drop_config;
   t->vaCreateSurfaces = surface_old;
   t->vaCreateSurfaces2 = surfaces;
   t->vaDestroySurfaces = drop_surfaces;
   t->vaQuerySurfaceAttributes = attributes;
   t->vaCreateContext = create;
   t->vaDestroyContext = destroy;
   t->vaCreateBuffer = buffer;
   t->vaMapBuffer = map;
   t->vaMapBuffer2 = map2;
   t->vaUnmapBuffer = no_op;
   t->vaDestroyBuffer = drop_buffer;
   t->vaBeginPicture = begin;
   t->vaRenderPicture = render;
   t->vaEndPicture = end;
   t->vaSyncBuffer = sync_coded;
   t->vaSyncSurface = sync_surface;
   t->vaSyncSurface2 = sync2;
   t->vaQuerySurfaceStatus = query_surface;
   t->vaQueryImageFormats = formats;
   t->vaCreateImage = image;
   t->vaDeriveImage = derive_image;
   t->vaDestroyImage = drop_image;
   t->vaGetImage = download;
   t->vaPutImage = put_image;
   t->vaExportSurfaceHandle = export_frame;
   return 0;
}
