/*
 * vsp_vp9.h - VP9 perfil 0 (8 bits, 4:2:0) en el VSP del Unisoc T618. Proyecto WINSOC.
 *
 * El VSP decodifica los tiles pero NO lee la cabecera comprimida ni adapta las probabilidades: eso lo hace esta
 * libreria en la CPU (como libvpx 1.3), con los contadores que el VSP deja al terminar el cuadro (IOCTL 7 de
 * WinsocVsp, el mismo orden que FRAME_COUNTS de libvpx). Por cuadro:
 *
 *   vsp_vp9_empezar()      contextos + cabecera comprimida -> probabilidades del cuadro
 *   vsp_vp9_tiles()        donde empieza cada tile dentro del cuadro
 *   vsp_vp9_trabajo()      escrituras de registros de un tile (el primero lleva tablas, ~1800 escrituras)
 *   (el VSP decodifica; despues del ultimo tile se leen los contadores)
 *   vsp_vp9_terminar()     adaptacion hacia atras y guardado del contexto
 *
 * Tablas y registros descifrados en vsp/vp9 (armar_vp9.py): verificados identicos a libvpx en el hardware.
 * C plano, sin biblioteca de C.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef VSP_VP9_H
#define VSP_VP9_H

#include <stdint.h>

#define VSP_VP9_FC          2039        /* FRAME_CONTEXT de libvpx 1.3 */
#define VSP_VP9_NCONT       3302        /* FRAME_COUNTS de libvpx 1.3 (ULONG) = contadores del VSP desde 0x10000 */
#define VSP_VP9_TABLA       0xF40       /* tabla de probabilidades del VSP: 0..0x7FF -> 0x3000, resto -> 0x2800 */
#define VSP_VP9_ESCANEOS    3040        /* -> 0x4000 */
#define VSP_VP9_MAX_TILES   64
#define VSP_VP9_MAX_ESCR    2048

/* Lo que hace falta de la cabecera sin comprimir (sale de los PicParams de DXVA). */
typedef struct VspVp9Cab {
    uint32_t ancho, alto;
    uint8_t  clave;                 /* frame_type == KEY_FRAME */
    uint8_t  mostrar, err_res, intra_only, refrescar_ctx, paralelo, idx_ctx, reset_ctx, alta_prec;
    uint8_t  filtro_interp;         /* 0 regular, 1 suave, 2 nitido, 3 bilineal, 4 conmutable (enum de libvpx) */
    uint8_t  nivel_lf, nitidez, lf_deltas;
    int8_t   ref_deltas[4], mode_deltas[2];
    int16_t  q_base;
    int8_t   dq_y_dc, dq_uv_dc, dq_uv_ac;
    uint8_t  seg_on, seg_mapa, seg_temporal, seg_abs;
    uint8_t  seg_arbol[7], seg_pred[3], seg_mascara[8];
    int16_t  seg_datos[8][4];       /* [Q, LF, REF, SKIP] */
    int8_t   signo_ref[4];          /* ref_frame_sign_bias (INTRA, LAST, GOLDEN, ALTREF) */
    uint8_t  log2_tiles, log2_filas; /* filas de tiles: el VSP aun no (E_NO) */
    uint32_t bytes_cab;             /* uncompressed_header_size_byte_aligned */
    uint32_t tam_part1;             /* first_partition_size (cabecera comprimida) */
} VspVp9Cab;

typedef struct VspVp9Estado {
    uint8_t  ctx[4][VSP_VP9_FC];
    uint8_t  fc[VSP_VP9_FC];        /* probabilidades del cuadro en curso */
    uint8_t  idx;                   /* contexto del cuadro en curso (0 en cuadros intra y con err_res) */
    uint8_t  tx_mode, comp_modo, sin_perdida;
    uint8_t  hay_previo, prev_clave, prev_intra, prev_mostrar, ultimo_tipo_clave;
    uint32_t prev_ancho, prev_alto;
} VspVp9Estado;

typedef struct VspVp9Tile { uint32_t ini, largo, c0, c1; } VspVp9Tile;

/* Direcciones del VSP (IOVA) para un cuadro. El cuadro (bitstream) empieza en 'flujo' con la cabecera sin comprimir;
 * el VSP lee hasta 0x400 bytes de mas: dejar al menos 1 KB en cero despues. */
typedef struct VspVp9Dir {
    uint32_t flujo, y, uv;          /* destino: NV12, paso al(ancho, 64), al(alto, 64) filas */
    uint32_t ref_y[3], ref_uv[3];   /* LAST, GOLDEN, ALTREF */
    uint32_t ppa, seg, borde;       /* vectores (compartido entre cuadros), mapa de segmentos, franja entre tiles (al(alto,64)*48) */
} VspVp9Dir;

typedef struct VspVp9Escr { uint32_t n; uint16_t off[VSP_VP9_MAX_ESCR]; uint32_t val[VSP_VP9_MAX_ESCR]; } VspVp9Escr;

#define VSP_VP9_OK          0
#define VSP_VP9_E_DATOS     1       /* cabecera rota o fuera del cuadro */
#define VSP_VP9_E_NO        2       /* algo que el VSP no hace (sin perdida, mas de 64 tiles, > 4096 de ancho) */

void vsp_vp9_reiniciar(VspVp9Estado *s);
int  vsp_vp9_empezar(VspVp9Estado *s, const VspVp9Cab *c, const uint8_t *cuadro, uint32_t largo);
int  vsp_vp9_tiles(const VspVp9Cab *c, const uint8_t *cuadro, uint32_t largo, VspVp9Tile *t, uint32_t *n);
int  vsp_vp9_trabajo(const VspVp9Estado *s, const VspVp9Cab *c, const VspVp9Tile *t, uint32_t i, const VspVp9Dir *d, VspVp9Escr *e);
void vsp_vp9_terminar(VspVp9Estado *s, const VspVp9Cab *c, const uint32_t *cont);
void vsp_vp9_tabla(const VspVp9Estado *s, const VspVp9Cab *c, uint8_t *tb);   /* VSP_VP9_TABLA bytes */

extern const uint8_t vsp_vp9_fc_defecto[VSP_VP9_FC], vsp_vp9_kf_particion[48], vsp_vp9_kf_modo_y[900], vsp_vp9_kf_modo_uv[90];
extern const uint16_t vsp_vp9_dc_q[256], vsp_vp9_ac_q[256];
extern const uint8_t vsp_vp9_escaneos[VSP_VP9_ESCANEOS];

#endif
