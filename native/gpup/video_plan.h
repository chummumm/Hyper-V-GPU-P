// SPDX-License-Identifier: MIT
// Normalize VA colour metadata and geometry once per picture, independently
// of the decoder, encoder and application. Distinguish BT.2100 PQ and HLG by
// explicit transfer characteristics, never by resolution or bit depth.
#pragma once

static enum caption_color video_space(VAProcColorStandardType standard, const VAProcColorProperties *c) {
   if (c->color_range == VA_SOURCE_RANGE_FULL) return SUB_NONE;
   if (standard == VAProcColorStandardExplicit && c->colour_primaries == 9 &&
       c->matrix_coefficients == 9 && c->color_range == VA_SOURCE_RANGE_REDUCED) {
      if (c->transfer_characteristics == 16) return SUB_PQ;
      if (c->transfer_characteristics == 18) return SUB_HLG;
   }
   if (c->transfer_characteristics == 16 || c->transfer_characteristics == 18)
      return SUB_NONE;
   if (c->colour_primaries == 9 || c->matrix_coefficients == 9) return SUB_NONE;
   if (standard == VAProcColorStandardBT601) return SUB_601;
   if (standard == VAProcColorStandardBT709) return SUB_709;
   if (standard != VAProcColorStandardExplicit && standard != VAProcColorStandardNone)
      return SUB_NONE;
   if (c->matrix_coefficients == 5 || c->matrix_coefficients == 6) return SUB_601;
   // Preserve the default used by untagged FFmpeg backgrounds. 2 means
   // unspecified in the H.273 metadata carried by VA.
   if (c->matrix_coefficients == 1 ||
       ((c->matrix_coefficients == 0 || c->matrix_coefficients == 2) &&
        c->colour_primaries <= 2 && c->transfer_characteristics <= 2))
      return SUB_709;
   return SUB_NONE;
}

static Status plan_video(struct video_plan *plan, const VAProcPipelineParameterBuffer *p,
                         const struct video_view *src, const struct video_view *dst) {
   const VAProcColorProperties *in = &p->input_color_properties, *out = &p->output_color_properties;
   const VAProcColorStandardType a = p->surface_color_standard, b = p->output_color_standard;
   enum caption_color from = video_space(a, in), to = video_space(b, out);
   const VARectangle *r = p->surface_region;
   if (p->rotation_state > VA_ROTATION_270 || p->mirror_state > VA_MIRROR_VERTICAL)
      return VA_STATUS_ERROR_INVALID_PARAMETER;
   if (r && (r->x < 0 || r->y < 0 || !r->width || !r->height ||
             ((r->x | r->y | r->width | r->height) & 1) ||
             (unsigned)r->x + r->width > src->width || (unsigned)r->y + r->height > src->height))
      return VA_STATUS_ERROR_INVALID_PARAMETER;
   *plan = (struct video_plan){
      .width = r ? r->width : src->width, .height = r ? r->height : src->height,
      .x = r ? r->x : 0, .y = r ? r->y : 0,
      .rotation = p->rotation_state, .mirror = p->mirror_state,
      .linear = p->filter_flags != VA_FILTER_SCALING_FAST, .caption = to,
   };

   bool identical = a == b && in->color_range == out->color_range &&
      in->colour_primaries == out->colour_primaries &&
      in->transfer_characteristics == out->transfer_characteristics &&
      in->matrix_coefficients == out->matrix_coefficients;
   // The VA HDR10 filter carries mastering metadata for PQ only. HLG
   // conversion is requested using the explicit output colour properties.
   if ((from == SUB_PQ || (from == SUB_HLG && !p->num_filters)) &&
       to == SUB_709 && src->layout.tenbit &&
       b == VAProcColorStandardExplicit && out->colour_primaries == 1 && out->matrix_coefficients == 1 &&
       out->transfer_characteristics == 1 && out->color_range == VA_SOURCE_RANGE_REDUCED) {
      plan->color = from == SUB_HLG ? VIDEO_HLG709 : VIDEO_PQ709;
      return VA_STATUS_SUCCESS;
   }
   if (p->num_filters) return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
   if (identical) {
      // An unspecified BT.2020 transfer function or HLG can be passed
      // through in P010, but must not be reinterpreted as an SDR picture.
      if ((in->transfer_characteristics == 16 || in->transfer_characteristics == 18 ||
           a == VAProcColorStandardBT2020 || in->colour_primaries == 9) &&
          (!src->layout.tenbit || !dst->layout.tenbit))
         return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
      return VA_STATUS_SUCCESS;
   }
   // Matrix-only conversion preserves transfer function and primaries.
   if (a == VAProcColorStandardExplicit && b == a &&
       in->matrix_coefficients && in->matrix_coefficients != 2 &&
       out->matrix_coefficients && out->matrix_coefficients != 2 &&
       in->color_range == VA_SOURCE_RANGE_REDUCED && out->color_range == in->color_range &&
       in->colour_primaries == out->colour_primaries &&
       in->transfer_characteristics == out->transfer_characteristics &&
       ((from == SUB_601 && to == SUB_709) || (from == SUB_709 && to == SUB_601))) {
      plan->color = from == SUB_601 ? VIDEO_601_709 : VIDEO_709_601;
      return VA_STATUS_SUCCESS;
   }
   return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
}
