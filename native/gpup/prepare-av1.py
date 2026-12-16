#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Pack the pinned Mesa GFX125 AV1 tuning tables. See MESA-NOTICES.txt."""
from pathlib import Path
import sys

src = (Path(sys.argv[1]) / 'src/intel/vulkan/genX_cmd_video_enc.c').read_text()

def take(fn, start, end):
    section = src.split('anv_av1_emit_' + fn + '(', 1)[1].split('\nstatic ', 1)[0]
    i = section.index(start)
    return section[i:section.index(end, i)]

if (Path(sys.argv[1]) / 'VERSION').read_text().strip() == '26.3.2':
    # In 26.3 the three blocks are still inline in the AV1 encode path.
    av1 = src[src.index('pic.IntraFrameWidthinPixelMinus1'):]
    start = av1.index('uint16_t param0 = av1_vdenc_cmd1_par0')
    cost = av1[start:av1.index('anv_batch_emit(', start)].replace('low_delay ?', 'true ?')
    start = av1.index('cmd2.POCNumberForRefid0InL0', start)
    end = 'cmd2.AV1L1RefID3 = 1;'
    control = av1[start:av1.index(end, start) + len(end)]
    for name in ('poc_l0', 'poc_l1', 'num_ref_l0', 'num_ref_l1',
                 'frame_idx_l0', 'frame_idx_l1', 'low_delay'):
        control = control.replace(name, 'lists.' + name)
    size = av1[:av1.index('pic.ReferenceFrameSide = ref_frame_side;')]
else:
    cost = take('vdenc_cmd1', 'uint16_t param0 = av1_vdenc_cmd1_par0', 'if (!batch)')
    cost = cost.replace('lists.low_delay', 'true')
    # No rolling intra refresh. Keep the single-reference CQP state on either side.
    control = take('vdenc_cmd2', 'cmd2.POCNumberForRefid0InL0', 'if (!is_intra && picture_type == 1)')
    control += take('vdenc_cmd2', 'cmd2.QpPrimeYDc =', '\n   }')
    size = take('avp_pic_state', 'pic.IntraFrameWidthinPixelMinus1', 'pic.ReferenceFrameSide = ref_frame_side;')
control = control.replace('pic_info->frame_type', '1u')
# Arrow Lake uses Intel's Xe_LPM_plus tables. InitArlMediaWa does not
# select Wa_22011549751 (force a key frame to the P picture type).
assert control.count('wa_549751 = 1') == 1
control = control.replace('wa_549751 = 1', 'wa_549751 = 0')
assert 'v[29]' in cost and 'cmd2.AV1L1RefID3' in control and 'HorizontalScaleFactorForALTREF' in size
Path('av1-state.inc').write_text(f'''
static void av1_costs(struct GFX125_VDENC_CMD1 *out, unsigned base_q_idx, bool is_intra) {{
   {cost.strip()}
   memcpy(out->Values, v, sizeof v);
}}

static void av1_tuning(struct GFX125_VDENC_CMD2 *out, unsigned base_q_idx, bool is_intra,
                       unsigned previous_slot, bool golden) {{
   struct GFX125_VDENC_CMD2 cmd2 = *out;
   const unsigned qp_prime_y_dc = base_q_idx, reference_select = 0;
   struct {{
      bool low_delay;
      unsigned num_ref_l0, num_ref_l1, frame_idx_l0[3], frame_idx_l1;
      int poc_l0[4], poc_l1[4];
   }} lists = {{.low_delay=true, .poc_l0={{1,2,3,4}}, .poc_l1={{-1,-2,-3,-4}}}};
   if (is_intra) {{
      lists.poc_l0[0] = lists.poc_l0[1] = lists.poc_l0[2] = lists.poc_l1[0] = 0;
   }} else {{
      lists.num_ref_l0 = golden ? 2 : 1;
      lists.frame_idx_l0[0] = previous_slot;
      lists.frame_idx_l0[1] = golden ? !previous_slot : 7;
      lists.frame_idx_l0[2] = lists.frame_idx_l1 = 7;
   }}
   {control.strip()}
   if (golden) cmd2.AV1L0RefID1 = 4;
   // TU4, low delay. Xe_LPM_plus key frame settings, DW9 and DW53
   // differ from Xe_HPM even without the workaround.
   if (is_intra) {{
      cmd2.Values9 = 0x00630000;
      cmd2.Values54 = 0xff000000;
   }}
   *out = cmd2;
}}

static void av1_same_size_refs(struct GFX125_AVP_PIC_STATE *out,
                               unsigned frame_width, unsigned frame_height) {{
   struct GFX125_AVP_PIC_STATE pic = *out;
   {size.strip()}
   *out = pic;
}}
''')
