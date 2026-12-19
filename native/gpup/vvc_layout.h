// SPDX-License-Identifier: MIT
#pragma once
// All geometry is in CTUs. End coordinates are exclusive. A tile may
// contain several rectangular slices. A raster slice may wrap a row.
struct vvc_region {
   unsigned x, y, right, bottom, subpic, ordinal;
};
struct vvc_partition {
   struct vvc_region region;
   unsigned tx, ty, cols, rows, first, tiles, edges;
   bool raster, split;
};
struct vvc_frame {
   const VAPictureParameterBufferVVC *pic;
   struct vvc_aps *aps;
   struct vvc_reference cur;
   unsigned width, height, nx, ny, ns, subpics, dims, rects;
   unsigned x[VVC_COLS+1], y[VVC_ROWS+1];
   uint16_t dim[VVC_COLS+VVC_ROWS];
   VASubPicVVC sub[VVC_SLICES];
   VASliceStructVVC rect[VVC_SLICES];
   struct vvc_partition part[VVC_SLICES];
   const VASliceParameterBufferVVC *slice[VVC_SLICES];
   unsigned offset[VVC_SLICES], length[VVC_SLICES];
   unsigned ref[15], fallback;
   bool intra;
};

// Validate again at EndPicture. Clients can drop/reuse a VA buffer handle
// between calls. No VA buffer pointer survives a completed frame.
static bool vvc_auxiliary(struct vvc_frame *f, const struct buffer *b) {
   if (!b->data || !b->bytes || b->bytes>vvc_aux_capacity(b->type)) return false;
#define VVC_APPEND(type, field, count) do {                                        \
      unsigned n = b->bytes / sizeof(type);                                        \
      if (b->bytes % sizeof(type) || n > sizeof f->field/sizeof(type) - f->count)   \
         return false;                                                             \
      memcpy(&f->field[f->count], b->data, b->bytes);                              \
      f->count += n;                                                               \
      return true;                                                                 \
   } while (0)
#define VVC_APS(type, field) do {                                                   \
      if (b->bytes % sizeof(type)) return false;                                   \
      for (unsigned i=0; i<b->bytes/sizeof(type); ++i) {                           \
         const type *a = &((const type *)b->data)[i];                              \
         unsigned key = a->aps_adaptation_parameter_set_id;                        \
         if (key >= sizeof f->aps->field/sizeof(type)) return false;                \
         f->aps->field[key] = *a;                                                   \
         f->aps->field##_mask |= 1u<<key;                                           \
      }                                                                            \
      return true;                                                                 \
   } while (0)
   switch (b->type) {
   case VATileBufferType: VVC_APPEND(uint16_t, dim, dims);
   case VASubPicBufferType: VVC_APPEND(VASubPicVVC, sub, subpics);
   case VASliceStructBufferType: VVC_APPEND(VASliceStructVVC, rect, rects);
   case VAAlfBufferType: VVC_APS(VAAlfDataVVC, alf);
   case VALmcsBufferType: VVC_APS(VALmcsDataVVC, lmcs);
   case VAIQMatrixBufferType: VVC_APS(VAScalingListVVC, matrix);
   default: return false;
   }
#undef VVC_APPEND
#undef VVC_APS
}

static unsigned vvc_axis(unsigned *pos, unsigned limit, unsigned extent,
                         const uint16_t *dim, unsigned explicit_count) {
   if (!explicit_count || explicit_count > limit) return 0;
   unsigned n=0, at=0, size=0;
   while (at < extent && n < limit) {
      if (n < explicit_count) {
         size = (unsigned)dim[n]+1;
         if (size > extent-at) return 0;
      }
      if (size > extent-at) size = extent-at;
      pos[n++] = at;
      at += size;
   }
   pos[n] = at;
   return at==extent && n>=explicit_count ? n : 0;
}

static inline struct vvc_region vvc_subpic(const VASubPicVVC *p) {
   unsigned x = p->sps_subpic_ctu_top_left_x, y = p->sps_subpic_ctu_top_left_y;
   return (struct vvc_region){x,y,x+p->sps_subpic_width_minus1+1,
                              y+p->sps_subpic_height_minus1+1,0,0};
}

// Expand the last explicit height within a tile, including a short last
// slice (H.266 6.5.1). Never infer the starting tile of a missing slice.
static bool vvc_rectangles(struct vvc_frame *f, struct vvc_region *r) {
   if (!f->rects) {
      if (f->ns==1) {
         r[0] = (struct vvc_region){0,0,f->width,f->height,0,0};
         return true;
      }
      if (!f->pic->pps_flags.bits.pps_single_slice_per_subpic_flag ||
          f->ns != f->subpics) return false;
      for (unsigned i=0; i<f->ns; ++i) r[i] = vvc_subpic(f->sub+i);
      return true;
   }
   unsigned n=0;
   for (unsigned i=0; i<f->rects;) {
      const VASliceStructVVC *t = f->rect+i;
      unsigned tile = t->SliceTopLeftTileIdx, x = tile % f->nx, y = tile / f->nx;
      unsigned w = t->pps_slice_width_in_tiles_minus1+1, h = t->pps_slice_height_in_tiles_minus1+1;
      if (x+w>f->nx || y+h>f->ny || n>=f->ns) return false;
      if (w>1 || h>1) {
         r[n++] = (struct vvc_region){f->x[x],f->y[y],f->x[x+w],f->y[y+h],0,0};
         ++i;
         continue;
      }
      unsigned step=0, end=f->y[y+1];
      for (unsigned top=f->y[y]; top<end; top+=step) {
         if (i<f->rects && f->rect[i].SliceTopLeftTileIdx==tile) {
            if (f->rect[i].pps_slice_width_in_tiles_minus1 ||
                f->rect[i].pps_slice_height_in_tiles_minus1) return false;
            step = f->rect[i++].pps_exp_slice_height_in_ctus_minus1+1;
            if (step>end-top) return false;
         } else if (step>end-top) step=end-top;
         if (!step || n>=f->ns) return false;
         r[n++] = (struct vvc_region){f->x[x],top,f->x[x+1],top+step,0,0};
      }
   }
   return n==f->ns;
}

static bool vvc_rect_layout(struct vvc_frame *f) {
   struct vvc_region r[VVC_SLICES];
   unsigned ordinal[VVC_SLICES]={0};
   if (!vvc_rectangles(f,r)) return false;
   for (unsigned i=0; i<f->ns; ++i) {
      unsigned j=0;
      for (; j<f->subpics; ++j) {
         struct vvc_region sp = vvc_subpic(&f->sub[j]);
         if (r[i].x>=sp.x && r[i].y>=sp.y && r[i].right<=sp.right &&
             r[i].bottom<=sp.bottom) break;
      }
      if (j==f->subpics) return false;
      r[i].subpic = j;
      r[i].ordinal = ordinal[j]++;
   }

   // Require a disjoint exact cover even for shuffled sub-picture IDs.
   uint8_t used[68][120] = {{0}};
   unsigned area=0;
   for (unsigned i=0; i<f->ns; ++i) {
      const VASliceParameterBufferVVC *sl = f->slice[i];
      unsigned j=0;
      for (; j<f->ns; ++j)
         if (f->sub[r[j].subpic].SubpicIdVal==sl->sh_subpic_id &&
             r[j].ordinal==sl->sh_slice_address) break;
      if (j==f->ns) return false;
      struct vvc_region a = r[j], sp = vvc_subpic(f->sub+a.subpic);
      struct vvc_partition *q = f->part+i;
      q->region = a;
      q->edges = (a.right==sp.right) | (a.x==sp.x)<<1 | (a.bottom==sp.bottom)<<2 | (a.y==sp.y)<<3;
      while (q->tx<f->nx && f->x[q->tx]<a.x) q->tx++;
      while (q->ty<f->ny && f->y[q->ty+1]<=a.y) q->ty++;
      unsigned endx=q->tx+1, endy=q->ty+1;
      while (endx<f->nx && f->x[endx]<a.right) endx++;
      while (endy<f->ny && f->y[endy]<a.bottom) endy++;
      if (endx>f->nx || endy>f->ny || f->x[q->tx]!=a.x || f->x[endx]!=a.right ||
          a.bottom>f->height || a.y>=a.bottom) return false;
      q->first = q->ty*f->nx+q->tx;
      q->cols=endx-q->tx;
      q->rows=endy-q->ty;
      q->tiles=q->cols*q->rows;
      q->split=a.y!=f->y[q->ty] || a.bottom!=f->y[endy];
      if (q->split && q->tiles!=1) return false;
      for (unsigned y=a.y; y<a.bottom; ++y)
         for (unsigned x=a.x; x<a.right; ++x) {
            if (used[y][x]) return false;
            used[y][x]=1;
            ++area;
         }
   }
   return area==f->width*f->height;
}

static bool vvc_layout(struct vvc_frame *f) {
   const VAPictureParameterBufferVVC *p = f->pic;
   unsigned unit = 32u<<p->sps_log2_ctu_size_minus5;
   f->width = (f->cur.w+unit-1)/unit;
   f->height = (f->cur.h+unit-1)/unit;
   if (!f->width || !f->height || f->width>120 || f->height>68) return false;
   unsigned cols = p->pps_num_exp_tile_columns_minus1+1;
   unsigned rows = p->pps_num_exp_tile_rows_minus1+1;
   if (!cols || !rows || cols>VVC_COLS || rows>VVC_ROWS) return false;
   if (!f->dims && cols==1 && rows==1) {
      f->dim[0]=f->width-1;
      f->dim[1]=f->height-1;
      f->dims=2;
   }
   if (f->dims!=cols+rows) return false;
   f->nx=vvc_axis(f->x,VVC_COLS,f->width,f->dim,cols);
   f->ny=vvc_axis(f->y,VVC_ROWS,f->height,f->dim+cols,rows);
   unsigned total=f->nx*f->ny;
   if (!total || total>VVC_TILES) return false;
   if (!f->subpics) {
      f->sub[0].sps_subpic_width_minus1=f->width-1;
      f->sub[0].sps_subpic_height_minus1=f->height-1;
      f->sub[0].subpic_flags.bits.sps_subpic_treated_as_pic_flag=p->sps_flags.bits.sps_subpic_info_present_flag;
      f->subpics=1;
   }
   if (f->subpics!=p->sps_num_subpics_minus1+1u) return false;
   unsigned area=0;
   for (unsigned i=0; i<f->subpics; ++i) {
      struct vvc_region a=vvc_subpic(f->sub+i);
      if (a.right>f->width || a.bottom>f->height) return false;
      for (unsigned j=0; j<i; ++j) {
         struct vvc_region b=vvc_subpic(f->sub+j);
         if (f->sub[i].SubpicIdVal==f->sub[j].SubpicIdVal ||
             (a.x<b.right && b.x<a.right && a.y<b.bottom && b.y<a.bottom)) return false;
      }
      area+=(a.right-a.x)*(a.bottom-a.y);
   }
   if (area!=f->width*f->height) return false;
   if (p->pps_flags.bits.pps_rect_slice_flag) {
      if (!p->pps_flags.bits.pps_single_slice_per_subpic_flag &&
          p->pps_num_slices_in_pic_minus1+1u!=f->ns) return false;
      return vvc_rect_layout(f);
   }
   if (f->rects || f->subpics!=1) return false;
   unsigned next=0;
   for (unsigned i=0; i<f->ns; ++i) {
      struct vvc_partition *q=f->part+i;
      q->first=f->slice[i]->sh_slice_address;
      q->tiles=f->slice[i]->sh_num_tiles_in_slice_minus1+1;
      if (q->first!=next || q->tiles>total-next) return false;
      q->raster=true;
      q->tx=next%f->nx;
      q->ty=next/f->nx;
      q->region=(struct vvc_region){f->x[q->tx],f->y[q->ty],0,0,0,0};
      next+=q->tiles;
      q->edges=(q->tx+q->tiles>=f->nx) | ((next-1)%f->nx<q->tiles)<<1 |
               (next>total-f->nx)<<2 | (q->ty==0)<<3;
   }
   return next==total;
}
