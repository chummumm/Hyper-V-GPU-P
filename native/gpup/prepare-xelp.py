#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract Gen12 VDEnc costs and tuning from the exact Mesa build input."""
from pathlib import Path
import sys

src = (Path(sys.argv[1]) / 'src/intel/vulkan/genX_cmd_video_enc.c').read_text()


def take(fn, start, end):
    part = src.split('\nanv_' + fn + '(', 1)[1].split('\nstatic ', 1)[0]
    i = part.index(start)
    return part[i:part.index(end, i)]


# The VA path uses a fixed 8x8 transform, a single progressive slice and at
# most one past reference. Keep the same QP-indexed ANV costs as LP AVC.
qpt = take('h264_emit_vdenc_const_qpt_state', 'for (uint32_t i = 0; i < 27;',
           'if (!pps->flags.transform_8x8_mode_flag)')
image = take('h264_emit_vdenc_img_state', 'vdenc_img.IntraSADMeasureAdjustment',
             'vdenc_img.Transform8x8 =')
modes = take('h264_emit_vdenc_img_state', 'vdenc_img.Mode0Cost = mode_cost', '\n   }')
assert 'SICForwardTransformCoeffThresholdMatrix46' in qpt
assert 'vdenc_img.MVCost.MV7Cost' in image and 'mode_cost[11]' in modes
Path('avc-lp.inc').write_text(f'''
static void lp_qpt(struct GENX(VDENC_CONST_QPT_STATE) *out, bool key) {{
   struct GENX(VDENC_CONST_QPT_STATE) qpt = *out;
   for (unsigned i = 0; i < 42; ++i)
      qpt.QPLambdaArrayIndex[i] = key ? vdenc_const_qp_lambda[i] : vdenc_const_qp_lambda_p[i];
   if (!key) {{
      {qpt.strip()}
   }}
   *out = qpt;
}}

static void lp_avc_image(struct GENX(VDENC_IMG_STATE) *out, const struct gpup_encoder *e, bool key) {{
   struct GENX(VDENC_IMG_STATE) vdenc_img = *out;
   if (key) {{
      {image.strip()}
   vdenc_img.Transform8x8 = true;
   vdenc_img.VDEncExtendedPAK_OBJ_CMDEnable = true;
   vdenc_img.PictureWidth = e->w / 16;
   vdenc_img.ForwardTransformSkipCheckEnable = true;
   vdenc_img.BlockBasedSkipEnable = true;
   vdenc_img.PictureHeight = vdenc_img.SliceMBHeight = (e->h + 15)/16 - 1;
   vdenc_img.PictureType = vdenc_img.HMERef1Disable = !key;
   vdenc_img.QpPrimeY = e->qp;
   vdenc_img.MaxVerticalMVRange = 2048;
   uint8_t mode_cost[12] = {{0}};
   for (unsigned i = 0; i <= (key ? 3u : 10u); ++i) {{
      if (i == 9) continue;
      unsigned limit = (i && i < 5) || i == 8 ? 0x8f : 0x6f;
      mode_cost[i] = map_44_lut_value(vdenc_mode_const[!key][i][e->qp], limit);
   }}
   {modes.strip()}
   *out = vdenc_img;
}}
''')

cmd1 = take('h265_emit_vdenc_cmd1', 'cmd1.Values[0] = 0x5030200;', '\n   }\n#endif')
cmd1 = cmd1.replace('CLAMP(anv_h265_slice_qp(cmd, enc_info, 0), 10, 51)', 'frame_qp')
cmd1 = cmd1.replace('anv_vdenc_h265_picture_type(frame_info->pStdPictureInfo->pic_type) == 0', 'key')
cmd2 = take('h265_emit_vdenc_cmd2', 'cmd2.Values2  = hevc_vdenc_cmd2_dw2_gen12', 'bool is_inter')
sad = take('h265_emit_vdenc_cmd2', 'cmd2.Values26 = hevc_sad_qp_lambda_tbl', '#endif')
sad = sad.replace('tbl_idx', 'pic_type').replace('CLAMP(frame_qp, 10, 51)', 'frame_qp')
assert 'cmd1.Values[29]' in cmd1 and 'cmd2.Values35' in cmd2 and 'sad_lambda_i_gen12' in sad
Path('hevc-lp.inc').write_text(f'''
static void hevc_costs(struct GENX(VDENC_CMD1) *out, unsigned frame_qp, bool key) {{
   struct GENX(VDENC_CMD1) cmd1 = *out;
   {cmd1.strip()}
   *out = cmd1;
}}
static void hevc_tuning(struct GENX(VDENC_CMD2) *out, unsigned pic_type, unsigned frame_qp) {{
   struct GENX(VDENC_CMD2) cmd2 = *out;
   const unsigned target_usage = 4, round_intra = 10, round_inter = 4;
   {cmd2.strip()}
   cmd2.Values7 |= 0x80000;
   if (pic_type) {{
      cmd2.Values8 = 0;
      cmd2.Values9 &= 0xffff0000;
   }}
   {sad.strip()}
   *out = cmd2;
}}
''')
