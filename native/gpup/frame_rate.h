// SPDX-License-Identifier: MIT
// Frame-level average bitrate feedback. No pixel access, trial encode,
// filler, frame drops, look-ahead or promise of a per-frame peak limit.
#pragma once
#include <math.h>
struct frame_rate {
   bool active, ready, av1;
   unsigned bps, num, den, window, initial, lo, hi;
   double base_qp, balance;
   unsigned last_qp, lowest, highest;
};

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
   unsigned minimum = r->av1 ? 1 : 10, maximum = r->av1 ? 255 : 51;
   unsigned lo = rc.min_qp < minimum ? minimum : rc.min_qp;
   unsigned hi = rc.max_qp ? rc.max_qp : maximum;
   if (lo > hi || hi > maximum || (rc.initial_qp && (rc.initial_qp < lo || rc.initial_qp > hi)))
      return false;
   if (rc.rc_flags.bits.reset || rc.bits_per_second != r->bps || r->lo != lo || r->hi != hi)
      r->ready = false;
   r->bps = rc.bits_per_second;
   r->window = rc.window_size ? rc.window_size : 60;
   r->initial = rc.initial_qp;
   r->lo = lo;
   r->hi = hi;
   return true;
}

static double frame_budget(const struct frame_rate *r) {
   return (double)r->bps * r->den / r->num;
}
// Use the codec's own units throughout, including bounds and feedback.
// AV1 uses a finer 8-bit qindex in place of a 6-bit QP.
static double rate_step(const struct frame_rate *r) { return r->av1 ? 22.0 : 5.0; }
static unsigned rate_target_qp(struct frame_rate *r, unsigned width, unsigned height) {
   if (!r->bps || !r->num || !r->den) return 0;
   if (!r->ready) {
      // A starting estimate only. Learn from coded bytes after each submit.
      double guess = (r->av1 ? 110.0 : 26.0) + rate_step(r) * log2(0.17 * width * height / frame_budget(r));
      r->base_qp = bounded(r->initial ? r->initial : guess, r->lo, r->hi);
      r->balance = 0;
      r->last_qp = 0;
      r->ready = true;
   }
   // Balance is measured in target frame sizes. Spread an IDR's cost
   // over multiple frames and bound the quality change during scene cuts.
   double horizon = bounded(r->window / 2.0, 6.0, 30.0);
   double allowance = bounded(1.0 - r->balance / horizon, 0.40, 1.80);
   double qp = r->base_qp - rate_step(r) * log2(allowance);
   double jump = r->av1 ? 12 : 3;
   if (r->last_qp) qp = bounded(qp, r->last_qp - jump, r->last_qp + jump);
   return (unsigned)lround(bounded(qp, r->lo, r->hi));
}
static void rate_feedback(struct frame_rate *r, unsigned qp, unsigned bytes, bool key) {
   double fraction = bytes * 8.0 / frame_budget(r);
   double limit = bounded(r->window, 8, 120);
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
