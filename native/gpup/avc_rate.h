// SPDX-License-Identifier: MIT
// Frame-level average bitrate feedback. No pixel access, trial encode,
// filler, frame drops, look-ahead or promise of a per-frame peak limit.
#pragma once
#include <math.h>
struct avc_rate {
   bool active, ready;
   unsigned bps, num, den, window, initial, lo, hi;
   double base_qp, balance;
   unsigned last_qp, lowest, highest;
};

static double bounded(double x, double lo, double hi) {
   return x < lo ? lo : x > hi ? hi : x;
}

static bool avc_misc(struct avc_rate *r, const struct buffer *b) {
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
   unsigned lo = rc.min_qp < 10 ? 10 : rc.min_qp;
   unsigned hi = rc.max_qp ? rc.max_qp : 51;
   if (lo > hi || hi > 51 || (rc.initial_qp && (rc.initial_qp < lo || rc.initial_qp > hi)))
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

static double frame_budget(const struct avc_rate *r) {
   return (double)r->bps * r->den / r->num;
}
static unsigned avc_target_qp(struct avc_rate *r, unsigned width, unsigned height) {
   if (!r->bps || !r->num || !r->den) return 0;
   if (!r->ready) {
      // A starting estimate only. Learn from coded bytes after each submit.
      double guess = 26.0 + 5.0 * log2(0.17 * width * height / frame_budget(r));
      r->base_qp = bounded(r->initial ? r->initial : guess, r->lo, r->hi);
      r->balance = 0;
      r->last_qp = 0;
      r->ready = true;
   }
   // Balance is measured in target frame sizes. Spread an IDR's cost
   // over multiple frames and bound the quality change during scene cuts.
   double horizon = bounded(r->window / 2.0, 6.0, 30.0);
   double allowance = bounded(1.0 - r->balance / horizon, 0.40, 1.80);
   double qp = r->base_qp - 5.0 * log2(allowance);
   if (r->last_qp) qp = bounded(qp, (double)r->last_qp - 3, r->last_qp + 3);
   return (unsigned)lround(bounded(qp, r->lo, r->hi));
}
static void avc_feedback(struct avc_rate *r, unsigned qp, unsigned bytes, bool key) {
   double fraction = bytes * 8.0 / frame_budget(r);
   double limit = bounded(r->window, 8, 120);
   r->balance = bounded(r->balance + fraction - 1, -limit, limit);
   // Learn P-frame complexity separately from the larger intra frames.
   if (!key || r->window == 1) {
      double estimate = qp + 5.0 * log2(fraction);
      r->base_qp = bounded(r->base_qp + 0.3 * bounded(estimate - r->base_qp, -10, 10),
                           r->lo, r->hi);
   }
   r->last_qp = qp;
   if (!r->lowest || qp < r->lowest) r->lowest = qp;
   if (qp > r->highest) r->highest = qp;
}
