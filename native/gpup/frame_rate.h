// SPDX-License-Identifier: MIT
// Frame-level bitrate feedback. CBR uses a bounded reservoir and optional
// filler for low complexity frames. No look-ahead or frame dropping.
#pragma once
#include <math.h>
struct frame_rate {
   bool active, ready, av1, vp9, hevc, cbr, no_stuffing;
   unsigned cpb, initial_bits;
   double debt;
   unsigned bps, num, den, window, initial, lo, hi;
   double base_qp, balance;
   unsigned last_qp, lowest, highest;
};

static bool rate_uses_qindex(const struct frame_rate *r) { return r->av1 || r->vp9; }

static double bounded(double x, double lo, double hi) {
   return x < lo ? lo : x > hi ? hi : x;
}

static bool rate_misc(struct frame_rate *r, const struct buffer *b) {
   const VAEncMiscParameterBuffer *m = (const void *)b->data;
   if (b->bytes < sizeof *m) return false;
   if (m->type == VAEncMiscParameterTypeFrameRate) {
      VAEncMiscParameterFrameRate frame;
      if (b->bytes < sizeof *m + sizeof frame) return false;
      memcpy(&frame, m->data, sizeof frame);
      unsigned num = frame.framerate & 65535, den = frame.framerate >> 16;
      if (!num || frame.framerate_flags.bits.temporal_id) return false;
      if (!den) den = 1;
      if (num != r->num || den != r->den) r->ready = false;
      r->num = num;
      r->den = den;
      return true;
   }
   if (m->type == VAEncMiscParameterTypeHRD && r->cbr) {
      VAEncMiscParameterHRD hrd;
      if (b->bytes < sizeof *m + sizeof hrd) return false;
      memcpy(&hrd, m->data, sizeof hrd);
      if (hrd.initial_buffer_fullness > hrd.buffer_size) return false;
      if (r->cpb != hrd.buffer_size || r->initial_bits != hrd.initial_buffer_fullness)
         r->ready = false;
      r->cpb = hrd.buffer_size;
      r->initial_bits = hrd.initial_buffer_fullness;
      return true;
   }
   VAEncMiscParameterRateControl rc;
   if (!r->active || m->type != VAEncMiscParameterTypeRateControl ||
       b->bytes < sizeof *m + sizeof rc) return false;
   memcpy(&rc, m->data, sizeof rc);
   // For VA_RC_AVBR, bits_per_second is the target, window_size is in
   // frames and target_percentage is the requested accuracy, not a rate.
   if (!rc.bits_per_second || rc.target_percentage > 100 ||
       rc.rc_flags.bits.temporal_id || rc.rc_flags.bits.enable_parallel_brc ||
       rc.rc_flags.bits.mb_rate_control == 1 || rc.basic_unit_size ||
       rc.rc_flags.bits.enable_dynamic_scaling || rc.target_frame_size)
      return false;
   unsigned minimum = rate_uses_qindex(r) ? 1 : 10, maximum = rate_uses_qindex(r) ? 255 : 51;
   unsigned lo = rc.min_qp < minimum ? minimum : rc.min_qp;
   unsigned hi = rc.max_qp ? rc.max_qp : maximum;
   if (lo > hi || hi > maximum || (rc.initial_qp && (rc.initial_qp < lo || rc.initial_qp > hi)))
      return false;
   if (rc.rc_flags.bits.reset || rc.bits_per_second != r->bps || r->lo != lo || r->hi != hi)
      r->ready = false;
   r->bps = rc.bits_per_second;
   r->window = rc.window_size ? rc.window_size : (r->cbr ? 1000 : 60);
   r->no_stuffing = rc.rc_flags.bits.disable_bit_stuffing;
   r->initial = rc.initial_qp;
   r->lo = lo;
   r->hi = hi;
   return true;
}

static double frame_budget(const struct frame_rate *r) {
   return (double)r->bps * r->den / r->num;
}
// Use the codec's own units throughout, including bounds and feedback.
// AV1 and VP9 use a finer 8-bit qindex in place of a 6-bit QP.
static double rate_step(const struct frame_rate *r) { return rate_uses_qindex(r) ? 22.0 : 5.0; }
static unsigned rate_target_qp(struct frame_rate *r, unsigned width, unsigned height) {
   if (!r->bps || !r->num || !r->den) return 0;
   if (!r->ready) {
      // A starting estimate only. Learn from coded bytes after each submit.
      double guess = (rate_uses_qindex(r) ? 110.0 : 26.0) + rate_step(r) * log2(0.17 * width * height / frame_budget(r));
      r->base_qp = bounded(r->initial ? r->initial : guess, r->lo, r->hi);
      r->debt = r->balance = 0;
      r->last_qp = 0;
      r->ready = true;
   }
   // Balance is measured in target frame sizes. Spread an IDR's cost
   // over multiple frames and bound the quality change during scene cuts.
   double horizon = bounded(r->window / 2.0, 6.0, 30.0);
   if (r->cbr) {
      double room = r->cpb ? r->cpb - r->initial_bits : (double)r->bps * r->window / 2000.0;
      horizon = bounded(room / frame_budget(r), 1, 30);
   }
   double allowance = bounded(1.0 - r->balance / horizon, 0.40, 1.80);
   double qp = r->base_qp - rate_step(r) * log2(allowance);
   double jump = rate_uses_qindex(r) ? 12 : 3;
   if (r->last_qp) qp = bounded(qp, r->last_qp - jump, r->last_qp + jump);
   return (unsigned)lround(bounded(qp, r->lo, r->hi));
}
static void rate_feedback(struct frame_rate *r, unsigned qp, unsigned bytes, bool key) {
   double fraction = bytes * 8.0 / frame_budget(r);
   double limit = bounded(r->cbr ? r->window * 0.001 * r->num / r->den : r->window, 8, 120);
   r->balance = bounded(r->balance + fraction - 1, -limit, limit);
   // Learn P-frame complexity separately from the larger intra frames.
   if (!key || r->window == 1) {
      double step = rate_step(r), estimate = qp + step * log2(fraction);
      r->base_qp = bounded(r->base_qp + 0.3 * bounded(estimate - r->base_qp, -2*step, 2*step),
                           r->lo, r->hi);
   }
   r->last_qp = qp;
   if (!r->lowest || qp < r->lowest) r->lowest = qp;
   if (qp > r->highest) r->highest = qp;
}

// Account for the coded payload separately from transport padding. A large
// picture borrows from subsequent frames. Never pad beyond a VA buffer.
static void rate_finish(struct frame_rate *r, unsigned qp, bool key, VACodedBufferSegment *seg, unsigned capacity) {
   if (!r->active) return;
   rate_feedback(r, qp, seg->size, key);
   if (!r->cbr) return;
   double budget = frame_budget(r);
   double limit = r->cpb ? r->cpb : (double)r->bps * r->window / 1000.0;
   r->debt = bounded(r->debt + seg->size * 8.0 - budget, -budget, fmax(limit, budget));
   // VP9 has no AV1 padding OBU or AVC filler NAL. Only feed back the actual bits.
   if (r->vp9 || r->no_stuffing || r->debt > -48 || capacity < seg->size) return;
   unsigned n = (unsigned)fmin(-r->debt / 8, capacity - seg->size);
   if (n < (r->hevc ? 7u : 6u)) return;
   uint8_t *p = (uint8_t *)seg->buf + seg->size;
   if (r->av1) {
      // OBU_PADDING with a four-byte LEB128 length.
      p[0] = 0x7a;
      unsigned length = n - 5;
      for (unsigned i = 1; i <= 4; i++, length >>= 7)
         p[i] = (length & 127) | (i == 4 ? 0 : 128);
      memset(p + 5, 0, n - 5);
   } else if (r->hevc) {
      // HEVC FD_NUT (38), layer 0, temporal_id_plus1 = 1.
      memcpy(p, "\0\0\0\1\x4c\x01", 6);
      memset(p + 6, 0xff, n - 7);
      p[n - 1] = 0x80;
   } else {
      // AVC Annex B filler_data_rbsp.
      memcpy(p, "\0\0\0\1\014", 5);
      memset(p + 5, 0xff, n - 6);
      p[n - 1] = 0x80;
   }
   r->debt += 8.0 * n;
   seg->size += n;
}
