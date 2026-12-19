// SPDX-License-Identifier: MIT
// VVCP_PIC_STATE from Intel media-driver 25.2.3, Xe2_LPM and Xe3_LPM.
// See VVC-NOTICES.txt. Keep VA names distinct from the HW bit layout.
#pragma once
static void vvc_picture(uint32_t *dw, const struct vvc_frame *f) {
   const VAPictureParameterBufferVVC *p = f->pic;
   const __typeof__(p->sps_flags.bits) sps = p->sps_flags.bits;
   const __typeof__(p->pps_flags.bits) pps = p->pps_flags.bits;
   const __typeof__(p->ph_flags.bits) ph = p->ph_flags.bits;
   unsigned candidates = 6 - p->sps_six_minus_max_num_merge_cand;
   unsigned gpm = !sps.sps_gpm_enabled_flag ? 0 :
      candidates >= 3 ? candidates - p->sps_max_num_merge_cand_minus_max_num_gpm_cand :
      candidates == 2 ? 2 : 0;
   bool boundaries = sps.sps_virtual_boundaries_enabled_flag &&
                     (sps.sps_virtual_boundaries_present_flag || ph.ph_virtual_boundaries_present_flag);
   bool db = pps.pps_deblocking_filter_override_enabled_flag ?
             pps.pps_dbf_info_in_ph_flag && ph.ph_deblocking_filter_disabled_flag :
             pps.pps_deblocking_filter_disabled_flag;
   dw[1] = vvc_field(sps.sps_subpic_info_present_flag, 0, 1) |
           vvc_field(sps.sps_independent_subpics_flag, 1, 1) |
           vvc_field(sps.sps_subpic_same_size_flag, 2, 1) |
           vvc_field(sps.sps_entropy_coding_sync_enabled_flag, 3, 1) |
           vvc_field(sps.sps_qtbtt_dual_tree_intra_flag, 4, 1) |
           vvc_field(sps.sps_max_luma_transform_size_64_flag, 5, 1) |
           vvc_field(sps.sps_transform_skip_enabled_flag, 6, 1) |
           vvc_field(sps.sps_bdpcm_enabled_flag, 7, 1) |
           vvc_field(sps.sps_mts_enabled_flag, 8, 1) |
           vvc_field(sps.sps_explicit_mts_intra_enabled_flag, 9, 1) |
           vvc_field(sps.sps_explicit_mts_inter_enabled_flag, 10, 1) |
           vvc_field(sps.sps_lfnst_enabled_flag, 11, 1) |
           vvc_field(sps.sps_joint_cbcr_enabled_flag, 12, 1) |
           vvc_field(sps.sps_same_qp_table_for_chroma_flag, 13, 1) |
           vvc_field(!sps.sps_lmcs_enabled_flag || !ph.ph_lmcs_enabled_flag, 15, 1) |
           vvc_field(db, 16, 1) |
           vvc_field(!sps.sps_sao_enabled_flag || (pps.pps_sao_info_in_ph_flag && !ph.ph_sao_luma_enabled_flag), 17, 1) |
           vvc_field(!sps.sps_sao_enabled_flag || (pps.pps_sao_info_in_ph_flag && !ph.ph_sao_chroma_enabled_flag), 18, 1) |
           vvc_field(!sps.sps_alf_enabled_flag || (pps.pps_alf_info_in_ph_flag && !ph.ph_alf_enabled_flag), 19, 1) |
           vvc_field(!sps.sps_alf_enabled_flag || (pps.pps_alf_info_in_ph_flag && !ph.ph_alf_cb_enabled_flag), 20, 1) |
           vvc_field(!sps.sps_alf_enabled_flag || (pps.pps_alf_info_in_ph_flag && !ph.ph_alf_cr_enabled_flag), 21, 1) |
           vvc_field(!sps.sps_ccalf_enabled_flag || (pps.pps_alf_info_in_ph_flag && !ph.ph_alf_cc_cb_enabled_flag), 22, 1) |
           vvc_field(!sps.sps_ccalf_enabled_flag || (pps.pps_alf_info_in_ph_flag && !ph.ph_alf_cc_cr_enabled_flag), 23, 1) |
           vvc_field(f->ns == 1, 24, 1);
   dw[2] = vvc_field(sps.sps_sbtmvp_enabled_flag, 0, 1) |
           vvc_field(sps.sps_amvr_enabled_flag, 1, 1) |
           vvc_field(sps.sps_smvd_enabled_flag, 2, 1) |
           vvc_field(sps.sps_mmvd_enabled_flag, 3, 1) |
           vvc_field(sps.sps_sbt_enabled_flag, 4, 1) |
           vvc_field(sps.sps_affine_enabled_flag, 5, 1) |
           vvc_field(sps.sps_6param_affine_enabled_flag, 6, 1) |
           vvc_field(sps.sps_affine_amvr_enabled_flag, 7, 1) |
           vvc_field(sps.sps_bcw_enabled_flag, 8, 1) |
           vvc_field(sps.sps_ciip_enabled_flag, 9, 1) |
           vvc_field(sps.sps_gpm_enabled_flag, 10, 1) |
           vvc_field(sps.sps_isp_enabled_flag, 11, 1) |
           vvc_field(sps.sps_mrl_enabled_flag, 12, 1) |
           vvc_field(sps.sps_mip_enabled_flag, 13, 1) |
           vvc_field(sps.sps_cclm_enabled_flag, 14, 1) |
           vvc_field(sps.sps_chroma_horizontal_collocated_flag, 15, 1) |
           vvc_field(sps.sps_chroma_vertical_collocated_flag, 16, 1) |
           vvc_field(1, 17, 1) |
           vvc_field(sps.sps_palette_enabled_flag, 24, 1) |
           vvc_field(sps.sps_act_enabled_flag, 25, 1) |
           vvc_field(sps.sps_ibc_enabled_flag, 26, 1) |
           vvc_field(sps.sps_ladf_enabled_flag, 27, 1) |
           vvc_field(sps.sps_scaling_matrix_for_lfnst_disabled_flag, 28, 1) |
           vvc_field(sps.sps_scaling_matrix_for_alternative_colour_space_disabled_flag, 29, 1) |
           vvc_field(sps.sps_scaling_matrix_designated_colour_space_flag, 30, 1);
   dw[3] = vvc_field(pps.pps_loop_filter_across_tiles_enabled_flag, 0, 1) |
           vvc_field(pps.pps_rect_slice_flag, 1, 1) |
           vvc_field(pps.pps_single_slice_per_subpic_flag, 2, 1) |
           vvc_field(pps.pps_loop_filter_across_slices_enabled_flag, 3, 1) |
           vvc_field(pps.pps_weighted_pred_flag, 4, 1) |
           vvc_field(pps.pps_weighted_bipred_flag, 5, 1) |
           vvc_field(pps.pps_ref_wraparound_enabled_flag, 6, 1) |
           vvc_field(pps.pps_cu_qp_delta_enabled_flag, 7, 1) |
           vvc_field(boundaries, 22, 1) |
           vvc_field(ph.ph_non_ref_pic_flag, 23, 1) |
           vvc_field(ph.ph_chroma_residual_scale_flag, 24, 1) |
           vvc_field(ph.ph_temporal_mvp_enabled_flag, 25, 1) |
           vvc_field(ph.ph_mmvd_fullpel_only_flag, 26, 1) |
           vvc_field(ph.ph_mvd_l1_zero_flag, 27, 1) |
           vvc_field(ph.ph_bdof_disabled_flag, 28, 1) |
           vvc_field(ph.ph_dmvr_disabled_flag, 29, 1) |
           vvc_field(ph.ph_prof_disabled_flag, 30, 1) |
           vvc_field(ph.ph_joint_cbcr_sign_flag, 31, 1);
   dw[4] = vvc_field(p->sps_chroma_format_idc, 0, 4) |
           vvc_field(p->sps_log2_ctu_size_minus5, 4, 4) |
           vvc_field(p->sps_bitdepth_minus8, 8, 4) |
           vvc_field(p->sps_log2_min_luma_coding_block_size_minus2, 12, 4) |
           vvc_field(p->sps_num_subpics_minus1, 16, 16);
   dw[5] = vvc_field(p->sps_log2_transform_skip_max_size_minus2, 0, 4) |
           vvc_field(p->sps_six_minus_max_num_merge_cand, 4, 4) |
           vvc_field(p->sps_five_minus_max_num_subblock_merge_cand, 8, 4) |
           vvc_field(gpm, 12, 4) |
           vvc_field(p->sps_log2_parallel_merge_level_minus2, 16, 4) |
           vvc_field(p->sps_min_qp_prime_ts, 20, 4) |
           vvc_field(p->sps_six_minus_max_num_ibc_merge_cand, 24, 4);
   dw[6] = vvc_field(p->sps_ladf_qp_offset[0], 0, 8) |
           vvc_field(p->sps_ladf_qp_offset[1], 8, 8) |
           vvc_field(p->sps_ladf_qp_offset[2], 16, 8) |
           vvc_field(p->sps_ladf_qp_offset[3], 24, 8);
   dw[7] = vvc_field(p->sps_ladf_delta_threshold_minus1[0], 0, 12) |
           vvc_field(p->sps_ladf_delta_threshold_minus1[1], 12, 12) |
           vvc_field(p->sps_ladf_lowest_interval_qp_offset, 24, 8);
   dw[8] = vvc_field(p->sps_ladf_delta_threshold_minus1[2], 0, 12) |
           vvc_field(p->sps_ladf_delta_threshold_minus1[3], 12, 12) |
           vvc_field(p->sps_num_ladf_intervals_minus2, 30, 2);
   dw[9] = vvc_field(p->pps_pic_width_in_luma_samples, 0, 16) |
           vvc_field(p->pps_pic_height_in_luma_samples, 16, 16);
   dw[10] = vvc_field(p->pps_scaling_win_left_offset, 0, 20);
   dw[11] = vvc_field(p->pps_scaling_win_right_offset, 0, 20);
   dw[12] = vvc_field(p->pps_scaling_win_top_offset, 0, 20);
   dw[13] = vvc_field(p->pps_scaling_win_bottom_offset, 0, 20);
   dw[14] = vvc_field(f->ny - 1, 0, 12) |
            vvc_field(f->nx - 1, 16, 12);
   dw[15] = vvc_field(p->pps_cb_qp_offset, 0, 8) |
            vvc_field(p->pps_cr_qp_offset, 8, 8) |
            vvc_field(p->pps_joint_cbcr_qp_offset_value, 16, 8) |
            vvc_field(p->pps_chroma_qp_offset_list_len_minus1, 24, 4);
   dw[16] = vvc_field(p->pps_cb_qp_offset_list[0], 0, 8) |
            vvc_field(p->pps_cb_qp_offset_list[1], 8, 8) |
            vvc_field(p->pps_cb_qp_offset_list[2], 16, 8) |
            vvc_field(p->pps_cb_qp_offset_list[3], 24, 8);
   dw[17] = vvc_field(p->pps_cb_qp_offset_list[4], 0, 8) |
            vvc_field(p->pps_cb_qp_offset_list[5], 8, 8) |
            vvc_field(p->pps_pic_width_minus_wraparound_offset, 16, 16);
   dw[18] = vvc_field(p->pps_cr_qp_offset_list[0], 0, 8) |
            vvc_field(p->pps_cr_qp_offset_list[1], 8, 8) |
            vvc_field(p->pps_cr_qp_offset_list[2], 16, 8) |
            vvc_field(p->pps_cr_qp_offset_list[3], 24, 8);
   dw[19] = vvc_field(p->pps_cr_qp_offset_list[4], 0, 8) |
            vvc_field(p->pps_cr_qp_offset_list[5], 8, 8);
   dw[20] = vvc_field(p->pps_joint_cbcr_qp_offset_list[0], 0, 8) |
            vvc_field(p->pps_joint_cbcr_qp_offset_list[1], 8, 8) |
            vvc_field(p->pps_joint_cbcr_qp_offset_list[2], 16, 8) |
            vvc_field(p->pps_joint_cbcr_qp_offset_list[3], 24, 8);
   dw[21] = vvc_field(p->pps_joint_cbcr_qp_offset_list[4], 0, 8) |
            vvc_field(p->pps_joint_cbcr_qp_offset_list[5], 8, 8);
   dw[22] = vvc_field(p->NumVerVirtualBoundaries, 0, 4) |
            vvc_field(p->NumHorVirtualBoundaries, 4, 4) |
            vvc_field(p->ph_log2_diff_min_qt_min_cb_intra_slice_luma, 8, 4) |
            vvc_field(p->ph_max_mtt_hierarchy_depth_intra_slice_luma, 12, 4) |
            vvc_field(p->ph_log2_diff_max_bt_min_qt_intra_slice_luma, 16, 4) |
            vvc_field(p->ph_log2_diff_max_tt_min_qt_intra_slice_luma, 20, 4) |
            vvc_field(p->ph_log2_diff_min_qt_min_cb_intra_slice_chroma, 24, 4) |
            vvc_field(p->ph_max_mtt_hierarchy_depth_intra_slice_chroma, 28, 4);
   dw[23] = vvc_field((p->VirtualBoundaryPosX[0] / 8 ? p->VirtualBoundaryPosX[0] / 8 - 1 : 0), 0, 13) |
            vvc_field((p->VirtualBoundaryPosY[0] / 8 ? p->VirtualBoundaryPosY[0] / 8 - 1 : 0), 16, 13);
   dw[24] = vvc_field((p->VirtualBoundaryPosX[1] / 8 ? p->VirtualBoundaryPosX[1] / 8 - 1 : 0), 0, 13) |
            vvc_field((p->VirtualBoundaryPosY[1] / 8 ? p->VirtualBoundaryPosY[1] / 8 - 1 : 0), 16, 13);
   dw[25] = vvc_field((p->VirtualBoundaryPosX[2] / 8 ? p->VirtualBoundaryPosX[2] / 8 - 1 : 0), 0, 13) |
            vvc_field((p->VirtualBoundaryPosY[2] / 8 ? p->VirtualBoundaryPosY[2] / 8 - 1 : 0), 16, 13);
   dw[26] = vvc_field(p->ph_log2_diff_max_bt_min_qt_intra_slice_chroma, 0, 4) |
            vvc_field(p->ph_log2_diff_max_tt_min_qt_intra_slice_chroma, 4, 4) |
            vvc_field(p->ph_cu_qp_delta_subdiv_intra_slice, 8, 8) |
            vvc_field(p->ph_cu_chroma_qp_offset_subdiv_intra_slice, 16, 8) |
            vvc_field(p->ph_log2_diff_min_qt_min_cb_inter_slice, 24, 4) |
            vvc_field(p->ph_max_mtt_hierarchy_depth_inter_slice, 28, 4);
   dw[27] = vvc_field(p->ph_log2_diff_max_bt_min_qt_inter_slice, 0, 4) |
            vvc_field(p->ph_log2_diff_max_tt_min_qt_inter_slice, 4, 4) |
            vvc_field(p->ph_cu_qp_delta_subdiv_inter_slice, 8, 8) |
            vvc_field(p->ph_cu_chroma_qp_offset_subdiv_inter_slice, 16, 8);
   dw[28] = vvc_field(f->aps->alf_mask, 0, 8);

   for (unsigned i = 0; i < 8; ++i) {
      if (!(f->aps->alf_mask & (1u<<i))) continue;
      const VAAlfDataVVC *a = &f->aps->alf[i];
      unsigned entry = (a->alf_flags.value & 63) |
                       (a->alf_luma_num_filters_signalled_minus1 << 8) |
                       (a->alf_chroma_num_alt_filters_minus1 << 13);
      dw[29 + i/2] |= entry << (16 * (i%2));
   }
}
