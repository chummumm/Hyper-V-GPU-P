#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reuse GFX125 table packing from the pinned Mesa source (see MESA-NOTICES.txt)."""
from pathlib import Path
import sys

src = (Path(sys.argv[1]) / 'src/intel/vulkan/genX_cmd_video_enc.c').read_text()

def take(fn, start, end):
    section = src.split('anv_h265_emit_' + fn + '(', 1)[1].split('\nstatic ', 1)[0]
    i = section.index(start)
    return section[i:section.index(end, i)]

cmd1 = take('vdenc_cmd1', 'unsigned type = is_intra', 'anv_batch_emit(batch, GENX(VDENC_CMD1)')
cmd2 = take('vdenc_cmd2', 'cmd2.Values5  |= hevc_vdenc_cmd2_dw5', 'if (pic_type == 0)')
tile = take('vdenc_tile_slice_state', 'uint32_t qp_idx =', 'anv_batch_emit(')
fields = take('vdenc_tile_slice_state', 'til.NumParEngine =', '\n   }')
assert 'v[31]' in cmd1 and 'cmd2.Values54' in cmd2 and 'til.TileSliceParam20' in fields
Path('hevc-state.inc').write_text(f'''
static void hevc_costs(struct GFX125_VDENC_CMD1 *out, unsigned cmd1_qp, bool is_intra) {{
   {cmd1.strip()}
   memcpy(out->Values, v, sizeof v);
}}

static void hevc_tuning(struct GFX125_VDENC_CMD2 *out, unsigned pic_type) {{
   struct GFX125_VDENC_CMD2 cmd2 = *out;
   const unsigned target_usage=4, low_delay=1, num_l0_is0=1;
   {cmd2.strip()}
   *out = cmd2;
}}

static void hevc_tile(struct GFX125_VDENC_HEVC_VP9_TILE_SLICE_STATE *out,
                      unsigned slice_qp, unsigned width_in_pix, unsigned height_in_pix) {{
   {tile.strip()}
   struct GFX125_VDENC_HEVC_VP9_TILE_SLICE_STATE til = *out;
   {fields.strip()}
   *out = til;
}}
''')
