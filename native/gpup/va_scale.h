// SPDX-License-Identifier: MIT
// Only progressive full-frame scaling. Never silently treat PQ as SDR.
#pragma once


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

// Choose the subtitle transfer function from the video layer. The second
// layer is a premultiplied BGRA canvas and may carry no colour metadata.
static enum caption_space caption_space_for(const VAProcPipelineParameterBuffer *p) {
   const VAProcColorProperties *c = &p->input_color_properties;
   if (c->color_range == VA_SOURCE_RANGE_FULL)
      return CAPTION_UNSUPPORTED;
   if (p->surface_color_standard == VAProcColorStandardExplicit &&
       c->colour_primaries == 9 && c->matrix_coefficients == 9 &&
       c->transfer_characteristics == 16 && c->color_range == VA_SOURCE_RANGE_REDUCED)
      return CAPTION_HDR10;
   if (c->transfer_characteristics == 16 || c->transfer_characteristics == 18)
      return CAPTION_UNSUPPORTED;
   if (p->surface_color_standard == VAProcColorStandardNone ||
       p->surface_color_standard == VAProcColorStandardBT709)
      return CAPTION_BT709;
   if (p->surface_color_standard == VAProcColorStandardExplicit &&
       c->colour_primaries == 1 && c->matrix_coefficients == 1 && c->transfer_characteristics == 1)
      return CAPTION_BT709;
   return CAPTION_UNSUPPORTED;
}

static Status scale_params(struct session *s, unsigned ctx, VABufferID *ids, int count) {
   struct scale_ctx *v = &s->vpp[ctx - SCALE_CTX];
   REQ(v->hw && v->target && count == 1);
   unsigned k = ids[0];
   REQ(k && k < SLOTS && s->b[k].data && s->b[k].type == VAProcPipelineParameterBufferType &&
       s->b[k].bytes == sizeof(VAProcPipelineParameterBuffer));
   const VAProcPipelineParameterBuffer *p = (void *)s->b[k].data;
   REQ(p->surface && p->surface <= VA_SLOTS && p->surface != v->target && s->valid[p->surface]);
   bool tonemap=p->num_filters!=0;
   if (tonemap && (v->input || !hdr10_filter(s,p->filters,p->num_filters)))
      return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   REQ(!p->num_forward_references && !p->num_backward_references &&
       !p->rotation_state && !p->mirror_state && !p->num_additional_outputs &&
       !(p->pipeline_flags & ~VA_PROC_PIPELINE_FAST) &&
       (p->filter_flags == VA_FILTER_SCALING_DEFAULT || p->filter_flags == VA_FILTER_SCALING_FAST ||
        p->filter_flags == VA_FILTER_SCALING_HQ) && !p->output_hdr_metadata);
   if (v->input) {
      const VABlendState *b = p->blend_state;
      const VARectangle *r = p->output_region;
      struct caption a = s->captions[p->surface];
      a.space = v->overlay.space;
      REQ(!v->layer && a.pixels && a.space != CAPTION_UNSUPPORTED &&
          v->src.layout.tenbit == v->dst.layout.tenbit &&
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
   REQ(!p->blend_state && s->frames[p->surface].size && s->scaled[p->surface] != ctx);
   v->src = s->views[p->surface];
   v->dst = s->views[v->target];
   REQ(full_view(&v->src, p->surface_region) && full_view(&v->dst, p->output_region));
   const VAProcColorProperties *in = &p->input_color_properties, *out = &p->output_color_properties;
   bool ten = v->dst.layout.tenbit;
   if (ten && !v->src.layout.tenbit)
      return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
   // Require explicit ISO colour codes. A generic BT.2020 label alone
   // cannot distinguish SDR, HLG and PQ content.
   bool pq = p->surface_color_standard == VAProcColorStandardExplicit &&
             p->output_color_standard == VAProcColorStandardExplicit &&
             v->src.layout.tenbit && !ten && in->colour_primaries == 9 &&
             in->transfer_characteristics == 16 && in->matrix_coefficients == 9 &&
             out->colour_primaries == 1 && out->transfer_characteristics == 1 &&
             out->matrix_coefficients == 1 && in->color_range == VA_SOURCE_RANGE_REDUCED &&
             out->color_range == VA_SOURCE_RANGE_REDUCED && p->filter_flags != VA_FILTER_SCALING_FAST;
   if (tonemap && !pq) return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   if (!pq) {
      REQ(p->surface_color_standard == p->output_color_standard &&
          in->color_range == out->color_range && in->matrix_coefficients == out->matrix_coefficients &&
          in->colour_primaries == out->colour_primaries &&
          in->transfer_characteristics == out->transfer_characteristics);
      if (!ten && (in->transfer_characteristics == 16 || in->transfer_characteristics == 18 ||
                    p->surface_color_standard == VAProcColorStandardBT2020))
         return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   }
   v->overlay.space = ten ? caption_space_for(p) : CAPTION_BT709;
   v->pq = pq;
   v->linear = !(p->filter_flags & VA_FILTER_SCALING_FAST);
   v->input = p->surface;
   return 0;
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
   struct gpup_frame *out = &s->frames[dst];
   if (bind_picture(v->hw,out,v->dst.layout.size,-1))
      return VA_STATUS_ERROR_ALLOCATION_FAILED;
   s->scaled[dst]=ctx;
   REQ(s->scaled[dst] == ctx && out->size == v->dst.layout.size);
   REQ(!gpup_scale_planes(v->hw, s->frames[src].prime, &v->src, out->addr,
                          &v->dst, v->linear, v->pq, &v->overlay));
   v->blends += !!v->overlay.pixels;
   s->views[dst] = v->dst;
   s->sdr[dst] = v->pq || s->sdr[src];
   s->valid[dst] = true;
   return VA_STATUS_SUCCESS;
}
