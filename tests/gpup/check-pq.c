// SPDX-License-Identifier: MIT
// Independent double-precision reference, run only on validation downloads.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hlg;

static double clamp(double v, double m) {
   return fmin(fmax(v, 0.), m);
}

static double eotf(double v) {
   double x = pow(clamp(v, 1.), 1. / 78.84375);
   return 10000. * pow(fmax(x - 0.8359375, 0.) / (18.8515625 - 18.6875 * x), 1. / 0.1593017578125);
}

static double scene(double v) {
   v = clamp(v, 1.);
   return v <= .5 ? v*v/3. : (exp((v-.55991073)/.17883277)+.28466892)/12.;
}

static double sample(const uint16_t *p, int w, int h, int step, double u, double v) {
   double x = clamp(u*w - .5, w-1), y = clamp(v*h - .5, h-1);
   int x0 = x, y0 = y;
   int x1 = x0+(x0+1<w), y1 = y0+(y0+1<h);
   double fx = x - x0, fy = y - y0;
   double a = p[(y0*w+x0)*step]*(1.-fx) + p[(y0*w+x1)*step]*fx;
   double b = p[(y1*w+x0)*step]*(1.-fx) + p[(y1*w+x1)*step]*fx;
   return (a*(1.-fy) + b*fy) / 64.;
}

static void ref(const uint16_t *p, int w, int h, double u, double v, int codes[3]) {
   double y = (sample(p, w, h, 1, u, v) - 64.)/876.;
   double cb = (sample(p+w*h, w/2, h/2, 2, u, v) - 512.)/896.;
   double cr = (sample(p+w*h+1, w/2, h/2, 2, u, v) - 512.)/896.;
   double r = y + 2.*(1.-.2627)*cr, b = y + 2.*(1.-.0593)*cb;
   double g = (y-.2627*r-.0593*b)/.678;
   if (hlg) {
      r=scene(r); g=scene(g); b=scene(b);
      double gain = 1000.*pow(.2627*r+.678*g+.0593*b,.2);
      r*=gain; g*=gain; b*=gain;
   } else {
      r=eotf(r); g=eotf(g); b=eotf(b);
   }
   double rr = clamp( 1.660491*r - .587641*g - .072850*b, 10000.);
   double gg = clamp(-.124550*r + 1.132900*g - .008350*b, 10000.);
   double bb = clamp(-.018151*r - .100579*g + 1.118730*b, 10000.);
   double d = 100. + fmax(rr, fmax(gg, bb));
   rr=pow(rr/d, 1./2.4); gg=pow(gg/d, 1./2.4); bb=pow(bb/d, 1./2.4);
   double luma = .2126*rr + .7152*gg + .0722*bb;
   codes[0] = lround(16.+219.*luma);
   codes[1] = lround(128.+112.*(bb-luma)/(1.-.0722));
   codes[2] = lround(128.+112.*(rr-luma)/(1.-.2126));
}

int main(int argc, char **argv) {
   hlg = argc == 9 && !strcmp(argv[8],"hlg");
   if (argc != 8 && !hlg)
      return 2;
   int w = atoi(argv[1]), h = atoi(argv[2]), tw = atoi(argv[3]), th = atoi(argv[4]), frames = atoi(argv[5]);
   if (w<2 || h<2 || tw<2 || th<2 || w>3840 || tw>3840 || h>2160 || th>2160 ||
       ((w|h|tw|th)&1) || frames<1)
      return 2;
   FILE *src = fopen(argv[6],"rb"), *dst = fopen(argv[7],"rb");
   int n = w*h*3/2, m = tw*th*3/2;
   uint16_t *p = malloc(n*sizeof *p);
   uint8_t *q = malloc(m);
   uint64_t sum[3]={0}, samples[3]={0};
   int peak[3]={0}, ok=1;
   if (!src || !dst || !p || !q)
      return 2;
   for (int f=0; f<frames; f++) {
      if (fread(p,2,n,src)!=n || fread(q,1,m,dst)!=m)
         return 2;
      int k=0;
      for (int uv=0; uv<2; uv++) {
         int cols=tw>>uv, rows=th>>uv;
         for (int y=0; y<rows; y++)
            for (int x=0; x<cols; x++) {
               int values[3];
               ref(p,w,h,(x+.5)/cols,(y+.5)/rows,values);
               for (int c=uv; c<=2*uv; c++) {
                  int err=abs(q[k++]-values[c]);
                  sum[c]+=err;
                  samples[c]++;
                  if (err>peak[c]) peak[c]=err;
               }
            }
      }
   }
   if (fgetc(src)!=EOF || fgetc(dst)!=EOF || ferror(src) || ferror(dst))
      return 2;
   for (int i=0; i<3; i++) {
      double mae=(double)sum[i]/samples[i];
      printf("%s709 %c frames=%d max=%d mae=%.6f\n",hlg ? "hlg" : "pq","YUV"[i],frames,peak[i],mae);
      ok &= peak[i]<=2 && mae<=.05;
   }
   free(p); free(q); fclose(src); fclose(dst);
   return !ok;
}
