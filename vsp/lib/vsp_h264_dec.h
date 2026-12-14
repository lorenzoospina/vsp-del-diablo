/*
 * vsp_h264_dec.h - "Cerebro" del decodificador H.264 para el VSP (Proyecto WINSOC). C99 sin libc.
 * Une el lector de cabeceras (vsp_h264_parse) con el programador de registros (vsp_h264):
 * POC (tipo 0 y 2), DPB (ventana deslizante + MMCO), listas de referencia (+ reordenamiento), pesos, pool de buffers.
 * Traduccion directa de armar_h264.py (validado en la tablet).
 */
#ifndef VSP_H264_DEC_H
#define VSP_H264_DEC_H
#include "vsp_h264.h"
#include "vsp_h264_parse.h"

#define VSP_MAX_SLOTS 18                 /* max_num_ref_frames (<=16) + 2 */

typedef struct {
    uint32_t y, uv, mv[3];               /* IOVA: cuadro NV12 y 3 buffers de info de MB (uno por slice, rotando) */
} VspSlotDir;

typedef struct {
    uint8_t  en_dpb, largo, lt_idx;
    uint32_t frame_num;
    int32_t  poc, top, bot, poc_msb, poc_lsb;
} VspPic;

typedef struct {
    int      listo;                      /* 1: este trabajo termina un cuadro */
    uint32_t slot;                       /* slot del cuadro terminado */
    int32_t  poc;                        /* para ordenar la salida */
} VspCuadroListo;

typedef struct {
    VspParamSets ps;
    /* buffers: los pone quien llama (driver/MFT) con vsp_h264_dec_buffers() */
    uint32_t nslots, tam_y, tam_mv, ancho_mbs, alto_mbs;
    VspSlotDir dir[VSP_MAX_SLOTS];
    VspPic   pic[VSP_MAX_SLOTS];
    uint8_t  dpb[VSP_MAX_SLOTS], ndpb;   /* slots que son referencia */
    uint8_t  libre[VSP_MAX_SLOTS];
    /* estado del cuadro actual */
    int      hay_actual; uint32_t actual, nslice; VspSlice sl_actual;
    int32_t  prev_poc_msb, prev_poc_lsb; uint32_t prev_frame_num, frame_num_offset;
    int      primera_vez;
    VspSlice sl; VspH264Pic p; VspH264Slice s;   /* trabajo (grandes: no en la pila del kernel) */
} VspH264Dec;

void vsp_h264_dec_init(VspH264Dec *d);
/* Direcciones de los slots (n <= VSP_MAX_SLOTS). */
void vsp_h264_dec_buffers(VspH264Dec *d, uint32_t n, const VspSlotDir *dirs, uint32_t ancho_mbs, uint32_t alto_mbs);
/* Procesa una NAL. Si es un slice, deja en *out las escrituras del trabajo (la NAL debe copiarse a stream_iova
 * como 00 00 00 01 + NAL). *listo informa si ANTES de este trabajo termino un cuadro (el anterior).
 * Devuelve VSP_ERR_* ; 1 si genero un trabajo, 0 si no (SPS/PPS/SEI...). */
int  vsp_h264_dec_nal(VspH264Dec *d, const uint8_t *nal, uint32_t len, uint32_t stream_iova, VspEscrituras *out, VspCuadroListo *listo);
/* Fin del video (o antes de saltar): cierra el ultimo cuadro. */
void vsp_h264_dec_fin(VspH264Dec *d, VspCuadroListo *listo);

#endif
