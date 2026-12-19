// SPDX-License-Identifier: MIT
#pragma once
static Status arl_submit_decode(struct session *s, unsigned *frame_type) {
   unsigned words, type;
   if (s->codec == VVC_CONFIG) {
      REQ(s->packets->decode_vvc);
      words = s->packets->decode_vvc(s, &type);
   } else if (s->codec == AV1_CONFIG) {
      const VADecPictureParameterBufferAV1 *p = (void *)s->b[s->par].data;
      words = s->packets->decode_av1(s, p, (void *)s->b[s->sl[0]].data);
      type = p->pic_info_fields.bits.frame_type & 1 ? 0 : 2;
   } else if (s->codec >= VP9_CONFIG) {
      const VADecPictureParameterBufferVP9 *p = (void *)s->b[s->par].data;
      words = s->packets->decode_vp9(s, p, (void *)s->b[s->sl[0]].data);
      type = p->pic_fields.bits.frame_type && !p->pic_fields.bits.intra_only ? 0 : 2;
   } else if (s->codec == HEVC_CONFIG) {
      const VASliceParameterBufferHEVC *sl = (void *)s->b[s->sl[0]].data;
      words = s->packets->decode_hevc(s, (void *)s->b[s->par].data, sl);
      type = sl->LongSliceFlags.fields.slice_type;
      if (type < 2)
         type = 1 - type; // Convert HEVC B,P,I to the common P,B,I counters.
   } else {
      REQ(s->b[s->iq].data);
      const VASliceParameterBufferH264 *sl = (void *)s->b[s->sl[0]].data;
      words = s->packets->decode_avc(s, (void *)s->b[s->par].data, (void *)s->b[s->iq].data, sl);
      type = sl->slice_type;
   }
   REQ(words && type < 3);
   if (submit_slot(&s->gpu, words, GPUP_DECODE, s->dec.offset, s->dec.count))
      return VA_STATUS_ERROR_OPERATION_FAILED;
   if (s->codec == VVC_CONFIG)
      vvc_commit(&s->vvc,s->target);
   *frame_type = type;
   return 0;
}

static void arl_finish_decode(struct session *s) {
   if (s->codec == VP9_CONFIG || s->codec == VP9_10_CONFIG)
      vp9_finish(s, &s->vp9_picture);
}

static VABufferID arl_avc_output(const struct session *s, bool *key) {
   *key = s->enc.picture.pic_fields.bits.idr_pic_flag;
   return s->enc.picture.coded_buf;
}
static VABufferID arl_hevc_output(const struct session *s, bool *key) {
   *key = s->enc.req.pic.pic_fields.bits.idr_pic_flag;
   return s->enc.req.pic.coded_buf;
}
static VABufferID arl_av1_output(const struct session *s, bool *key) {
   *key = !s->enc.a1.pic.picture_flags.bits.frame_type;
   return s->enc.a1.pic.coded_buf;
}
static VABufferID arl_vp9_output(const struct session *s, bool *key) {
   *key = !s->enc.v9.pic_flags.bits.frame_type;
   return s->enc.v9.coded_buf;
}

static const struct video_ops arl_video = {
   .avc = {encode_params, arl_avc_output, encode_end, annexb_result},
   .hevc = {hevc_params, arl_hevc_output, hevc_end, annexb_result},
   .av1 = {av1_enc_params, arl_av1_output, av1_end, av1_result},
   .vp9 = {vp9_enc_params, arl_vp9_output, vp9_enc_end, vp9_result},
   .close_encoder = gpup_encode_close,
   .submit_decode = arl_submit_decode, .finish_decode = arl_finish_decode,
   .open_scale = gpup_scale_open, .scale = gpup_scale_planes,
   .finish_scale = gpup_finish_planes, .close_scale = gpup_3d_close,
};
