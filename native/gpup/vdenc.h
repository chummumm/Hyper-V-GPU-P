// SPDX-License-Identifier: MIT
#pragma once
static const struct gpup_frame *encoder_source(struct gpup_encoder *e, const struct gpup_frame *f,
                                                int fd, unsigned bytes) {
   if (fd>=0 && fd==f->prime && bytes==f->size && local_picture(&e->gpu,f)) {
      e->resident_inputs++;
      return f;
   }
   return get_image(&e->gpu,&e->cache,fd,bytes);
}
static unsigned enc_slot(struct session *s) {
   return s->enc.dual ? (s->enc.head+s->enc.queued)&1 : 0;
}
static struct encode_job *prepare_packet(struct session *s, bool key, unsigned qp) {
   struct gpup_encoder *e=s->enc.hw;
   unsigned slot=enc_slot(s);
   struct encode_job *j=&s->enc.jobs[slot];
   j->key=key;
   j->qp=qp;
   j->prefix_len=0;
   e->batch_offset=slot*ENC_SLOT;
   e->ahead=s->enc.queued;
   return j;
}

static unsigned encoder_layout(struct gpup_encoder *e, enum enc_codec codec, bool tenbit) {
   unsigned w=e->w, h=e->h;
   e->pitch=align_to(w*(tenbit?2:1),128);
   e->uv=align_to(h,32);
   e->surface=align_to(e->pitch*(e->uv+align_to((h+1)/2,32)),UNIT);
   e->ds_w=((w+63)/64)*16;
   e->ds_h=align_to((((h+63)/64+1)/2)*16,32)*2;
   e->ds_pitch=align_to(e->ds_w,128);
   e->ds_size=align_to(e->ds_pitch*e->ds_h*3/2,UNIT);
   unsigned span=ENC_SOURCE+3*e->surface+2*e->ds_size+UNIT+ENC_OUTPUT;
   if (codec!=ENC_AVC) {
      unsigned cols=(w+63)/64, rows=(h+63)/64;
      e->ds8_pitch=align_to(cols*8,128);
      e->ds8_size=align_to(e->ds8_pitch*e->ds_h*3/2,UNIT);
      e->mv_size=align_to(cols*rows*2048,UNIT);
      // Two 8x references, then PAK objects (five 8-byte records and 64 CUs per CTU).
      span+=2*e->ds8_size+align_to(cols*(rows+1)*(5*8+64*64),UNIT);
   } else {
      e->mv_size=align_to(w/16*((h+15)/16)*128,UNIT);
   }
   span+=2*e->mv_size;
   // Keep both LAST and GOLDEN live while reconstructing the next frame.
   if (codec==ENC_AV1) span+=e->surface+e->ds_size+e->ds8_size+e->mv_size;
   return span;
}

static struct gpup_encoder *open_encoder_layout(int fd, unsigned w, unsigned h, unsigned qp,
                                                unsigned gop, enum enc_codec codec, bool tenbit,
                                                const struct session *session) {
   if (w<128 || w>3840 || w%16 || h<64 || h>2160 || h%2 || qp<10 || qp>51 || !gop || gop>120)
      return NULL;
   struct gpup_encoder *e=calloc(1,sizeof *e);
   if (!e) return NULL;
   e->gpu.fd=-1;
   e->cache.limit = MAX_SURFACES;
   e->w=w; e->h=h; e->qp=qp; e->gop=gop;
   unsigned span=encoder_layout(e,codec,tenbit);
   // AV1 needs its post-CDEF image even with a resident input.
   bool imported=session && (codec==ENC_AVC || codec==ENC_HEVC);
   e->source_size=imported ? 0 : e->surface;
   if (imported) span-=e->surface;
   if (session && session->enc.dual) {
      e->scratch_offset=ENC_SLOT;
      span+=ENC_SLOT+ENC_OUTPUT;
   }
   if (init_queue(&e->gpu,fd,span,GPUP_ENCODE,session ? session->shared : NULL)) { free(e); return NULL; }
   e->packets = packets_for(e->gpu.hw->family->video);
   if (!e->packets || (codec == ENC_AV1 && !e->packets->encode_av1) ||
       (codec == ENC_VP9 && !e->packets->encode_vp9)) {
      gpup_encode_close(e);
      return NULL;
   }
   return e;
}

static struct gpup_encoder *open_encoder(int fd, unsigned w, unsigned h, unsigned qp, unsigned gop,
                                         enum enc_codec codec, bool tenbit) {
   return open_encoder_layout(fd,w,h,qp,gop,codec,tenbit,NULL);
}

struct gpup_encoder *gpup_encode_open(int fd, unsigned w, unsigned h, unsigned qp, unsigned gop) {
   return open_encoder(fd,w,h,qp,gop,ENC_AVC,false);
}

int gpup_encode_framerate(struct gpup_encoder *e, unsigned num, unsigned den) {
   if (!e || e->frame || !num || !den || num > 65535 || den > 65535) return -1;
   e->fps_num = num;
   e->fps_den = den;
   return 0;
}

static int avc_submit(struct gpup_encoder *e, uintptr_t src) {
   *(uint32_t *)(enc_batch_mem(e)+ENC_COUNT)=0;
   unsigned words=e->packets->encode_avc(e,src);
   return words ? submit_slot(&e->gpu,words,GPUP_ENCODE,e->batch_offset,e->ahead) : -1;
}

static int avc_bytes(struct gpup_encoder *e, const uint8_t **out) {
   uint32_t *count=(void *)(e->gpu.mem+ENC_COUNT);
   uint8_t *bytes=e->gpu.mem+e->gpu.span-ENC_OUTPUT;
   unsigned n=*count;
   if (n<6 || n>ENC_OUTPUT-UNIT || memcmp(bytes,"\0\0\0\1",4)) {
      fprintf(stderr,"VDEnc invalid output n=%u prefix=%02x%02x%02x%02x%02x\n",
              n,bytes[0],bytes[1],bytes[2],bytes[3],bytes[4]);
      e->gpu.failed=true;
      return -1;
   }
   if (!(e->frame%e->gop)) {
      uint8_t h[512];
      unsigned extra=e->avc ? e->avc->len : headers(e,h);
      bytes-=extra;
      memcpy(bytes,e->avc ? e->avc->prefix : h,extra);
      n+=extra;
   }
   *out=bytes;
   e->frame++;
   return n;
}
static int encode_picture(struct gpup_encoder *e, uintptr_t src, const uint8_t **out) {
   if (avc_submit(e,src) || complete_hw(&e->gpu)) return -1;
   return avc_bytes(e,out);
}
int gpup_encode_nv12(struct gpup_encoder *e, const uint8_t *pixels, unsigned size, const uint8_t **out) {
   if (!e || !pixels || !out || size!=e->w*e->h*3/2 || e->gpu.failed) return -1;
   uint8_t *src=e->gpu.mem+ENC_SOURCE;
   for (unsigned j=0;j<e->h+e->h/2;j++) {
      unsigned row=j<e->h ? j : j-e->h+e->uv;
      for (unsigned x=0;x<e->w;x+=16) {
         unsigned off=gpup_tiled_byte(e->gpu.hw->family->verx10,e->pitch,x,row);
         memcpy(src+off,pixels+j*e->w+x,16);
      }
   }
   return encode_picture(e,(uintptr_t)src,out);
}
int gpup_encode_prime(struct gpup_encoder *e, int fd, unsigned size, unsigned pitch,
                      unsigned uv_offset, const uint8_t **out) {
   if (!e || !out || size != e->surface || pitch != e->pitch || uv_offset != pitch * e->uv)
      return -1;
   struct gpup_frame *input = get_image(&e->gpu, &e->cache, fd, size);
   return input ? encode_picture(e, input->addr, out) : -1;
}

int gpup_encode_close(struct gpup_encoder *e) {
   if (!e) return -1;
   int rc = clear_imports(&e->gpu, &e->cache);
   if (e->pad_hw) {
      rc |= release_frame(e->pad_hw, &e->padded);
      rc |= gpup_3d_close(e->pad_hw);
   }
   if (e->cache.imports || e->resident_inputs)
      fprintf(stderr, "VDEnc imports=%llu hits=%llu evictions=%llu resident=%u\n",
              (unsigned long long)e->cache.imports, (unsigned long long)e->cache.reuse,
              (unsigned long long)e->cache.evictions,e->resident_inputs);
   rc |= shutdown_hw(&e->gpu);
   free(e);
   return rc;
}
