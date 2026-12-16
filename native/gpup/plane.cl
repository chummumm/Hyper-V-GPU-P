// SPDX-License-Identifier: MIT
__attribute__((intel_reqd_sub_group_size(32)))
__attribute__((reqd_work_group_size(1024, 1, 1)))
__kernel void gpup_plane_xor(__global const uint *src, __global uint *dst,
                             uint count, uint uv, uint y_mask, uint uv_mask) {
   uint i = get_global_id(0);
   if (i < count)
      dst[i] = src[i] ^ (i < uv ? y_mask : uv_mask);
}
