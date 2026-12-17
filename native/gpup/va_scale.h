// SPDX-License-Identifier: MIT
// Progressive VA processing. The background establishes the output colour space.
#pragma once
#include "video_plan.h"


static Status scale_filters(V c, VAContextID ctx, VAProcFilterType *list, unsigned *count) {
   REQ(count);
   unsigned capacity=*count;
   *count=1;
   if (!capacity || !list) return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
   list[0]=VAProcFilterHighDynamicRangeToneMapping;
   return VA_STATUS_SUCCESS;
}

static Status filter_caps(V c, VAContextID ctx, VAProcFilterType type, void *caps, unsigned *count) {
   REQ(count);
   if (type!=VAProcFilterHighDynamicRangeToneMapping) {
      *count=0;
      return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   }
   unsigned capacity=*count;
   *count=1;
   if (!capacity || !caps) return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
   *(VAProcFilterCapHighDynamicRange *)caps=(VAProcFilterCapHighDynamicRange){
      .metadata_type=VAProcHighDynamicRangeMetadataHDR10, .caps_flag=VA_TONE_MAPPING_HDR_TO_SDR};
   return VA_STATUS_SUCCESS;
}

// Only static HDR10 to SDR. The fixed PQ curve does not retain or dereference
// the client's mastering metadata pointer. Reject dynamic and HDR pass filters.
static bool hdr10_filter(const struct session *s, const VABufferID *ids, unsigned count) {
   if (count!=1 || !ids || !*ids || *ids>=SLOTS) return false;
   const struct buffer *b=&s->b[*ids];
   if (!b->data || b->type!=VAProcFilterParameterBufferType ||
       b->bytes!=sizeof(VAProcFilterParameterBufferHDRToneMapping)) return false;
   const VAProcFilterParameterBufferHDRToneMapping *hdr=(const void *)b->data;
   return hdr->type==VAProcFilterHighDynamicRangeToneMapping &&
          hdr->data.metadata_type==VAProcHighDynamicRangeMetadataHDR10 &&
          hdr->data.metadata_size==sizeof(VAHdrMetaDataHDR10) && hdr->data.metadata;
}

static Status pipeline_caps(V c, VAContextID ctx, VABufferID *ids, unsigned count, VAProcPipelineCaps *caps) {
   static uint32_t formats[] = {VA_FOURCC_NV12, VA_FOURCC_P010, VA_FOURCC_BGRA};
   static VAProcColorStandardType colors[] = {VAProcColorStandardNone, VAProcColorStandardBT601,
                                             VAProcColorStandardBT709, VAProcColorStandardBT2020,
                                             VAProcColorStandardExplicit};
   SESSION;
   if (count && !hdr10_filter(s,ids,count)) return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   *caps = (VAProcPipelineCaps){
      .pipeline_flags = VA_PROC_PIPELINE_FAST, .filter_flags = VA_FILTER_SCALING_FAST | VA_FILTER_SCALING_HQ,
      .input_color_standards = colors, .num_input_color_standards = sizeof colors / sizeof colors[0],
      .output_color_standards = colors, .num_output_color_standards = sizeof colors / sizeof colors[0],
      .rotation_flags = (1u << VA_ROTATION_NONE) | (1u << VA_ROTATION_90) |
                        (1u << VA_ROTATION_180) | (1u << VA_ROTATION_270),
      .mirror_flags = (1u << VA_MIRROR_HORIZONTAL) | (1u << VA_MIRROR_VERTICAL),
      .blend_flags = VA_BLEND_GLOBAL_ALPHA | VA_BLEND_PREMULTIPLIED_ALPHA,
      .input_pixel_format = formats, .num_input_pixel_formats = 3,
      .output_pixel_format = formats, .num_output_pixel_formats = 2,
      .min_input_width = 2, .min_input_height = 2, .max_input_width = 3840, .max_input_height = 2160,
      .min_output_width = 2, .min_output_height = 2, .max_output_width = 3840, .max_output_height = 2160,
   };
   return VA_STATUS_SUCCESS;
}

static bool full_view(struct video_view *v, const VARectangle *r) {
   if (!r) return true;
   if (r->x || r->y || !r->width || !r->height || (r->width | r->height) & 1 ||
       r->width > v->layout.width || r->height > v->layout.height)
      return false;
   v->width = r->width;
   v->height = r->height;
   return true;
}

static Status scale_layer(struct session *s, unsigned ctx, VABufferID k) {
   struct scale_ctx *v = &s->vpp[ctx - SCALE_CTX];
   REQ(v->hw && v->target);
   REQ(k && k < SLOTS && s->b[k].data && s->b[k].type == VAProcPipelineParameterBufferType &&
       s->b[k].bytes == sizeof(VAProcPipelineParameterBuffer));
   const VAProcPipelineParameterBuffer *p = (void *)s->b[k].data;
   REQ(p->surface && p->surface <= VA_SLOTS && p->surface != v->target && s->valid[p->surface]);
   bool tonemap=p->num_filters!=0;
   if (tonemap && (v->input || !hdr10_filter(s,p->filters,p->num_filters)))
      return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   REQ(!p->num_forward_references && !p->num_backward_references &&
       !p->num_additional_outputs &&
       !(p->pipeline_flags & ~VA_PROC_PIPELINE_FAST) &&
       (p->filter_flags == VA_FILTER_SCALING_DEFAULT || p->filter_flags == VA_FILTER_SCALING_FAST ||
        p->filter_flags == VA_FILTER_SCALING_HQ) && !p->output_hdr_metadata);
   if (v->input) {
      const VABlendState *b = p->blend_state;
      const VARectangle *r = p->output_region;
      struct caption a = s->captions[p->surface];
      if (v->plan.caption == SUB_NONE) return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
      REQ(!v->layer && a.pixels && !p->rotation_state && !p->mirror_state &&
          !p->surface_region && r && !r->x && !r->y &&
          r->width == v->dst.width && r->height == v->dst.height &&
          b && !(b->flags & ~(VA_BLEND_GLOBAL_ALPHA | VA_BLEND_PREMULTIPLIED_ALPHA)));
      a.alpha = b->flags & VA_BLEND_GLOBAL_ALPHA ? b->global_alpha : 1.0f;
      REQ(a.alpha >= 0.0f && a.alpha <= 1.0f);
      a.premultiplied = b->flags & VA_BLEND_PREMULTIPLIED_ALPHA;
      // Revalidate the surface at EndPicture before borrowing its pixels.
      v->layer = p->surface;
      a.pixels = NULL;
      v->overlay = a;
      return 0;
   }
   REQ(!p->blend_state && s->frames[p->surface].size);
   v->src = s->views[p->surface];
   v->dst = s->views[v->target];
   REQ(full_view(&v->dst, p->output_region));
   Status rc = plan_video(&v->plan, p, &v->src, &v->dst);
   if (rc) return rc;
   v->input = p->surface;
   return 0;
}

static Status scale_params(struct session *s, unsigned ctx, VABufferID *ids, int count) {
   REQ(ids && count > 0 && count <= 2);
   for (int i = 0; i < count; i++) {
      Status rc = scale_layer(s, ctx, ids[i]);
      if (rc) {
         // Never publish a partial picture when the second layer fails.
         s->vpp[ctx - SCALE_CTX].target = 0;
         return rc;
      }
   }
   return VA_STATUS_SUCCESS;
}

static Status scale_end(struct session *s, unsigned ctx) {
   struct scale_ctx *v = &s->vpp[ctx - SCALE_CTX];
   unsigned src = v->input, dst = v->target;
   REQ(v->hw && src && dst && s->used[dst] && s->valid[src]);
   if (v->layer) {
      const struct caption *a = &s->captions[v->layer];
      REQ(a->pixels && a->serial == v->overlay.serial);
      v->overlay.pixels = a->pixels;
   }
   v->input = v->target = 0;
   bool internal=private_picture(s,src) && private_picture(s,dst);
   bool dual=internal && !s->single_vpp && local_picture(v->hw,&s->frames[src]);
   if (v->count) {
      const struct scale_job *prev=&v->jobs[v->head];
      // One read-only atlas is shared. Never modify it while the previous
      // batch is sampling it, even if the VA surface handle is unchanged.
      bool replace=prev->caption_serial && v->layer &&
                   (prev->caption_serial!=v->overlay.serial || prev->alpha!=v->overlay.alpha ||
                    prev->premultiplied!=v->overlay.premultiplied);
      if (!dual || replace) {
         Status rc=retire_scale(s,v,v->count,VA_TIMEOUT_INFINITE);
         if (rc) return rc;
      }
   }
   REQ(v->count<2);
   struct gpup_frame *out = &s->frames[dst];
   if (bind_picture(v->hw,out,v->dst.layout.size,-1))
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   s->scaled[dst]=ctx;
   REQ(s->scaled[dst] == ctx && out->size == v->dst.layout.size);
   struct scale_job job={.src=src,.dst=dst,.caption_serial=v->layer ? v->overlay.serial : 0,
                         .alpha=v->overlay.alpha,.premultiplied=v->overlay.premultiplied};
   Status rc=order_input(s,src,internal ? v->hw : NULL,&job.linked);
   if (rc) return rc;
   if (s->video->scale(v->hw, &s->frames[src], s->scaled[src] == ctx,
                       &v->src, out->addr, &v->dst, &v->plan, &v->overlay)) {
      if (v->hw->failed) retire_scale(s,v,v->count,VA_TIMEOUT_INFINITE);
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   v->jobs[(v->head+v->count)&1]=job;
   v->count++;
   if (v->count>s->vpp_peak) s->vpp_peak=v->count;
   if (s->serial_video || !internal) {
      rc=retire_scale(s,v,v->count,VA_TIMEOUT_INFINITE);
      if (rc) return rc;
   } else {
      record_submission(s,1);
   }
   v->blends += !!v->overlay.pixels;
   s->views[dst] = v->dst;
   s->sdr[dst] = v->plan.color == VIDEO_PQ709 || v->plan.color == VIDEO_HLG709 ||
                 (v->plan.color == VIDEO_KEEP && s->sdr[src]);
   s->valid[dst] = true;
   return VA_STATUS_SUCCESS;
}
