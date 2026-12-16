// SPDX-License-Identifier: MIT
// Progressive VA decoding, optional 3D video processing and AVC encoding.
#include <va/va_backend.h>
#include <va/va_backend_vpp.h>
#include "video_scale.h"
#include "render.h"
#include <va/va_drmcommon.h>
#include <pthread.h>
#include <stdatomic.h>
#include "device.h"
#include "shared.h"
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
};
enum { VA_SLOTS = MAX_SURFACES * 3, SLOTS = 64, DOWNLOADS = 16, MAX_SLICES = 16 };
struct session {
   struct gpu gpu;
   struct gpup_frame frames[VA_SLOTS + 1];
   struct video_view views[VA_SLOTS + 1];
   struct {
      struct gpu *hw;
      VASurfaceID input, target;
      struct video_view src, dst;
      bool linear, pq;
   } scale;
   unsigned width, height, pitch, uv, surface, stride, target;
   bool used[VA_SLOTS + 1], valid[VA_SLOTS + 1], scaled[VA_SLOTS + 1], sdr[VA_SLOTS + 1];
   struct buffer b[SLOTS];
   pthread_mutex_t lock;
   unsigned par, iq, ns, nd, sl[MAX_SLICES], input[MAX_SLICES], slices;
   bool ready, tenbit;
   unsigned codec, frame_width, frame_height;
   struct { bool shown, inter; unsigned parity; } vp9;
   struct av1_ref {
      uint8_t hint, saved[7];
      bool inter;
   } av1[MAX_SURFACES + 1];
   struct {
      struct gpup_encoder *hw;
      VASurfaceID input, previous;
      unsigned width, height, count, keys, crop_right;
      bool active, have_picture, have_slice;
      VAEncPictureParameterBufferH264 picture;
      VAEncSliceParameterBufferH264 slice;
   } enc;
   atomic_uint images;
   unsigned submitted[3];
   struct {
      VAImage img;
      uint8_t *data;
   } dl[DOWNLOADS];
};
#include "mfx.h"
#include "hcp.h"
#include "vp9.h"
#include "av1.h"
#define SESSION struct session *s = c->pDriverData
static VAProfile supported[] = {VAProfileH264ConstrainedBaseline, VAProfileH264Main, VAProfileH264High, VAProfileHEVCMain10, VAProfileVP9Profile0, VAProfileVP9Profile2, VAProfileAV1Profile0, VAProfileNone};
static VAImageFormat nv = {.fourcc = VA_FOURCC_NV12, .byte_order = VA_LSB_FIRST, .bits_per_pixel = 12};
static VAImageFormat ten = {.fourcc = VA_FOURCC_P010, .byte_order = VA_LSB_FIRST, .bits_per_pixel = 24};
enum { AVC_CONFIG = 1, HEVC_CONFIG, VP9_CONFIG, VP9_10_CONFIG, AV1_CONFIG, ENCODE_CONFIG, SCALE_CONFIG, PROFILES = sizeof supported / sizeof supported[0] };
static unsigned config_id(VAProfile p) {
   switch (p) {
   case VAProfileAV1Profile0: return AV1_CONFIG;
   case VAProfileHEVCMain10: return HEVC_CONFIG;
   case VAProfileVP9Profile0: return VP9_CONFIG;
   case VAProfileVP9Profile2: return VP9_10_CONFIG;
   default: return AVC_CONFIG;
   }
}
static bool ten_bit_config(unsigned id) { return id == HEVC_CONFIG || id == VP9_10_CONFIG; }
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
         if (p == VAProfileH264High)
            e[(*n)++] = VAEntrypointEncSliceLP;
         return 0;
      }
   *n = 0;
   return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
}
static Status attrs(V c, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n) {
   if (e == VAEntrypointEncSliceLP && p == VAProfileH264High) {
      for (int i = 0; i < n; i++) {
         switch (a[i].type) {
         case VAConfigAttribRTFormat: a[i].value = VA_RT_FORMAT_YUV420; break;
         case VAConfigAttribRateControl: a[i].value = VA_RC_CQP; break;
         case VAConfigAttribEncMaxRefFrames:
         case VAConfigAttribEncMaxSlices: a[i].value = 1; break;
         case VAConfigAttribEncPackedHeaders:
         case VAConfigAttribEncInterlaced: a[i].value = 0; break;
         default: a[i].value = VA_ATTRIB_NOT_SUPPORTED; break;
         }
      }
      return 0;
   }
   if (e != VAEntrypointVLD && !(p == VAProfileNone && e == VAEntrypointVideoProc))
      return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
   for (int i = 0; i < n; i++)
      a[i].value = a[i].type == VAConfigAttribRTFormat ?
                       ((p == VAProfileAV1Profile0 || p == VAProfileNone) ? VA_RT_FORMAT_YUV420 | VA_RT_FORMAT_YUV420_10 :
                        ten_bit_config(config_id(p)) ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420) :
                       VA_ATTRIB_NOT_SUPPORTED;
   return 0;
}
static Status config(V c, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n, VAConfigID *id) {
   VAEntrypoint expect[2];
   int count;
   REQ(!entry(c, p, expect, &count));
   if (e == VAEntrypointEncSliceLP && count == 2) {
      for (int i = 0; i < n; i++) {
         VAConfigAttrib cap = {.type = a[i].type};
         REQ(!attrs(c, p, e, &cap, 1) && cap.value != VA_ATTRIB_NOT_SUPPORTED && a[i].value == cap.value);
      }
      *id = ENCODE_CONFIG;
      return 0;
   }
   REQ(e == expect[0]);
   *id = p == VAProfileNone ? SCALE_CONFIG : config_id(p);
   return 0;
}
static Status no_op(V c, unsigned id) { return 0; }
static Status attributes(V c, VAConfigID id, VASurfaceAttrib *a, unsigned *n) {
   unsigned count = id == AV1_CONFIG || id == SCALE_CONFIG ? 2 : 1;
   if (a) {
      REQ(*n >= count);
      *a = (VASurfaceAttrib){.type = VASurfaceAttribPixelFormat,
                             .flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE,
                             .value = {.type = VAGenericValueTypeInteger, .value.i = ten_bit_config(id) ? VA_FOURCC_P010 : VA_FOURCC_NV12}};
      if (count == 2) {
         a[1] = a[0];
         a[1].value.value.i = VA_FOURCC_P010;
      }
   }
   *n = count;
   return 0;
}
static unsigned align_to(unsigned a, unsigned b) { return (a + b - 1) & ~(b - 1); }
#include "vdenc.h"
#include "va_encode.h"
#include "va_scale.h"
static Status surfaces_locked(V c, unsigned format, unsigned w, unsigned h, VASurfaceID *ids, unsigned n,
                       VASurfaceAttrib *a, unsigned ac) {
   SESSION;
   bool tenbit = format == VA_RT_FORMAT_YUV420_10;
   REQ((tenbit || format == VA_RT_FORMAT_YUV420) && w && h && w <= 3840 && h <= 2160 && n <= MAX_SURFACES);
   for (unsigned i = 0; i < ac; i++)
      REQ((a[i].type != VASurfaceAttribPixelFormat || a[i].value.value.i == (int)(tenbit ? VA_FOURCC_P010 : VA_FOURCC_NV12)) &&
          (a[i].type != VASurfaceAttribMemoryType ||
           a[i].value.value.i == VA_SURFACE_ATTRIB_MEM_TYPE_VA));
   unsigned width = align_to(w, 16), height = align_to(h, 16);
   // Keep hardware reference indices in [1, MAX_SURFACES]. A second
   // pool can have a different format, size, pitch and chroma-plane offset.
   if (!s->width) {
      s->tenbit = tenbit;
      s->width = width;
      s->height = height;
   }
   bool primary = width == s->width && height == s->height && tenbit == s->tenbit;
   unsigned first = primary ? 1 : MAX_SURFACES + 1;
   unsigned available = 0;
   for (unsigned i = first; i <= VA_SLOTS; i++)
      available += !s->used[i];
   REQ(available >= n);
   unsigned pitch = align_to(width * (tenbit ? 2 : 1), 128);
   unsigned uv = pitch * align_to(height, 32);
   unsigned size = align_to(uv + pitch * align_to(height / 2, 32), UNIT);
   for (unsigned i = first; i <= VA_SLOTS && n; i++)
      if (!s->used[i]) {
         *ids++ = i;
         s->views[i] = (struct video_view){{width, height, pitch, uv, size, tenbit}, w, h};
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
         struct gpu *owner = s->scaled[ids[i]] ? s->scale.hw : &s->gpu;
         REQ(owner || !s->frames[ids[i]].alloc.v);
         REQ(!release_frame(owner, &s->frames[ids[i]]));
      }
      s->sdr[ids[i]] = s->scaled[ids[i]] = false;
      s->used[ids[i]] = s->valid[ids[i]] = false;
   }
   return 0;
}
static Status drop_surfaces(V c, VASurfaceID *ids, int n) {
   SESSION;
   pthread_mutex_lock(&s->lock);
   Status rc = drop_locked(s, ids, n);
   pthread_mutex_unlock(&s->lock);
   return rc;
}
static Status create(V c, VAConfigID id, int w, int h, int flags, VASurfaceID *targets, int n,
                     VAContextID *ctx) {
   SESSION;
   if (id == SCALE_CONFIG) {
      const struct drm_state *drm = c->drm_state;
      REQ(!s->scale.hw && drm && drm->fd >= 0);
      s->scale.hw = gpup_scale_open(drm->fd);
      REQ(s->scale.hw);
      *ctx = SCALE_CTX;
      return 0;
   }
   if (id == ENCODE_CONFIG) {
      REQ(!s->enc.active && w >= 128 && w <= 3840 && !(w % 2) &&
          h >= 64 && h <= 2160 && !(h % 2));
      s->enc.active = true;
      s->enc.width = align_to(w, 16);
      s->enc.crop_right = (s->enc.width - w) / 2;
      s->enc.height = h;
      *ctx = ENCODE_CTX;
      return 0;
   }
   REQ(s->gpu.fd < 0 && w > 0 && h > 0 && align_to(w, 16) == s->width && align_to(h, 16) == s->height);
   REQ(id == AV1_CONFIG || (id >= AVC_CONFIG && id <= VP9_10_CONFIG && ten_bit_config(id) == s->tenbit));
   s->codec = id;
   s->frame_width = s->frame_height = 0;
   memset(&s->vp9, 0, sizeof s->vp9);
   s->pitch = align_to(w * (s->tenbit ? 2 : 1), 128);
   s->uv = align_to(h, 32);
   s->surface = align_to(s->pitch * (s->uv + align_to(s->height / 2, 32)), UNIT);
   // Only the pictures leave the process. Motion vectors stay private.
   s->stride = align_to(s->width / 16 * (s->height / 16) * 128, UNIT);
   const struct drm_state *drm = c->drm_state;
   unsigned extra = MAX_SURFACES * s->stride;
   switch (id) {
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
   REQ(drm && drm->fd >= 0 && !init_hw(&s->gpu, drm->fd, POOL + extra, 1));
   *ctx = 1;
   return 0;
}
static Status destroy_locked(V c, VAContextID id) {
   SESSION;
   if (id == SCALE_CTX) {
      REQ(s->scale.hw);
      struct gpup_3d_stats stats;
      gpup_3d_counters(s->scale.hw, &stats);
      fprintf(stderr, "native-VA scale frames=%lu imports=%lu hits=%lu evictions=%lu mode=%s\n",
              stats.completions, stats.imports, stats.reuse, stats.evictions,
              s->scale.pq ? "pq709" : s->scale.linear ? "linear" : "nearest");
      int rc = 0;
      for (unsigned i = 1; i <= VA_SLOTS; i++)
         if (s->scaled[i]) {
            rc |= unbind_frame(s->scale.hw, &s->frames[i]);
         }
      rc |= gpup_3d_close(s->scale.hw);
      memset(&s->scale, 0, sizeof s->scale);
      REQ(!rc);
      return 0;
   }
   if (id == ENCODE_CTX) {
      REQ(s->enc.active);
      int rc = s->enc.hw ? gpup_encode_close(s->enc.hw) : 0;
      fprintf(stderr, "native-VA AVC encoded=%u IDR=%u P=%u\n", s->enc.count, s->enc.keys,
              s->enc.count - s->enc.keys);
      memset(&s->enc, 0, sizeof s->enc);
      REQ(!rc);
      return 0;
   }
   REQ(id == 1);
   fprintf(stderr, "native-video completed=%lu I=%u P=%u B=%u slices=%u downloads=%u\n", s->gpu.done,
           s->submitted[2], s->submitted[0], s->submitted[1], s->slices, s->images);
   int rc = 0;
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
   Status rc = destroy_locked(c, id);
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
         s->b[i] = (struct buffer){payload, size, t};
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
   uint8_t *payload = s->b[id].data;
   s->b[id] = (struct buffer){0};
   pthread_mutex_unlock(&s->lock);
   free(payload);
   return 0;
}
static Status map(V c, VABufferID id, void **ptr) {
   SESSION;
   REQ(id && id < SLOTS + DOWNLOADS);
   *ptr = id < SLOTS ? s->b[id].data : s->dl[id - SLOTS].data;
   REQ(*ptr);
   return 0;
}
static Status map2(V c, VABufferID id, void **ptr, uint32_t flags) { return map(c, id, ptr); }
static Status begin(V c, VAContextID ctx, VASurfaceID id) {
   SESSION;
   if (ctx == SCALE_CTX) {
      REQ(s->scale.hw && id && id <= VA_SLOTS && s->used[id] &&
          (!s->frames[id].size || s->scaled[id]));
      s->scale.target = id;
      s->valid[id] = s->sdr[id] = false;
      s->scale.input = 0;
      return 0;
   }
   if (ctx == ENCODE_CTX) {
      REQ(s->enc.active && id && id <= VA_SLOTS && s->used[id] && s->valid[id] &&
          s->frames[id].size && !s->views[id].layout.tenbit &&
          s->views[id].layout.width == s->enc.width &&
          s->views[id].layout.height == align_to(s->enc.height, 16));
      s->enc.input = id;
      s->enc.have_picture = s->enc.have_slice = false;
      return 0;
   }
   REQ(ctx == 1 && id && id <= MAX_SURFACES && s->used[id] && !s->scaled[id] && s->gpu.mem && !s->gpu.failed);
   if (s->frames[id].size && !s->frames[id].alloc.v)
      REQ(!release_frame(&s->gpu, &s->frames[id]));
   if (!s->frames[id].size && acquire_frame(&s->gpu, &s->frames[id], s->surface, -1))
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   s->target = id;
   s->ready = false;
   s->valid[id] = false;
   s->par = s->iq = s->ns = s->nd = 0;
   return 0;
}
static Status render(V c, VAContextID id, VABufferID *ids, int n) {
   SESSION;
   if (id == SCALE_CTX)
      return scale_params(s, ids, n);
   if (id == ENCODE_CTX)
      return encode_params(s, ids, n);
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
         REQ(!s->iq && s->codec <= HEVC_CONFIG && len == (s->tenbit ? sizeof(VAIQMatrixBufferHEVC) : sizeof(VAIQMatrixBufferH264)));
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
static Status end(V c, VAContextID id) {
   SESSION;
   if (id == SCALE_CTX)
      return scale_end(s);
   if (id == ENCODE_CTX)
      return encode_end(c, s);
   REQ(id == 1 && s->ready && s->par && (s->codec != AVC_CONFIG || s->iq) && s->ns && s->ns == s->nd && s->target && !s->gpu.failed);
   s->ready = false;
   REQ(s->b[s->par].data && s->b[s->sl[0]].data);
   unsigned words, type;
   if (s->codec == AV1_CONFIG) {
      const VADecPictureParameterBufferAV1 *p = (void *)s->b[s->par].data;
      words = av1_decode(s, p, (void *)s->b[s->sl[0]].data);
      type = p->pic_info_fields.bits.frame_type & 1 ? 0 : 2;
   } else if (s->codec >= VP9_CONFIG) {
      const VADecPictureParameterBufferVP9 *p = (void *)s->b[s->par].data;
      words = vp9_decode(s, p, (void *)s->b[s->sl[0]].data);
      type = p->pic_fields.bits.frame_type && !p->pic_fields.bits.intra_only ? 0 : 2;
   } else if (s->codec == HEVC_CONFIG) {
      const VASliceParameterBufferHEVC *sl = (void *)s->b[s->sl[0]].data;
      words = hevc_decode(s, (void *)s->b[s->par].data, sl);
      type = sl->LongSliceFlags.fields.slice_type;
      if (type < 2)
         type = 1 - type; // Convert HEVC B,P,I to the common P,B,I counters.
   } else {
      REQ(s->b[s->iq].data);
      const VASliceParameterBufferH264 *sl = (void *)s->b[s->sl[0]].data;
      words = decode(s, (void *)s->b[s->par].data, (void *)s->b[s->iq].data, sl);
      type = sl->slice_type;
   }
   REQ(words && type < 3 && !run_hw(&s->gpu, words));
   if (s->codec == VP9_CONFIG || s->codec == VP9_10_CONFIG) {
      const VADecPictureParameterBufferVP9 *vp = (void *)s->b[s->par].data;
      vp9_finish(s, vp);
      s->frame_width = vp->frame_width;
      s->frame_height = vp->frame_height;
   } else if (s->codec == AV1_CONFIG) {
      const VADecPictureParameterBufferAV1 *av = (void *)s->b[s->par].data;
      s->frame_width = av->frame_width_minus1 + 1u;
      s->frame_height = av->frame_height_minus1 + 1u;
   }
   s->submitted[type]++;
   s->slices += s->ns;
   s->valid[s->target] = true;
   s->target = 0;
   return 0;
}
static Status sync_surface(V c, VASurfaceID id) {
   SESSION;
   REQ(id && id <= VA_SLOTS && s->valid[id]);
   return 0;
}
static Status sync2(V c, VASurfaceID id, uint64_t timeout) { return sync_surface(c, id); }
static Status formats(V c, VAImageFormat *f, int *n) {
   *n = 2;
   f[0] = nv;
   f[1] = ten;
   return 0;
}
static Status image(V c, VAImageFormat *f, int w, int h, VAImage *img) {
   SESSION;
   bool p010 = f->fourcc == VA_FOURCC_P010;
   REQ((p010 || f->fourcc == VA_FOURCC_NV12) && w > 0 && h > 0 && !(w % 2) && !(h % 2) &&
       w <= 3840 && h <= 2160);
   unsigned row = w * (p010 ? 2 : 1);
   *img = (VAImage){.format = p010 ? ten : nv,
                    .width = w,
                    .height = h,
                    .num_planes = 2,
                    .pitches = {row, row},
                    .offsets = {0, row * h},
                    .data_size = row * h * 3 / 2};
   // The download thread and decoder own disjoint buffer IDs.
   uint8_t *payload = malloc(img->data_size);
   if (!payload)
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   pthread_mutex_lock(&s->lock);
   for (unsigned i = 0; i < DOWNLOADS; i++)
      if (!s->dl[i].data) {
         img->image_id = img->buf = SLOTS + i;
         s->dl[i].img = *img;
         s->dl[i].data = payload;
         pthread_mutex_unlock(&s->lock);
         return 0;
      }
   pthread_mutex_unlock(&s->lock);
   free(payload);
   return VA_STATUS_ERROR_ALLOCATION_FAILED;
}
static Status drop_image(V c, VAImageID id) {
   SESSION;
   REQ(id >= SLOTS && id < SLOTS + DOWNLOADS);
   pthread_mutex_lock(&s->lock);
   uint8_t *ptr = s->dl[id - SLOTS].data;
   s->dl[id - SLOTS].data = NULL;
   pthread_mutex_unlock(&s->lock);
   free(ptr);
   return 0;
}
static Status download(V c, VASurfaceID id, int x, int y, unsigned w, unsigned h, VAImageID image) {
   SESSION;
   REQ(!sync_surface(c, id) && !x && !y && image >= SLOTS && image < SLOTS + DOWNLOADS &&
       w == s->dl[image - SLOTS].img.width && h == s->dl[image - SLOTS].img.height &&
       s->dl[image - SLOTS].data);
   const struct video_layout *layout = &s->views[id].layout;
   REQ(w <= layout->width && h <= layout->height &&
       (s->dl[image - SLOTS].img.format.fourcc == VA_FOURCC_P010) == layout->tenbit);
   // Tile4 to linear NV12/P010 for explicitly requested CPU downloads.
   w = s->dl[image - SLOTS].img.pitches[0];
   int fd = s->frames[id].prime;
   uint8_t *dst = s->dl[image - SLOTS].data;
   uint8_t *src = mmap(NULL, layout->size, PROT_READ, MAP_SHARED, fd, 0);
   if (src == MAP_FAILED)
      return VA_STATUS_ERROR_OPERATION_FAILED;
   struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
   if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync)) {
      munmap(src, layout->size);
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   for (unsigned j = 0; j < h + h / 2; j++) {
      unsigned row = j < h ? j : j - h + layout->uv / layout->pitch;
      unsigned start =
          (row / 32) * layout->pitch * 32 + (row % 32 / 8) * 1024 + (row % 8 / 4) * 256 + (row % 4) * 16;
      for (unsigned i = 0; i < w; i += 16) {
         unsigned off = start + i / 128 * 4096 + i % 128 / 64 * 512 + (i % 64 / 16) * 64;
         memcpy(dst + j * w + i, src + off, w - i < 16 ? w - i : 16);
      }
   }
   sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
   int rc = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
   munmap(src, layout->size);
   if (rc)
      return VA_STATUS_ERROR_OPERATION_FAILED;
   s->images++;
   return 0;
}
// Synchronous producer. The caller must keep the VA frame alive and
// finish reading before returning it to the decoder for reuse.
static Status export_frame(V c, VASurfaceID id, uint32_t type, uint32_t flags, void *desc) {
   SESSION;
   if (type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2)
      return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
   REQ(desc && !sync_surface(c, id) && (flags & VA_EXPORT_SURFACE_READ_ONLY) &&
       !(flags & ~(VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS |
                   VA_EXPORT_SURFACE_SEPARATE_LAYERS)) &&
       !((flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) && (flags & VA_EXPORT_SURFACE_COMPOSED_LAYERS)));
   const struct video_layout *layout = &s->views[id].layout;
   int fd = fcntl(s->frames[id].prime, F_DUPFD_CLOEXEC, 0);
   if (fd < 0)
      return VA_STATUS_ERROR_OPERATION_FAILED;
   VADRMPRIMESurfaceDescriptor *d = desc;
   *d = (VADRMPRIMESurfaceDescriptor){
       .fourcc = layout->tenbit ? VA_FOURCC_P010 : VA_FOURCC_NV12, .width = layout->width, .height = layout->height,
       .num_objects = 1, .objects = {{.fd = fd, .size = layout->size,
                                      .drm_format_modifier = I915_FORMAT_MOD_4_TILED}},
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
static Status terminate(V c) {
   SESSION;
   if (s->enc.active)
      destroy(c, ENCODE_CTX);
   if (s->scale.hw)
      destroy(c, SCALE_CTX);
   if (s->gpu.fd >= 0)
      destroy(c, 1);
   for (unsigned i = 1; i <= VA_SLOTS; i++)
      release_frame(NULL, &s->frames[i]);
   for (unsigned i = 0; i < SLOTS; i++)
      free(s->b[i].data);
   for (unsigned i = 0; i < DOWNLOADS; i++)
      free(s->dl[i].data);
   pthread_mutex_destroy(&s->lock);
   free(s);
   c->pDriverData = NULL;
   return 0;
}
VAStatus __vaDriverInit_1_22(V c) {
   if (!c->drm_state || (c->display_type != VA_DISPLAY_DRM && c->display_type != VA_DISPLAY_DRM_RENDERNODES))
      return VA_STATUS_ERROR_OPERATION_FAILED;
   struct session *s = calloc(1, sizeof *s);
   if (!s)
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   if (pthread_mutex_init(&s->lock, NULL)) {
      free(s);
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   }
   atomic_init(&s->images, 0);
   s->gpu.fd = -1;
   c->pDriverData = s;
   c->version_major = 1;
   c->version_minor = 22;
   c->max_profiles = PROFILES;
   c->max_entrypoints = 2;
   c->max_attributes = 8;
   c->max_image_formats = 2;
   c->max_subpic_formats = c->max_display_attributes = 1;
   c->str_vendor = "Intel 7D67 H.264, HEVC Main10, VP9 and AV1 via GPU-P DRM (experimental)";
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
   t->vaDestroyConfig = no_op;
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
   t->vaQueryImageFormats = formats;
   t->vaCreateImage = image;
   t->vaDestroyImage = drop_image;
   t->vaGetImage = download;
   t->vaExportSurfaceHandle = export_frame;
   return 0;
}
