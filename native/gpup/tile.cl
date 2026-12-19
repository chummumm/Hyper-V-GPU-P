// SPDX-License-Identifier: MIT
// Intel Y or Tile4, one plane. Two groups per scanline cover up to 8192 bytes.
// src points at the plane, dst at the requested buffer offset.
__attribute__((intel_reqd_sub_group_size(32)))
__attribute__((reqd_work_group_size(1024, 1, 1)))
__kernel void gpup_unpack_tile4(__global const uint *src, __global uint *dst,
                                uint width, uint pitch, uint x0, uint y0) {
   uint i = get_global_id(0);
   uint row = i >> 11, col = i & 2047;
   if (col >= width) return;
   uint y = row + y0, x = col + x0;
#ifdef GPUP_Y
   uint off = (y >> 5) * pitch * 8 + (x >> 5) * 1024 +
              ((x >> 2) & 7) * 128 + (y & 31) * 4 + (x & 3);
#else
   uint off = (y >> 5) * pitch * 8 + ((y & 31) >> 3) * 256 +
              ((y & 7) >> 2) * 64 + (y & 3) * 4 +
              (x >> 5) * 1024 + ((x & 31) >> 4) * 128 +
              ((x & 15) >> 2) * 16 + (x & 3);
#endif
   dst[row * width + col] = src[off];
}
