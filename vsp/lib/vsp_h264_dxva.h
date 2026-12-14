/*
 * vsp_h264_dxva.h - Puente DXVA (D3D11 Video) -> VSP para H.264. Proyecto WINSOC.
 * La app (Chrome, Edge, mpv...) maneja el DPB y manda DXVA_PicParams_H264 + los slices; aqui se arman
 * SPS/PPS desde los PicParams, se lee la cabecera de cada slice (vsp_h264_parse), se construyen las listas
 * de referencia (8.2.4) desde el DPB de la app y se generan las escrituras de registros del VSP.
 * C99 sin libc: sirve en el UMD y en el kernel.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef VSP_H264_DXVA_H
#define VSP_H264_DXVA_H
#include <stdint.h>
#include "vsp_h264.h"
#include "vsp_h264_parse.h"
#include "vsp_h264_dec.h"          /* VspSlotDir */
#include "../../video/vdpu383/lib/v383_dxva.h"   /* V383_DXVA_PicParams_H264 / V383_DXVA_Qmatrix_H264 */

#define VSP_DXVA_MAX_SURF 32       /* indices de superficie DXVA aceptados (0..31) */
#define VSP_DXVA_MAX_ANCHO 1920    /* el VSP falla en H.264 por encima de 1920 de ancho */

typedef struct {
    VspParamSets ps;               /* grande: reservar en el heap */
    VspSlice sl;
    VspH264Pic p;
    VspH264Slice s;
    int primera_vez;
} VspDxva;

void vsp_dxva_init(VspDxva *x);

/* 0 si el VSP puede con esta secuencia (8 bits 4:2:0, solo cuadros, sin FMO, ancho <= 1920). */
int vsp_dxva_h264_soporta(const V383_DXVA_PicParams_H264 *pp);

/*
 * Un slice: nal = bytes despues del start code (con bytes de prevencion), ya copiados al buffer del VSP
 * en stream_iova + 4 (stream_iova apunta a 00 00 00 01). surf[i] = direcciones de la superficie DXVA i
 * (cuadro NV12 y 3 buffers de info de MB). nslice = indice del slice dentro del cuadro (0 = primero).
 * Devuelve 1 si dejo un trabajo en *out, 0 si la NAL no es un slice, o VSP_ERR_* (<0).
 */
int vsp_dxva_h264_slice(VspDxva *x, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
                        const VspSlotDir surf[VSP_DXVA_MAX_SURF], const uint8_t *nal, uint32_t len,
                        uint32_t stream_iova, uint32_t nslice, VspEscrituras *out);

/* Busca la siguiente NAL (start code 00 00 01) en buf desde *pos. Devuelve 1 y deja inicio/largo, 0 al final. */
int vsp_dxva_siguiente_nal(const uint8_t *buf, uint32_t len, uint32_t *pos, uint32_t *ini, uint32_t *largo);

#endif
