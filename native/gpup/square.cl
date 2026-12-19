// SPDX-License-Identifier: MIT
__attribute__((intel_reqd_sub_group_size(32)))
__attribute__((reqd_work_group_size(1024, 1, 1)))
__kernel void gpup_square(__global const float *src, __global float *dst,
                          uint count, uint offset, uint start, uint end) {
   uint i = get_global_id(0);
   if (i >= start && i < count && i < end) {
      float v = src[offset + i];
      dst[i] = v * v;
   }
}
