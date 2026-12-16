// SPDX-License-Identifier: MIT
// Only progressive full-frame scaling. Never silently treat PQ as SDR.
#pragma once
enum { SCALE_CTX = 3 };

static Status scale_filters(V c, VAContextID ctx, VAProcFilterType *list, unsigned *count) {
   *count = 0;
   return VA_STATUS_SUCCESS;
}

static Status filter_caps(V c, VAContextID ctx, VAProcFilterType type, void *caps, unsigned *count) {
   *count = 0;
   return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
}

static Status pipeline_caps(V c, VAContextID ctx, VABufferID *ids, unsigned count, VAProcPipelineCaps *caps) {
   static uint32_t formats[] = {VA_FOURCC_NV12, VA_FOURCC_P010};
   static VAProcColorStandardType colors[] = {VAProcColorStandardNone, VAProcColorStandardBT601,
                                             VAProcColorStandardBT709, VAProcColorStandardBT2020,
                                             VAProcColorStandardExplicit};
   if (count)
      return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   *caps = (VAProcPipelineCaps){
      .pipeline_flags = VA_PROC_PIPELINE_FAST, .filter_flags = VA_FILTER_SCALING_FAST | VA_FILTER_SCALING_HQ,
      .input_color_standards = colors, .num_input_color_standards = sizeof colors / sizeof colors[0],
      .output_color_standards = colors, .num_output_color_standards = sizeof colors / sizeof colors[0],
      .input_pixel_format = formats, .num_input_pixel_formats = 2,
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

static Status scale_params(struct session *s, VABufferID *ids, int count) {
   REQ(s->scale.hw && s->scale.target && !s->scale.input && count == 1);
   unsigned k = ids[0];
   REQ(k && k < SLOTS && s->b[k].data && s->b[k].type == VAProcPipelineParameterBufferType &&
       s->b[k].bytes == sizeof(VAProcPipelineParameterBuffer));
   const VAProcPipelineParameterBuffer *p = (void *)s->b[k].data;
   REQ(p->surface && p->surface <= MAX_SURFACES && p->surface != s->scale.target &&
       s->valid[p->surface] && !s->scaled[p->surface] && s->frames[p->surface].size);
   REQ(!p->num_filters && !p->num_forward_references && !p->num_backward_references &&
       !p->rotation_state && !p->mirror_state && !p->blend_state && !p->num_additional_outputs &&
       !(p->pipeline_flags & ~VA_PROC_PIPELINE_FAST) &&
       (p->filter_flags == VA_FILTER_SCALING_DEFAULT || p->filter_flags == VA_FILTER_SCALING_FAST ||
        p->filter_flags == VA_FILTER_SCALING_HQ) && !p->output_hdr_metadata);
   s->scale.src = s->views[p->surface];
   s->scale.dst = s->views[s->scale.target];
   REQ(full_view(&s->scale.src, p->surface_region) && full_view(&s->scale.dst, p->output_region));
   const VAProcColorProperties *in = &p->input_color_properties, *out = &p->output_color_properties;
   bool ten = s->scale.dst.layout.tenbit;
   if (ten && p->filter_flags == VA_FILTER_SCALING_HQ)
      return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   if (ten && !s->scale.src.layout.tenbit)
      return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
   // Require explicit ISO colour codes. A generic BT.2020 label alone
   // cannot distinguish SDR, HLG and PQ content.
   bool pq = p->surface_color_standard == VAProcColorStandardExplicit &&
             p->output_color_standard == VAProcColorStandardExplicit &&
             s->scale.src.layout.tenbit && !ten && in->colour_primaries == 9 &&
             in->transfer_characteristics == 16 && in->matrix_coefficients == 9 &&
             out->colour_primaries == 1 && out->transfer_characteristics == 1 &&
             out->matrix_coefficients == 1 && in->color_range == VA_SOURCE_RANGE_REDUCED &&
             out->color_range == VA_SOURCE_RANGE_REDUCED && p->filter_flags != VA_FILTER_SCALING_FAST;
   if (!pq) {
      REQ(p->surface_color_standard == p->output_color_standard &&
          in->color_range == out->color_range && in->matrix_coefficients == out->matrix_coefficients &&
          in->colour_primaries == out->colour_primaries &&
          in->transfer_characteristics == out->transfer_characteristics);
      if (!ten && (in->transfer_characteristics == 16 || in->transfer_characteristics == 18 ||
                    p->surface_color_standard == VAProcColorStandardBT2020))
         return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   }
   s->scale.pq = pq;
   s->scale.linear = !ten && !(p->filter_flags & VA_FILTER_SCALING_FAST);
   s->scale.input = p->surface;
   return 0;
}

static Status scale_end(struct session *s) {
   unsigned src = s->scale.input, dst = s->scale.target;
   REQ(s->scale.hw && src && dst && s->used[dst] && s->valid[src]);
   s->scale.input = s->scale.target = 0;
   struct gpup_frame *out = &s->frames[dst];
   if (out->size && !out->alloc.v)
      REQ(!release_frame(s->scale.hw, out));
   if (!out->size) {
      if (acquire_frame(s->scale.hw, out, s->scale.dst.layout.size, -1))
         return VA_STATUS_ERROR_ALLOCATION_FAILED;
      s->scaled[dst] = true;
   }
   REQ(s->scaled[dst] && out->size == s->scale.dst.layout.size);
   REQ(!gpup_scale_planes(s->scale.hw, s->frames[src].prime, &s->scale.src, out->addr,
                          &s->scale.dst, s->scale.linear, s->scale.pq));
   s->views[dst] = s->scale.dst;
   s->sdr[dst] = s->scale.pq;
   s->valid[dst] = true;
   return VA_STATUS_SUCCESS;
}
