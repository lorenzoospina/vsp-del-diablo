/*
 * vsp_vp9.c - VP9 perfil 0 en el VSP del Unisoc T618 (ver vsp_vp9.h). Proyecto WINSOC.
 *
 * La lectura de la cabecera comprimida y la adaptacion de probabilidades siguen a libvpx 1.3
 * (vp9_decodframe.c, vp9_dsubexp.c, vp9_entropy.c, vp9_entropymode.c, vp9_entropymv.c, vp9_treecoder.h):
 *   Copyright (c) 2010 The WebM project authors. All Rights Reserved. Licencia BSD (LICENSE de libvpx).
 * Las tablas y registros del VSP son nuestros (vsp/vp9/armar_vp9.py, verificados en el hardware).
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "vsp_vp9.h"

/* FRAME_CONTEXT (bytes) */
#define FC_YMODE      0
#define FC_UV        36
#define FC_PART     126
#define FC_COEF     174
#define FC_INTERP  1902
#define FC_INTERM  1910
#define FC_INTRAINTER 1931
#define FC_COMPINTER 1935
#define FC_SREF    1940
#define FC_CREF    1950
#define FC_TX32    1955
#define FC_TX16    1961
#define FC_TX8     1965
#define FC_SKIP    1967
#define FC_MV      1970
/* FRAME_COUNTS (ULONG) */
#define CN_YMODE      0
#define CN_UV        40
#define CN_PART     140
#define CN_COEF     204
#define CN_EOB     2508
#define CN_INTERP  3084
#define CN_INTERM  3096
#define CN_INTRAINTER 3124
#define CN_COMPINTER 3132
#define CN_SREF    3142
#define CN_CREF    3162
#define CN_TX32    3172
#define CN_TX16    3180
#define CN_TX8     3186
#define CN_SKIP    3190
#define CN_MV      3196

static void v9_copiar(uint8_t *d, const uint8_t *o, uint32_t n) { while (n--) *d++ = *o++; }
static int v9_lim(int x, int a, int b) { return x < a ? a : x > b ? b : x; }
static uint32_t v9_al(uint32_t x, uint32_t a) { return (x + a - 1) / a * a; }

/* ---- decodificador booleano (el de la especificacion; igual a vp9_reader) ---- */
typedef struct { const uint8_t *p; uint32_t nbits, pos, valor, rango; } v9_Bool;
static uint32_t v9_bit_crudo(v9_Bool *b)
{
    uint32_t v = 0;
    if (b->pos < b->nbits) v = (b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1;
    b->pos++;
    return v;
}
static int v9_leer(v9_Bool *b, int prob)
{
    uint32_t split = 1 + (((b->rango - 1) * (uint32_t)prob) >> 8), bit;
    if (b->valor < split) { b->rango = split; bit = 0; }
    else { b->rango -= split; b->valor -= split; bit = 1; }
    while (b->rango < 128) { b->valor = (b->valor << 1) | v9_bit_crudo(b); b->rango <<= 1; }
    return (int)bit;
}
static int v9_leer_bit(v9_Bool *b) { return v9_leer(b, 128); }
static int v9_literal(v9_Bool *b, int n) { int v = 0; while (n--) v = (v << 1) | v9_leer_bit(b); return v; }
static int v9_bool_inicio(v9_Bool *b, const uint8_t *p, uint32_t n)
{
    int i;
    b->p = p; b->nbits = n * 8; b->pos = 0; b->valor = 0; b->rango = 255;
    for (i = 0; i < 8; i++) b->valor = (b->valor << 1) | v9_bit_crudo(b);
    return v9_leer_bit(b);                 /* bit marcador: debe ser 0 */
}

/* ---- actualizacion diferencial de probabilidades (vp9_dsubexp.c) ---- */
static const uint8_t v9_inv_mapa[254] = {
      6,  19,  32,  45,  58,  71,  84,  97, 110, 123, 136, 149, 162, 175, 188,
    201, 214, 227, 240, 253,   0,   1,   2,   3,   4,   5,   7,   8,   9,  10,
     11,  12,  13,  14,  15,  16,  17,  18,  20,  21,  22,  23,  24,  25,  26,
     27,  28,  29,  30,  31,  33,  34,  35,  36,  37,  38,  39,  40,  41,  42,
     43,  44,  46,  47,  48,  49,  50,  51,  52,  53,  54,  55,  56,  57,  59,
     60,  61,  62,  63,  64,  65,  66,  67,  68,  69,  70,  72,  73,  74,  75,
     76,  77,  78,  79,  80,  81,  82,  83,  85,  86,  87,  88,  89,  90,  91,
     92,  93,  94,  95,  96,  98,  99, 100, 101, 102, 103, 104, 105, 106, 107,
    108, 109, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 124,
    125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 137, 138, 139, 140,
    141, 142, 143, 144, 145, 146, 147, 148, 150, 151, 152, 153, 154, 155, 156,
    157, 158, 159, 160, 161, 163, 164, 165, 166, 167, 168, 169, 170, 171, 172,
    173, 174, 176, 177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 189,
    190, 191, 192, 193, 194, 195, 196, 197, 198, 199, 200, 202, 203, 204, 205,
    206, 207, 208, 209, 210, 211, 212, 213, 215, 216, 217, 218, 219, 220, 221,
    222, 223, 224, 225, 226, 228, 229, 230, 231, 232, 233, 234, 235, 236, 237,
    238, 239, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252
};
static int v9_recentrar(int v, int m) { if (v > 2 * m) return v; return (v & 1) ? m - ((v + 1) >> 1) : m + (v >> 1); }
static int v9_uniforme(v9_Bool *b, int n)
{
    int l = 0, m, v;
    while ((1 << l) <= n) l++;          /* get_msb(n) + 1 */
    m = (1 << l) - n;
    if (!l) return 0;
    v = v9_literal(b, l - 1);
    return v < m ? v : (v << 1) - m + v9_leer_bit(b);
}
static int v9_subexp(v9_Bool *b)
{
    int i = 0, mk = 0, k = 4;
    for (;;) {
        int bb = i ? k + i - 1 : k, a = 1 << bb;
        if (255 <= mk + 3 * a) return v9_uniforme(b, 255 - mk) + mk;
        if (!v9_leer_bit(b)) return v9_literal(b, bb) + mk;
        i++; mk += a;
    }
}
static void v9_dif(v9_Bool *b, uint8_t *p)
{
    if (v9_leer(b, 252)) {
        int v = v9_lim(v9_subexp(b), 0, 253), m = *p - 1;
        v = v9_inv_mapa[v];
        *p = (uint8_t)((m << 1) <= 255 ? 1 + v9_recentrar(v + 1, m) : 255 - v9_recentrar(v + 1, 255 - 1 - m));
    }
}
static void v9_dif_n(v9_Bool *b, uint8_t *p, int n) { while (n--) v9_dif(b, p++); }
static void v9_mv_n(v9_Bool *b, uint8_t *p, int n) { while (n--) { if (v9_leer(b, 252)) *p = (uint8_t)((v9_literal(b, 7) << 1) | 1); p++; } }

void vsp_vp9_reiniciar(VspVp9Estado *s)
{
    int i;
    for (i = 0; i < 4; i++) v9_copiar(s->ctx[i], vsp_vp9_fc_defecto, VSP_VP9_FC);
    v9_copiar(s->fc, vsp_vp9_fc_defecto, VSP_VP9_FC);
    s->idx = s->tx_mode = s->comp_modo = s->sin_perdida = 0;
    s->hay_previo = s->prev_clave = s->prev_intra = s->prev_mostrar = s->ultimo_tipo_clave = 0;
    s->prev_ancho = s->prev_alto = 0;
}

int vsp_vp9_empezar(VspVp9Estado *s, const VspVp9Cab *c, const uint8_t *cuadro, uint32_t largo)
{
    int intra = c->clave || c->intra_only, i, j, k, l, t, maxtx;
    uint8_t *fc = s->fc;
    v9_Bool b;
    if (!c->ancho || !c->alto || c->ancho > 4096 || c->alto > 4096 || c->log2_filas || c->log2_tiles > 6) return VSP_VP9_E_NO;
    if (c->bytes_cab + c->tam_part1 > largo || !c->tam_part1) return VSP_VP9_E_DATOS;
    s->sin_perdida = c->q_base == 0 && !c->dq_y_dc && !c->dq_uv_dc && !c->dq_uv_ac;
    if (s->sin_perdida) return VSP_VP9_E_NO;            /* WHT: el VSP no se ha probado */
    /* contextos (vp9_setup_past_independence) */
    s->idx = c->idx_ctx & 3;
    if (intra || c->err_res) {
        if (c->clave || c->err_res || c->reset_ctx == 3) for (i = 0; i < 4; i++) v9_copiar(s->ctx[i], vsp_vp9_fc_defecto, VSP_VP9_FC);
        else if (c->reset_ctx == 2) v9_copiar(s->ctx[s->idx], vsp_vp9_fc_defecto, VSP_VP9_FC);
        s->idx = 0;
    }
    v9_copiar(fc, s->ctx[s->idx], VSP_VP9_FC);
    /* cabecera comprimida (read_compressed_header) */
    if (v9_bool_inicio(&b, cuadro + c->bytes_cab, c->tam_part1)) return VSP_VP9_E_DATOS;
    t = v9_literal(&b, 2);
    if (t == 3) t += v9_leer_bit(&b);
    s->tx_mode = (uint8_t)t;
    if (t == 4) {
        for (i = 0; i < 2; i++) v9_dif_n(&b, fc + FC_TX8 + i, 1);
        for (i = 0; i < 2; i++) v9_dif_n(&b, fc + FC_TX16 + 2 * i, 2);
        for (i = 0; i < 2; i++) v9_dif_n(&b, fc + FC_TX32 + 3 * i, 3);
    }
    maxtx = t > 3 ? 3 : t;
    for (t = 0; t <= maxtx; t++)
        if (v9_leer_bit(&b))
            for (i = 0; i < 2; i++) for (j = 0; j < 2; j++) for (k = 0; k < 6; k++) for (l = 0; l < 6; l++)
                if (k > 0 || l < 3) v9_dif_n(&b, fc + FC_COEF + ((((t * 2 + i) * 2 + j) * 6 + k) * 6 + l) * 3, 3);
    v9_dif_n(&b, fc + FC_SKIP, 3);
    s->comp_modo = 0;
    if (!intra) {
        int permitido = c->signo_ref[2] != c->signo_ref[1] || c->signo_ref[3] != c->signo_ref[1];
        v9_dif_n(&b, fc + FC_INTERM, 21);
        if (c->filtro_interp == 4) v9_dif_n(&b, fc + FC_INTERP, 8);
        v9_dif_n(&b, fc + FC_INTRAINTER, 4);
        if (permitido) { s->comp_modo = (uint8_t)v9_leer_bit(&b); if (s->comp_modo) s->comp_modo += (uint8_t)v9_leer_bit(&b); }
        if (s->comp_modo == 2) v9_dif_n(&b, fc + FC_COMPINTER, 5);
        if (s->comp_modo != 1) v9_dif_n(&b, fc + FC_SREF, 10);
        if (s->comp_modo != 0) v9_dif_n(&b, fc + FC_CREF, 5);
        v9_dif_n(&b, fc + FC_YMODE, 36);
        v9_dif_n(&b, fc + FC_PART, 48);
        v9_mv_n(&b, fc + FC_MV, 3);
        for (i = 0; i < 2; i++) { uint8_t *m = fc + FC_MV + 3 + 33 * i; v9_mv_n(&b, m, 1); v9_mv_n(&b, m + 1, 10); v9_mv_n(&b, m + 11, 1); v9_mv_n(&b, m + 12, 10); }
        for (i = 0; i < 2; i++) { uint8_t *m = fc + FC_MV + 3 + 33 * i; v9_mv_n(&b, m + 22, 6); v9_mv_n(&b, m + 28, 3); }
        if (c->alta_prec) for (i = 0; i < 2; i++) { uint8_t *m = fc + FC_MV + 3 + 33 * i; v9_mv_n(&b, m + 31, 1); v9_mv_n(&b, m + 32, 1); }
    }
    return b.pos > b.nbits + 16 ? VSP_VP9_E_DATOS : VSP_VP9_OK;    /* se leyo mas alla de la particion: rota */
}

int vsp_vp9_tiles(const VspVp9Cab *c, const uint8_t *cuadro, uint32_t largo, VspVp9Tile *t, uint32_t *n)
{
    uint32_t nt = 1u << c->log2_tiles, pos = c->bytes_cab + c->tam_part1, i, sbc = (c->ancho + 63) / 64;
    if (c->log2_filas || nt > VSP_VP9_MAX_TILES) return VSP_VP9_E_NO;
    for (i = 0; i < nt; i++) {
        uint32_t ln;
        if (i < nt - 1) {
            if (pos + 4 > largo) return VSP_VP9_E_DATOS;
            ln = (uint32_t)cuadro[pos] << 24 | (uint32_t)cuadro[pos + 1] << 16 | (uint32_t)cuadro[pos + 2] << 8 | cuadro[pos + 3];
            pos += 4;
        } else ln = largo > pos ? largo - pos : 0;
        if (!ln || ln > largo - pos) return VSP_VP9_E_DATOS;
        t[i].ini = pos; t[i].largo = ln; t[i].c0 = (i * sbc) >> c->log2_tiles; t[i].c1 = ((i + 1) * sbc) >> c->log2_tiles;
        pos += ln;
    }
    *n = nt;
    return VSP_VP9_OK;
}

/* ---- tabla de probabilidades del VSP (armar_vp9.tabla_probs) ---- */
static const uint16_t v9_tx_pos[12] = { 0x5e4, 0x5e5, 0x5e6, 0x5e8, 0x5e9, 0x5ea, 0x5e0, 0x5e1, 0x5e2, 0x5e3, 0x5dc, 0x5dd };
static void v9_vec(uint8_t *tb, uint32_t dst, const uint8_t *src, uint32_t n, uint32_t k, uint32_t paso)
{
    uint32_t i;
    for (i = 0; i < n; i++) v9_copiar(tb + dst + paso * i, src + k * i, k);
}
void vsp_vp9_tabla(const VspVp9Estado *s, const VspVp9Cab *c, uint8_t *tb)
{
    const uint8_t *fc = s->fc;
    uint32_t i, j;
    for (i = 0; i < VSP_VP9_TABLA; i++) tb[i] = 0;
    if (c->clave || c->intra_only) {
        v9_vec(tb, 0x000, vsp_vp9_kf_particion, 16, 3, 4); v9_vec(tb, 0x048, vsp_vp9_kf_modo_y, 100, 9, 12); v9_vec(tb, 0x4f8, vsp_vp9_kf_modo_uv, 10, 9, 12);
    } else {
        v9_vec(tb, 0x000, fc + FC_PART, 16, 3, 4); v9_vec(tb, 0x048, fc + FC_YMODE, 4, 9, 12); v9_vec(tb, 0x4f8, fc + FC_UV, 10, 9, 12);
    }
    v9_copiar(tb + 0x40, c->seg_arbol, 7); v9_copiar(tb + 0x5d4, c->seg_pred, 3);
    v9_vec(tb, 0x570, fc + FC_INTERM, 7, 3, 4); v9_vec(tb, 0x58c, fc + FC_INTERP, 4, 2, 4);
    v9_copiar(tb + 0x59c, fc + FC_MV, 3);
    for (i = 0; i < 2; i++) {
        const uint8_t *m = fc + FC_MV + 3 + 33 * i;
        tb[0x630 + i] = m[0]; v9_copiar(tb + 0x5a0 + 12 * i, m + 1, 10); tb[0x5b8 + i] = m[11];
        v9_copiar(tb + 0x610 + 12 * i, m + 12, 10);
        for (j = 0; j < 2; j++) v9_copiar(tb + 0x5bc + 8 * i + 4 * j, m + 22 + 3 * j, 3);
        v9_copiar(tb + 0x5cc + 4 * i, m + 28, 3); tb[0x628 + i] = m[31]; tb[0x62c + i] = m[32];
    }
    v9_copiar(tb + 0x5d8, fc + FC_SKIP, 3);
    for (i = 0; i < 12; i++) tb[v9_tx_pos[i]] = fc[FC_TX32 + i];
    v9_copiar(tb + 0x5ec, fc + FC_INTRAINTER, 4); v9_copiar(tb + 0x5f0, fc + FC_COMPINTER, 5); v9_copiar(tb + 0x5f8, fc + FC_CREF, 5);
    for (i = 0; i < 5; i++) { tb[0x600 + i] = fc[FC_SREF + 2 * i]; tb[0x608 + i] = fc[FC_SREF + 2 * i + 1]; }
    v9_vec(tb, 0x634, fc + FC_COEF, 576, 3, 4);
}

/* ---- registros (armar_vp9.registros) ---- */
static int v9_nivel(const VspVp9Cab *c, int seg, int ref, int modo)
{
    int base = c->nivel_lf, sh;
    if (c->seg_on && (c->seg_mascara[seg] >> 1) & 1) base = v9_lim(c->seg_abs ? c->seg_datos[seg][1] : base + c->seg_datos[seg][1], 0, 63);
    if (!c->lf_deltas) return base;
    sh = base >> 5;
    if (ref == 0) return modo == 0 ? v9_lim(base + c->ref_deltas[0] * (1 << sh), 0, 63) : 0;
    return v9_lim(base + c->ref_deltas[ref] * (1 << sh) + c->mode_deltas[modo] * (1 << sh), 0, 63);
}
static int v9_qidx(const VspVp9Cab *c, int seg)
{
    int q = c->q_base;
    if (c->seg_on && (c->seg_mascara[seg] & 1)) q = v9_lim(c->seg_abs ? c->seg_datos[seg][0] : q + c->seg_datos[seg][0], 0, 255);
    return q;
}
static void v9_W(VspVp9Escr *e, uint32_t o, uint32_t v) { if (e->n < VSP_VP9_MAX_ESCR) { e->off[e->n] = (uint16_t)o; e->val[e->n] = v; e->n++; } }
static const uint16_t v9_dq_off[16] = { 0x1068, 0x106c, 0x1070, 0x1074, 0x1078, 0x107c, 0x1160, 0x1164, 0x1168, 0x116c, 0x1170, 0x1184, 0x118c, 0x1190, 0x1194, 0x1198 };
static const uint16_t v9_dq_orden[17] = { 0x1068, 0x106c, 0x1070, 0x1074, 0x1078, 0x107c, 0x1184, 0x118c, 0x1190, 0x1194, 0x1198, 0x1160, 0x1164, 0x1168, 0x116c, 0x1170, 0 };

int vsp_vp9_trabajo(const VspVp9Estado *s, const VspVp9Cab *c, const VspVp9Tile *t, uint32_t i, const VspVp9Dir *d, VspVp9Escr *e)
{
    uint32_t W_ = c->ancho, H = c->alto, sbc = (W_ + 63) / 64, sbr = (H + 63) / 64, k, o, dq[16], r1048;
    uint32_t fl = d->flujo + t[i].ini;
    int intra = c->clave || c->intra_only;
    e->n = 0;
    if (i > 0) {                        /* tiles 2..n: sin tablas ni reset (como la libreria) */
        v9_W(e, 0x1028, 0); v9_W(e, 0x1040, 0); v9_W(e, 0x1044, t[i].c0 << 16 | t[i].c0);
        v9_W(e, 0x1060, t[i].c0 << 16 | sbr << 8 | (t[i].c1 - t[i].c0));
    } else {
        static uint8_t tb[VSP_VP9_TABLA];   /* un trabajo a la vez (el motor tiene candado) */
        int prev_ok = s->hay_previo && s->prev_mostrar && s->prev_ancho == W_ && s->prev_alto == H && !s->prev_intra;
        int prev_inter = s->hay_previo && !s->prev_clave && !s->prev_intra;
        vsp_vp9_tabla(s, c, tb);
        v9_W(e, 0x1028, 0);
        for (o = 0; o < 0x800; o += 4) v9_W(e, 0x3000 + o, tb[o] | tb[o + 1] << 8 | tb[o + 2] << 16 | (uint32_t)tb[o + 3] << 24);
        for (o = 0x800; o < VSP_VP9_TABLA; o += 4) v9_W(e, 0x2800 + o - 0x800, tb[o] | tb[o + 1] << 8 | tb[o + 2] << 16 | (uint32_t)tb[o + 3] << 24);
        for (o = 0; o < VSP_VP9_ESCANEOS; o += 4) { const uint8_t *q = vsp_vp9_escaneos + o; v9_W(e, 0x4000 + o, q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24); }
        for (k = 0; k < 8; k++) {
            v9_W(e, 0x1200 + 8 * k, v9_nivel(c, k, 0, 0) | v9_nivel(c, k, 0, 1) << 8 | v9_nivel(c, k, 1, 0) << 16 | (uint32_t)v9_nivel(c, k, 1, 1) << 24);
            v9_W(e, 0x1204 + 8 * k, v9_nivel(c, k, 2, 0) | v9_nivel(c, k, 2, 1) << 8 | v9_nivel(c, k, 3, 0) << 16 | (uint32_t)v9_nivel(c, k, 3, 1) << 24);
        }
        r1048 = (c->seg_on | c->seg_mapa << 1 | c->seg_temporal << 2) | (s->tx_mode & 7u) << 5 | (uint32_t)c->filtro_interp << 8 |
                (uint32_t)(intra ? 0 : c->alta_prec) << 23 | 1u << 25 | (uint32_t)(intra || c->err_res || !prev_ok ? 0 : 1) << 26 |
                (uint32_t)(intra ? 1 : 0) << 27 | (uint32_t)c->paralelo << 28 | (uint32_t)c->err_res << 29 |
                (intra || !prev_inter ? 0 : 0x4E0000u) | (intra ? 0 : (uint32_t)(c->signo_ref[3] & 1) << 16 | (uint32_t)(s->comp_modo == 2) << 12);
        v9_W(e, 0x1020, 0x11000106u | (uint32_t)(intra ? 0 : 1) << 16);
        v9_W(e, 0x0404, d->borde >> 4);
        v9_W(e, 0x1024, (v9_al(H, 64) / 32) << 8 | v9_al(W_, 64) / 32);
        v9_W(e, 0x1180, H << 16 | W_);
        v9_W(e, 0x103c, (c->nivel_lf ? 0x80000000u : 0) | sbc * sbr);     /* bit31: filtro de bloques activo */
        v9_W(e, 0x1040, 0); v9_W(e, 0x1044, t[0].c0 << 16 | t[0].c0);
        { uint32_t m = 0; if (c->seg_on) for (k = 0; k < 8; k++) m |= (uint32_t)(c->seg_mascara[k] & 15) << (4 * k); v9_W(e, 0x104c, m); }
        v9_W(e, 0x1048, r1048);
        v9_W(e, 0x1050, 0); v9_W(e, 0x1054, 0); v9_W(e, 0x1058, 0); v9_W(e, 0x105c, 0);
        v9_W(e, 0x1060, t[0].c0 << 16 | sbr << 8 | (t[0].c1 - t[0].c0)); v9_W(e, 0x1064, 0);
        for (k = 0; k < 8; k++) {
            int q = v9_qidx(c, (int)k);
            dq[2 * k] = vsp_vp9_dc_q[v9_lim(q + c->dq_y_dc, 0, 255)] | (uint32_t)vsp_vp9_ac_q[q] << 11;
            dq[2 * k + 1] = vsp_vp9_dc_q[v9_lim(q + c->dq_uv_dc, 0, 255)] | (uint32_t)vsp_vp9_ac_q[v9_lim(q + c->dq_uv_ac, 0, 255)] << 11;
        }
        for (o = 0; v9_dq_orden[o]; o++) for (k = 0; k < 16; k++) if (v9_dq_off[k] == v9_dq_orden[o]) v9_W(e, v9_dq_orden[o], dq[k]);
        v9_W(e, 0x1188, 0);
        for (k = 0; k < 3; k++) {
            v9_W(e, 0x11b0 + 4 * k, intra ? 0 : 0x40004000u);
            v9_W(e, 0x11bc + 4 * k, intra ? 0 : 0x10100000u | v9_al(W_, 64));
            v9_W(e, 0x11c8 + 4 * k, intra ? 0 : H << 16 | W_);
        }
        v9_W(e, 0x1088, d->y >> 4); v9_W(e, 0x108c, d->uv >> 4); v9_W(e, 0x1090, d->ppa >> 4); v9_W(e, 0x1094, d->seg >> 4);
        if (!intra) {
            for (k = 0; k < 3; k++) { v9_W(e, 0x2400 + 4 * k, d->ref_y[k] >> 4); v9_W(e, 0x2500 + 4 * k, d->ref_uv[k] >> 4); }
            v9_W(e, 0x2600, d->ppa >> 4); v9_W(e, 0x2604, 0); v9_W(e, 0x2608, 0);
        }
    }
    v9_W(e, 0x1080, (fl & ~15u) >> 4); v9_W(e, 0x8008, 6); v9_W(e, 0x8004, fl & 15); v9_W(e, 0x8000, 0x80000000u | ((t[i].largo & ~3u) + 0x400));
    v9_W(e, 0x1028, 1); v9_W(e, 0x1030, 0xa);
    return e->n < VSP_VP9_MAX_ESCR ? VSP_VP9_OK : VSP_VP9_E_NO;
}

/* ---- adaptacion hacia atras (libvpx 1.3) ---- */
static uint8_t v9_mezclar(uint8_t pre, uint32_t c0, uint32_t c1, uint32_t sat, uint32_t upd)
{
    uint32_t den = c0 + c1, cuenta = den < sat ? den : sat, f = upd * cuenta / sat, p;
    p = den ? (uint32_t)v9_lim((int)(((uint64_t)c0 * 256 + (den >> 1)) / den), 1, 255) : 128;
    return (uint8_t)((pre * (256 - f) + p * f + 128) >> 8);
}
static uint32_t v9_arbol_mezclar(int i, const int8_t *arbol, const uint8_t *pre, const uint32_t *cont, uint8_t *out)
{
    int l = arbol[i], r = arbol[i + 1];
    uint32_t a = l <= 0 ? cont[-l] : v9_arbol_mezclar(l, arbol, pre, cont, out);
    uint32_t b = r <= 0 ? cont[-r] : v9_arbol_mezclar(r, arbol, pre, cont, out);
    out[i >> 1] = v9_mezclar(pre[i >> 1], a, b, 20, 128);
    return a + b;
}
static const int8_t v9_ar_intra[18] = { 0, 2, -9, 4, -1, 6, 8, 12, -2, 10, -4, -5, -3, 14, -8, 16, -6, -7 };
static const int8_t v9_ar_inter[6] = { -2, 2, 0, 4, -1, -3 };
static const int8_t v9_ar_part[6] = { 0, 2, -1, 4, -2, -3 };
static const int8_t v9_ar_interp[4] = { 0, 2, -1, -2 };
static const int8_t v9_ar_junta[6] = { 0, 2, -1, 4, -2, -3 };
static const int8_t v9_ar_clase[20] = { 0, 2, -1, 4, 6, 8, -2, -3, 10, 12, -4, -5, -6, 14, 16, 18, -7, -8, -9, -10 };
static const int8_t v9_ar_clase0[2] = { 0, -1 };
static const int8_t v9_ar_fp[6] = { 0, 2, -1, 4, -2, -3 };
#define ARBOL(a, fcoff, cnoff) v9_arbol_mezclar(0, a, pre + (fcoff), cont + (cnoff), fc + (fcoff))
#define UNO(fcoff, cnoff) (fc[fcoff] = v9_mezclar(pre[fcoff], cont[cnoff], cont[(cnoff) + 1], 20, 128))

void vsp_vp9_terminar(VspVp9Estado *s, const VspVp9Cab *c, const uint32_t *cont)
{
    uint8_t *fc = s->fc;
    const uint8_t *pre = s->ctx[s->idx];
    int intra = c->clave || c->intra_only, t, i, j, k, l, m;
    if (!c->err_res && !c->paralelo && cont) {
        uint32_t upd = intra ? 112 : s->hay_previo && s->prev_clave ? 128 : 112;
        for (t = 0; t < 4; t++) for (i = 0; i < 2; i++) for (j = 0; j < 2; j++) for (k = 0; k < 6; k++) for (l = 0; l < 6; l++) {
            uint32_t n = (((t * 2 + i) * 2 + j) * 6 + k) * 6 + l, b[3][2];
            const uint32_t *q = cont + CN_COEF + n * 4;
            if (l >= 3 && k == 0) continue;
            b[0][0] = q[3]; b[0][1] = cont[CN_EOB + n] - q[3];
            b[1][0] = q[0]; b[1][1] = q[1] + q[2];
            b[2][0] = q[1]; b[2][1] = q[2];
            for (m = 0; m < 3; m++) fc[FC_COEF + n * 3 + m] = v9_mezclar(pre[FC_COEF + n * 3 + m], b[m][0], b[m][1], 24, upd);
        }
        if (!intra) {
            for (i = 0; i < 4; i++) UNO(FC_INTRAINTER + i, CN_INTRAINTER + 2 * i);
            for (i = 0; i < 5; i++) UNO(FC_COMPINTER + i, CN_COMPINTER + 2 * i);
            for (i = 0; i < 5; i++) UNO(FC_CREF + i, CN_CREF + 2 * i);
            for (i = 0; i < 5; i++) for (j = 0; j < 2; j++) UNO(FC_SREF + 2 * i + j, CN_SREF + (2 * i + j) * 2);
            for (i = 0; i < 7; i++) ARBOL(v9_ar_inter, FC_INTERM + 3 * i, CN_INTERM + 4 * i);
            for (i = 0; i < 4; i++) ARBOL(v9_ar_intra, FC_YMODE + 9 * i, CN_YMODE + 10 * i);
            for (i = 0; i < 10; i++) ARBOL(v9_ar_intra, FC_UV + 9 * i, CN_UV + 10 * i);
            for (i = 0; i < 16; i++) ARBOL(v9_ar_part, FC_PART + 3 * i, CN_PART + 4 * i);
            if (c->filtro_interp == 4) for (i = 0; i < 4; i++) ARBOL(v9_ar_interp, FC_INTERP + 2 * i, CN_INTERP + 3 * i);
            if (s->tx_mode == 4) for (i = 0; i < 2; i++) {
                const uint32_t *a = cont + CN_TX8 + 2 * i, *b16 = cont + CN_TX16 + 3 * i, *b32 = cont + CN_TX32 + 4 * i;
                fc[FC_TX8 + i] = v9_mezclar(pre[FC_TX8 + i], a[0], a[1], 20, 128);
                fc[FC_TX16 + 2 * i] = v9_mezclar(pre[FC_TX16 + 2 * i], b16[0], b16[1] + b16[2], 20, 128);
                fc[FC_TX16 + 2 * i + 1] = v9_mezclar(pre[FC_TX16 + 2 * i + 1], b16[1], b16[2], 20, 128);
                fc[FC_TX32 + 3 * i] = v9_mezclar(pre[FC_TX32 + 3 * i], b32[0], b32[1] + b32[2] + b32[3], 20, 128);
                fc[FC_TX32 + 3 * i + 1] = v9_mezclar(pre[FC_TX32 + 3 * i + 1], b32[1], b32[2] + b32[3], 20, 128);
                fc[FC_TX32 + 3 * i + 2] = v9_mezclar(pre[FC_TX32 + 3 * i + 2], b32[2], b32[3], 20, 128);
            }
            for (i = 0; i < 3; i++) UNO(FC_SKIP + i, CN_SKIP + 2 * i);
            /* vectores (vp9_adapt_mv_probs) */
            ARBOL(v9_ar_junta, FC_MV, CN_MV);
            for (i = 0; i < 2; i++) {
                uint32_t f = FC_MV + 3 + 33 * i, n = CN_MV + 4 + 51 * i;
                UNO(f, n);
                ARBOL(v9_ar_clase, f + 1, n + 2);
                ARBOL(v9_ar_clase0, f + 11, n + 13);
                for (j = 0; j < 10; j++) UNO(f + 12 + j, n + 15 + 2 * j);
                for (j = 0; j < 2; j++) ARBOL(v9_ar_fp, f + 22 + 3 * j, n + 35 + 4 * j);
                ARBOL(v9_ar_fp, f + 28, n + 43);
                if (c->alta_prec) { UNO(f + 31, n + 47); UNO(f + 32, n + 49); }
            }
        }
    }
    if (c->refrescar_ctx) v9_copiar(s->ctx[s->idx], fc, VSP_VP9_FC);
    s->hay_previo = 1; s->prev_clave = c->clave; s->prev_intra = c->intra_only; s->prev_mostrar = c->mostrar;
    s->ultimo_tipo_clave = c->clave; s->prev_ancho = c->ancho; s->prev_alto = c->alto;
}
