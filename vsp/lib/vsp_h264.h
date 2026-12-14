/*
 * vsp_h264.h - Programador de registros del VSP (Unisoc T618 / SHARKL5Pro) para H.264.
 * Proyecto WINSOC. Escrito desde cero a partir de la norma ITU-T H.264 y de la ingenieria
 * inversa documentada en D:\ProyectLonU\vsp\MAPA_REGISTROS_H264.md. Sin codigo de Samsung/Unisoc.
 *
 * Entrada: parametros ya parseados (equivalentes a DXVA_PicParams_H264 + DXVA_Slice_H264_Long).
 * Salida: lista ordenada de escrituras (offset dentro del VSP, valor). El driver de kernel solo
 * tiene que aplicarlas sobre 0x20500000 y lanzar el GO.
 *
 * C99 sin libc: apto para driver de kernel (KMDF) en Windows ARM64.
 */
#ifndef VSP_H264_H
#define VSP_H264_H
#include <stdint.h>

#define VSP_SLICE_I 0
#define VSP_SLICE_P 1
#define VSP_SLICE_B 2

typedef struct {
    /* SPS */
    uint16_t width_mbs;              /* pic_width_in_mbs_minus1 + 1 */
    uint16_t height_map_units;       /* pic_height_in_map_units_minus1 + 1 */
    uint8_t  frame_mbs_only;
    uint8_t  mbaff;                  /* mb_adaptive_frame_field_flag */
    uint8_t  seq_scaling_present;
    /* PPS */
    uint8_t  cabac;                  /* entropy_coding_mode_flag */
    uint8_t  transform_8x8;
    uint8_t  weighted_pred;
    uint8_t  weighted_bipred_idc;
    uint8_t  pic_scaling_present;
    int8_t   pic_init_qp_minus26;
    int8_t   chroma_qp_offset;
    int8_t   second_chroma_qp_offset;
    uint8_t  num_ref_l0_default;     /* num_ref_idx_l0_default_active_minus1 + 1 */
    uint8_t  num_ref_l1_default;
    /* matrices de escalado ya resueltas (con reglas de respaldo de la norma), en orden RASTER */
    uint8_t  scaling4x4[6][16];      /* 0..2 intra Y/Cb/Cr, 3..5 inter */
    uint8_t  scaling8x8[2][64];      /* 0 intra, 1 inter */
    /* cuadro actual */
    int32_t  poc_top, poc_bottom;
    uint32_t dst_y, dst_uv;          /* direcciones IOVA del cuadro destino (NV12) */
    uint32_t dst_mv;                 /* buffer de vectores / colocated de este cuadro */
} VspH264Pic;

typedef struct {
    uint32_t y, uv, mv;              /* IOVA de la referencia */
    int32_t  poc;
    uint8_t  id;                     /* identificador unico de imagen 0..31 (indice de superficie DXVA) */
} VspH264Ref;

typedef struct {
    uint8_t  type;                   /* VSP_SLICE_I / P / B */
    uint32_t first_mb;               /* first_mb_in_slice */
    int8_t   qp_delta;               /* slice_qp_delta */
    uint8_t  disable_deblock;        /* disable_deblocking_filter_idc */
    int8_t   alpha_div2, beta_div2;  /* slice_alpha_c0_offset_div2, slice_beta_offset_div2 */
    uint8_t  direct_spatial;
    uint8_t  cabac_init_idc;
    uint8_t  num_ref_l0, num_ref_l1; /* activas en este slice (ya con override) */
    VspH264Ref ref[2][32];           /* RefPicList0 / RefPicList1 */
    /* pesos explicitos (ya con valores por defecto cuando el flag es 0) */
    uint8_t  luma_denom, chroma_denom;
    int16_t  w[2][32][3];            /* Y, Cb, Cr */
    int16_t  o[2][32][3];
    /* datos del slice */
    uint32_t stream_iova;            /* IOVA del buffer de bitstream */
    uint32_t data_len;               /* bytes del slice */
} VspH264Slice;

#define VSP_MAX_ESCRITURAS 1400
typedef struct {
    uint32_t n;
    uint16_t off[VSP_MAX_ESCRITURAS];   /* offset dentro del VSP (0x0000..0x3FFF) */
    uint32_t val[VSP_MAX_ESCRITURAS];
} VspEscrituras;

/* Calcula todas las escrituras de un slice (parametros, tablas, referencias, pesos, contextos).
 * No incluye la secuencia de arranque (ver vsp_h264_go). */
void vsp_h264_slice(const VspH264Pic *pic, const VspH264Slice *sl, VspEscrituras *out, int primera_vez);
/* Lector de bits (BSM): NAL en buf_iova+off_nal (despues del start code), salta bits_cabecera bits. Llamar ANTES de vsp_h264_slice. */
void vsp_h264_bsm(VspEscrituras *out, uint32_t buf_iova, uint32_t off_nal, uint32_t len_nal, uint32_t bits_cabecera);
/* Secuencia de arranque del slice (despues de vsp_h264_slice). */
void vsp_h264_go(VspEscrituras *out);
/* Contextos CABAC (454 valores) - expuesto para pruebas. */
void vsp_h264_cabac_ctx(int es_I, int idc, int qp, uint8_t out[454]);

#endif
