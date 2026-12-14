/*
 * vsp_h264_parse.h - Lector de cabeceras H.264 (SPS, PPS, cabecera de slice). Proyecto WINSOC.
 * Escrito desde la norma ITU-T H.264 (7.3.2.1, 7.3.2.2, 7.3.3). C99 sin libc: apto para kernel.
 * Los bits se cuentan sobre el RBSP (sin bytes 00 00 03), igual que los consume el BSM del VSP.
 */
#ifndef VSP_H264_PARSE_H
#define VSP_H264_PARSE_H
#include <stdint.h>

#define VSP_ERR_OK          0
#define VSP_ERR_DATOS      -1   /* NAL cortada o valor fuera de rango */
#define VSP_ERR_NO_SOPORTA -2   /* entrelazado, slice groups (FMO), 4:2:2/4:4:4, >8 bits, SP/SI */
#define VSP_ERR_FALTA_PS   -3   /* el slice usa un SPS/PPS que no ha llegado */

typedef struct {
    uint8_t  valido, id, profile_idc, chroma_format_idc, frame_mbs_only, mbaff, direct_8x8;
    uint8_t  log2_max_frame_num, poc_type, log2_max_poc_lsb, delta_pic_order_always_zero;
    uint8_t  max_num_ref_frames, gaps_allowed, scaling_present, num_ref_frames_in_poc_cycle;
    int32_t  offset_for_non_ref_pic, offset_for_top_to_bottom, offset_for_ref_frame[255];
    uint16_t width_mbs, height_map_units;
    uint16_t crop_left, crop_right, crop_top, crop_bottom;   /* en pixeles */
    uint8_t  scaling4x4[6][16], scaling8x8[2][64];           /* orden zigzag, ya resueltas */
} VspSps;

typedef struct {
    uint8_t  valido, id, sps_id, cabac, bottom_field_pic_order, num_ref_l0_default, num_ref_l1_default;
    uint8_t  weighted_pred, weighted_bipred_idc, deblocking_control, constrained_intra, redundant_pic_cnt_present;
    uint8_t  transform_8x8, scaling_present;
    int8_t   pic_init_qp_minus26, pic_init_qs_minus26, chroma_qp_offset, second_chroma_qp_offset;
    uint8_t  scaling4x4[6][16], scaling8x8[2][64];           /* zigzag, ya resueltas (respaldo SPS/defecto) */
} VspPps;

typedef struct { uint8_t idc; uint32_t valor; } VspModLista;      /* modification_of_pic_nums_idc + argumento */
typedef struct { uint8_t op; uint32_t a, b; } VspMmco;            /* a: difference_of_pic_nums_minus1 / long_term_pic_num / max_lt_idx_plus1, b: long_term_frame_idx */

typedef struct {
    uint8_t  nal_unit_type, nal_ref_idc, idr, slice_type;    /* slice_type % 5: 0 P, 1 B, 2 I */
    uint8_t  pps_id, direct_spatial, num_ref_override, num_ref_l0, num_ref_l1;
    uint8_t  cabac_init_idc, disable_deblock, long_term_reference, adaptive_marking, no_output_of_prior_pics;
    int8_t   slice_qp_delta, alpha_div2, beta_div2;
    uint32_t first_mb, frame_num, idr_pic_id, poc_lsb;
    int32_t  delta_poc_bottom, delta_poc[2];
    uint8_t  nmod[2]; VspModLista mod[2][33];
    uint8_t  nmmco; VspMmco mmco[66];
    uint8_t  luma_denom, chroma_denom;
    int16_t  w[2][32][3], o[2][32][3];                       /* pesos ya con valores por defecto */
    uint32_t bits_cabecera;                                  /* bits RBSP desde el inicio de la NAL hasta el fin de la cabecera */
} VspSlice;

typedef struct { VspSps sps[32]; VspPps pps[256]; } VspParamSets;

/* nal: bytes despues del start code (con bytes de prevencion). Devuelve VSP_ERR_*.
 * Para SPS/PPS guarda en ps; para slices (1, 5) llena sl. Otros tipos: VSP_ERR_OK sin hacer nada. */
int vsp_h264_parse_nal(VspParamSets *ps, const uint8_t *nal, uint32_t len, VspSlice *sl);
/* largo RBSP (sin bytes 00 00 03) de una NAL: lo que va en 0x1034 */
uint32_t vsp_h264_largo_rbsp(const uint8_t *nal, uint32_t len);

#endif
