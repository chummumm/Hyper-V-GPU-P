// SPDX-License-Identifier: MIT
// Reference 4:2:0 sampling at pixel centers, independent of the driver.
// Input and output are tightly packed NV12 or little-endian P010.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned sample(const uint8_t *buf, int i, int bytes) {
   return bytes == 1 ? buf[i] : ((const uint16_t *)buf)[i];
}
static int dim(const char *arg) {
   unsigned long n = strtoul(arg, NULL, 10);
   if (n < 2 || n > 3840 || n % 2) exit(2);
   return n;
}

int main(int argc, char **argv) {
   if (argc != 10) return 2;
   int sw = dim(argv[1]), sh = dim(argv[2]), dw = dim(argv[3]), dh = dim(argv[4]);
   int ib = atoi(argv[5]), ob = atoi(argv[6]), linear = !strcmp(argv[7],"linear");
   if ((ib != 1 && ib != 2) || (ob != 1 && ob != 2))
      return 2;
   FILE *in = fopen(argv[8],"rb"), *out = fopen(argv[9],"rb");
   size_t is = sw * sh * 3 / 2 * ib, os = dw * dh * 3 / 2 * ob;
   uint8_t *a = malloc(is), *b = malloc(os);
   if (!in || !out || !a || !b) return 2;
   unsigned count = 0, worst = 0, sampler_peak = 0;
   uint64_t different = 0, total = 0, ties = 0, other_side = 0;
   double err = 0;
   for (;;) {
      size_t got = fread(a,1,is,in);
      if (!got) break;
      if (got != is || fread(b,1,os,out) != os) return 3;
      count++;
      for (int step = 1; step <= 2; step++) {
         int w = sw/step, h = sh/step, ow = dw/step, oh = dh/step;
         int base = step == 1 ? 0 : sw*sh;
         for (int j = 0; j < oh; j++) {
            double fy = (j+0.5)*h/oh;
            fy = linear ? fmin(h-1,fmax(0,fy-0.5)) : floor(fy);
            int y = fy, y1 = y+1 < h ? y+1 : y;
            fy -= y;
            for (int i = 0; i < ow; i++) {
               double fx = (i+0.5)*w/ow;
               fx = linear ? fmin(w-1,fmax(0,fx-0.5)) : floor(fx);
               int x = fx, x1 = x+1 < w ? x+1 : x;
               fx -= x;
               // At an exact boundary both neighbours are nearest. Require
               // both UV bytes to come from the SAME texel. Never allow
               // alternatives at non-ties or for bilinear sampling.
               int tx = !linear && ((2*i+1)*w % (2*ow) == 0);
               int ty = !linear && ((2*j+1)*h % (2*oh) == 0);
               if (tx || ty) {
                  int chosen_x = x, chosen_y = y;
                  unsigned best = UINT32_MAX;
                  ties += step;
                  for (int yy = y; yy >= y-ty; yy--) {
                     for (int xx = x; xx >= x-tx; xx--) {
                        unsigned distance = 0;
                        for (int c = 0; c < step; c++) {
                           int offset = (step == 1 ? 0 : dw*dh) + j*dw + i*step + c;
                           int expected = sample(a,base+xx*step+c+yy*sw,ib);
                           if (ib != ob) expected = ib == 1 ? expected * 256 : (int)fmin(255, (expected + 128) / 256);
                           distance += abs((int)sample(b,offset,ob)-expected);
                        }
                        if (distance < best) {
                           best = distance;
                           chosen_x = xx; chosen_y = yy;
                        }
                     }
                  }
                  if (x != chosen_x || y != chosen_y) other_side += step;
                  x = chosen_x;
                  // Preserve y for the next column.
                  int off = base + x*step + chosen_y*sw;
                  for (int c = 0; c < step; c++) {
                     int dst = (step == 1 ? 0 : dw*dh) + j*dw + i*step + c;
                     int expected = sample(a,off+c,ib);
                     if (ib != ob) expected = ib == 1 ? expected * 256 : (int)fmin(255, (expected + 128) / 256);
                     unsigned delta = abs((int)sample(b,dst,ob)-expected);
                     if (delta > worst) worst = delta;
                     different += !!delta;
                     err += delta;
                     total++;
                  }
                  continue;
               }
               for (int c = 0; c < step; c++) {
                  int u = base + x*step + c, v = base + x1*step + c;
                  double row0 = sample(a,u+y*sw,ib)*(1-fx) + sample(a,v+y*sw,ib)*fx;
                  double row1 = sample(a,u+y1*sw,ib)*(1-fx) + sample(a,v+y1*sw,ib)*fx;
                  double ref = row0*(1-fy) + row1*fy;
                  if (ib != ob) ref = ib == 1 ? ref*256 : fmin(255,ref/256);
                  int expected = (int)floor(ref + 0.5);
                  int offset = (step == 1 ? 0 : dw*dh) + j*dw + i*step + c;
                  int actual = sample(b,offset,ob);
                  if (ob == 2 && linear) {
                     if (actual & 63) return 4;
                     actual >>= 6;
                     expected = (int)floor(ref / 64 + 0.5);
                     if (ib == 1) {
                        // The Xe sampler has 8 fractional bits. Report the
                        // ideal error as well as checking each hardware tap.
                        double sx = round(fx*256)/256, sy = round(fy*256)/256;
                        double a0 = sample(a,u+y*sw,ib)*(1-sx) + sample(a,v+y*sw,ib)*sx;
                        double a1 = sample(a,u+y1*sw,ib)*(1-sx) + sample(a,v+y1*sw,ib)*sx;
                        unsigned gap = abs(actual - (int)lround((a0*(1-sy)+a1*sy)*4));
                        if (gap > sampler_peak) sampler_peak = gap;
                     }
                  }
                  unsigned delta = abs(actual-expected);
                  if (delta > worst) worst = delta;
                  different += !!delta;
                  err += delta;
                  total++;
               }
            }
         }
      }
   }
   if (!count || ferror(in) || fgetc(out) != EOF || ferror(out)) return 3;
   if (linear && ib < ob) printf("sampler_peak=%u ",sampler_peak);
   if (ties) printf("midpoint_samples=%llu alternative_components=%llu ",
                    (unsigned long long)ties,(unsigned long long)other_side);
   printf("frames=%u samples=%llu differing=%llu max=%u MAE=%.6f\n",count,
          (unsigned long long)total,(unsigned long long)different,worst,err/total);
   free(a); free(b);
   fclose(in); fclose(out);
   if (linear && ib < ob) return sampler_peak > 1 || worst > 4 || err/total > 0.25;
   return linear ? (worst > 2 || err/total > 0.25) : worst != 0;
}
