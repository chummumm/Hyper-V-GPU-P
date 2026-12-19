// SPDX-License-Identifier: MIT
#pragma once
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
       VA_SLOTS = YUV_SLOTS + MAX_SURFACES, SLOTS = 384, DOWNLOADS = 16, MAX_SLICES = 16 };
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
#include "vvc_state.h"
struct session {
   const struct video_ops *video;
   const struct gpup_backend *hw;
   const struct gpup_packets *packets;
   bool can_decode, can_encode, can_process, compute_vpp;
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
   struct vvc_context vvc;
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
