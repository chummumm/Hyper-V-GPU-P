// SPDX-License-Identifier: MIT
// A decode session and an AVC encode session can share one VA display.
// Keep the fixed single-reference reconstruction pair inside VDEnc.
#pragma once
enum { ENCODE_CTX = 2 };

// The VA sequence buffer used by FFmpeg contains SPS and PPS, optionally
// preceded by an access unit delimiter. Preserve emulation-prevention bytes.
static bool avc_parameter_sets(const uint8_t *data, unsigned size) {
   unsigned mask=0, start=0;
   while (start<size) {
      unsigned i=start;
      while (i<size && !data[i]) i++;
      if (i-start<2 || size-i<3 || data[i]!=1 || data[i+1]&0x80) return false;
      unsigned type=data[i+1]&31;
      if (type==7 && !mask) mask=1;
      else if (type==8 && mask==1) mask=3;
      else if (type!=9 || start!=0) return false;
      i+=2;
      unsigned end=i;
      while (size-end>=3 && (data[end] || data[end+1] || data[end+2]!=1)) end++;
      if (end==i && size-i>=3) return false;
      if (size-end<3) break;
      start=end;
   }
   return mask==3;
}

static Status encode_params(struct session *s, const VABufferID *ids, int n) {
   REQ(s->enc.active && s->enc.input && n > 0);
   struct avc_request *a=&s->enc.avc;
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
         a->frame_bits=seq->seq_fields.bits.log2_max_frame_num_minus4+4;
         a->poc_bits=seq->seq_fields.bits.pic_order_cnt_type==2 ? 0 :
            seq->seq_fields.bits.pic_order_cnt_type==0 ?
            seq->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4+4 : 17;
         if (seq->frame_cropping_flag) {
            REQ(!seq->frame_crop_top_offset && !seq->frame_crop_left_offset &&
                seq->frame_crop_right_offset < 8 && seq->frame_crop_bottom_offset < 8);
            s->enc.crop_right = seq->frame_crop_right_offset;
            s->enc.height = align_to(s->enc.height, 16) - seq->frame_crop_bottom_offset * 2;
         }
         break;
      }
      case VAEncPackedHeaderParameterBufferType: {
         const VAEncPackedHeaderParameterBuffer *p=(void *)b->data;
         REQ(b->bytes==sizeof *p && p->type==VAEncPackedHeaderSequence &&
             p->has_emulation_bytes && p->bit_length && !(p->bit_length%8) &&
             p->bit_length/8<=sizeof a->prefix && !a->pending);
         a->pending=p->bit_length/8;
         break;
      }
      case VAEncPackedHeaderDataBufferType:
         REQ(a->pending && a->pending<=b->bytes &&
             avc_parameter_sets(b->data,a->pending));
         a->len=a->pending;
         memcpy(a->prefix,b->data,a->len);
         a->pending=0;
         break;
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
   struct avc_request *a=&s->enc.avc;
   REQ(!a->pending);
   if (a->len) {
      REQ(a->frame_bits>=4 && a->frame_bits<=16 && a->poc_bits<=16 &&
          !p->pic_parameter_set_id && !p->seq_parameter_set_id &&
          p->pic_init_qp<=51 && !p->pic_fields.bits.pic_order_present_flag &&
          !p->num_ref_idx_l0_active_minus1 && p->pic_fields.bits.transform_8x8_mode_flag);
      a->base_qp=p->pic_init_qp;
      a->deblock=p->pic_fields.bits.deblocking_filter_control_present_flag;
   }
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
      s->enc.hw = open_encoder_layout(drm->fd, s->enc.width, s->enc.height, qp, 120,
                                      ENC_AVC, false, s);
      REQ(s->enc.hw);
   }
   struct gpup_encoder *e = s->enc.hw;
   REQ(e->h == s->enc.height && e->w == s->enc.width);
   e->avc=a->len ? a : NULL;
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
   const struct gpup_frame *input = &s->frames[s->enc.input];
   const struct video_layout *layout = &s->views[s->enc.input].layout;
   int fd = s->enc.external ? s->destinations[s->enc.input].fd : input->prime;
   e->linear_input = s->enc.external && !s->destinations[s->enc.input].tiled;
   REQ(layout->size == e->surface && layout->pitch == e->pitch && layout->uv == e->pitch * e->uv);
   const struct gpup_frame *frame = encoder_source(e,input,fd,layout->size);
   REQ(frame);
   Status dependency=order_encoder_input(s,false);
   if (dependency) return dependency;
   struct encode_job *job=prepare_packet(s,key,qp);
   if (key) {
      if (a->len) {
         job->prefix_len=a->len;
         memcpy(job->prefix,a->prefix,a->len);
      } else job->prefix_len=headers(e,job->prefix);
   }
   if (avc_submit(e,frame->addr)) return VA_STATUS_ERROR_OPERATION_FAILED;
   e->frame++;
   s->enc.previous=p->CurrPic.picture_id;
   s->enc.count++;
   s->enc.keys+=key;
   return 0;
}

// The VA client may already be constructing the next picture. Consume
// only the header, QP and output range saved for this submission.
static Status annexb_result(struct session *s, struct buffer *out) {
   struct gpup_encoder *e=s->enc.hw;
   unsigned slot=s->enc.head;
   const struct encode_job *j=&s->enc.jobs[slot];
   unsigned n=*(uint32_t *)(e->gpu.mem+slot*ENC_SLOT+ENC_COUNT);
   uint8_t *bytes=enc_packet(e,slot);
   if (n<6 || n>ENC_OUTPUT-UNIT || memcmp(bytes,"\0\0\0\1",4)) {
      fprintf(stderr,"VDEnc invalid Annex B packet size=%u\n",n);
      return VA_STATUS_ERROR_OPERATION_FAILED;
   }
   VACodedBufferSegment *segment=(void *)out->data;
   unsigned capacity=out->bytes-sizeof *segment;
   if (n+j->prefix_len>capacity) return VA_STATUS_ERROR_NOT_ENOUGH_BUFFER;
   *segment=(VACodedBufferSegment){.size=n+j->prefix_len,.buf=segment+1,.status=j->qp};
   memcpy(segment->buf,j->prefix,j->prefix_len);
   memcpy((uint8_t *)segment->buf+j->prefix_len,bytes,n);
   rate_finish(&s->enc.rate,j->qp,j->key,segment,capacity);
   return 0;
}
