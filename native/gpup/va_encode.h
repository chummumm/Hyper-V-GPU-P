// SPDX-License-Identifier: MIT
// A decode session and an AVC encode session can share one VA display.
// Keep the fixed single-reference reconstruction pair inside VDEnc.
#pragma once
enum { ENCODE_CTX = 2 };

static Status sync_coded(V c, VABufferID id, uint64_t timeout) {
   SESSION;
   // FFmpeg probes the entry point with VA_INVALID_ID before opening a stream.
   if (!id || id >= SLOTS || s->b[id].type != VAEncCodedBufferType || !s->b[id].data)
      return VA_STATUS_ERROR_INVALID_BUFFER;
   const VACodedBufferSegment *segment = (void *)s->b[id].data;
   return segment->size && segment->buf ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_TIMEDOUT;
}

static Status encode_params(struct session *s, const VABufferID *ids, int n) {
   REQ(s->enc.active && s->enc.input && n > 0);
   for (int i = 0; i < n; i++) {
      unsigned k = ids[i];
      REQ(k && k < SLOTS && s->b[k].data);
      const struct buffer *b = &s->b[k];
      switch (b->type) {
      case VAEncSequenceParameterBufferType: {
         const VAEncSequenceParameterBufferH264 *seq = (void *)b->data;
         REQ(b->bytes == sizeof *seq && seq->picture_width_in_mbs * 16u == s->enc.width &&
             seq->picture_height_in_mbs * 16u == align_to(s->enc.height, 16) && !seq->bit_depth_luma_minus8 &&
             !seq->bit_depth_chroma_minus8 && seq->seq_fields.bits.frame_mbs_only_flag &&
             seq->seq_fields.bits.chroma_format_idc == 1 && seq->ip_period <= 1);
         if (seq->frame_cropping_flag) {
            REQ(!seq->frame_crop_top_offset && !seq->frame_crop_left_offset &&
                seq->frame_crop_right_offset < 8 && seq->frame_crop_bottom_offset < 8);
            s->enc.crop_right = seq->frame_crop_right_offset;
            s->enc.height = align_to(s->enc.height, 16) - seq->frame_crop_bottom_offset * 2;
         }
         break;
      }
      case VAEncPictureParameterBufferType:
         REQ(!s->enc.have_picture && b->bytes == sizeof s->enc.picture);
         memcpy(&s->enc.picture, b->data, b->bytes);
         s->enc.have_picture = true;
         break;
      case VAEncSliceParameterBufferType:
         REQ(!s->enc.have_slice && b->bytes == sizeof s->enc.slice);
         memcpy(&s->enc.slice, b->data, b->bytes);
         s->enc.have_slice = true;
         break;
      case VAEncMiscParameterBufferType: {
         REQ(rate_misc(&s->enc.rate, b));
         break;
      }
      default: return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
      }
   }
   return 0;
}

static Status encode_end(V c, struct session *s) {
   REQ(s->enc.active && s->enc.input && s->enc.have_picture && s->enc.have_slice);
   const VAEncPictureParameterBufferH264 *p = &s->enc.picture;
   const VAEncSliceParameterBufferH264 *sl = &s->enc.slice;
   bool key = p->pic_fields.bits.idr_pic_flag;
   unsigned qp = s->enc.rate.active ?
      rate_target_qp(&s->enc.rate, s->enc.width, s->enc.height) :
      (unsigned)((int)p->pic_init_qp + sl->slice_qp_delta);
   REQ(qp >= 10 && qp <= 51 && !sl->macroblock_address &&
       sl->num_macroblocks == s->enc.width / 16 * (align_to(s->enc.height, 16) / 16) && sl->slice_type == (key ? 2 : 0));
   REQ(p->pic_fields.bits.entropy_coding_mode_flag && !p->pic_fields.bits.weighted_pred_flag &&
       !p->pic_fields.bits.pic_scaling_matrix_present_flag && !sl->disable_deblocking_filter_idc);
   REQ(p->CurrPic.picture_id && p->CurrPic.picture_id <= VA_SLOTS && s->used[p->CurrPic.picture_id]);
   REQ(key || (s->enc.hw && !sl->num_ref_idx_l0_active_minus1 &&
               sl->RefPicList0[0].picture_id == s->enc.previous));
   REQ(p->coded_buf && p->coded_buf < SLOTS);
   struct buffer *out = &s->b[p->coded_buf];
   REQ(out->data && out->type == VAEncCodedBufferType);
   if (!s->enc.hw) {
      const struct drm_state *drm = c->drm_state;
      REQ(drm && drm->fd >= 0);
      s->enc.hw = gpup_encode_open(drm->fd, s->enc.width, s->enc.height, qp, 120);
      REQ(s->enc.hw);
   }
   struct gpup_encoder *e = s->enc.hw;
   REQ(e->h == s->enc.height && e->w == s->enc.width);
   // WebCodecs permits long gaps between explicit IDR requests. Refresh
   // the self-contained stream before reaching VDEnc's POC limit.
   if (e->frame == e->gop) key = true;
   if (key) {
      e->frame = 0;
      if (s->enc.rate.num)
         REQ(!gpup_encode_framerate(e, s->enc.rate.num, s->enc.rate.den));
      // The driver writes the headers. Alternate even for a run of IDR frames.
      e->idr = s->enc.keys & 1;
   }
   REQ(s->enc.width - 2*s->enc.crop_right >= 128 && s->enc.height >= 64);
   REQ(key || (e->bt709 == s->sdr[s->enc.input] && e->crop_right == s->enc.crop_right));
   REQ(e->fps_num == s->enc.rate.num && e->fps_den == s->enc.rate.den);
   e->crop_right = s->enc.crop_right;
   e->bt709 = s->sdr[s->enc.input];
   e->qp = qp;
   const uint8_t *bytes;
   const struct gpup_frame *input = &s->frames[s->enc.input];
   const struct video_layout *layout = &s->views[s->enc.input].layout;
   int fd = s->enc.external ? s->destinations[s->enc.input].fd : input->prime;
   e->linear_input = s->enc.external && !s->destinations[s->enc.input].tiled;
   int length = gpup_encode_prime(e, fd, layout->size, layout->pitch, layout->uv, &bytes);
   s->enc.input = 0;
   REQ(length > 0);
   VACodedBufferSegment *segment = (void *)out->data;
   if ((unsigned)length > out->bytes - sizeof *segment) {
      e->gpu.failed = true;
      return VA_STATUS_ERROR_NOT_ENOUGH_BUFFER;
   }
   *segment = (VACodedBufferSegment){.size = length, .buf = segment + 1, .status = qp};
   memcpy(segment->buf, bytes, length);
   rate_finish(&s->enc.rate, qp, key, segment, out->bytes - sizeof *segment);
   s->enc.previous = p->CurrPic.picture_id;
   s->enc.count++;
   s->enc.keys += key;
   return 0;
}
