/* vsp_h264_parse.c - ver vsp_h264_parse.h. Proyecto WINSOC. Desde la norma ITU-T H.264. */
#include "vsp_h264_parse.h"

typedef struct {
    const uint8_t *p; uint32_t len, i;   /* i: byte actual (en los datos con prevencion) */
    uint32_t ceros;                      /* ceros seguidos antes del byte i (para saltar 00 00 03) */
    uint8_t  byte; int nbits;            /* bits que quedan en 'byte' */
    uint32_t pos;                        /* bits RBSP leidos */
    int err;
} Bits;

static void b_init(Bits *b, const uint8_t *p, uint32_t len) { b->p = p; b->len = len; b->i = 0; b->ceros = 0; b->nbits = 0; b->pos = 0; b->err = 0; }
static int b_cargar(Bits *b)
{
    if (b->i < b->len && b->ceros >= 2 && b->p[b->i] == 3) { b->i++; b->ceros = 0; }   /* byte de prevencion */
    if (b->i >= b->len) { b->err = 1; return 0; }
    b->byte = b->p[b->i++]; b->nbits = 8;
    b->ceros = b->byte ? 0 : b->ceros + 1;
    return 1;
}
static uint32_t u(Bits *b, int n)
{
    uint32_t v = 0;
    while (n--) {
        if (!b->nbits && !b_cargar(b)) return 0;
        v = (v << 1) | ((b->byte >> --b->nbits) & 1); b->pos++;
    }
    return v;
}
static uint32_t ue(Bits *b)
{
    int z = 0;
    while (!u(b, 1)) { if (b->err || ++z > 31) { b->err = 1; return 0; } }
    return z ? ((1u << z) - 1 + u(b, z)) : 0;
}
static int32_t se(Bits *b) { uint32_t k = ue(b); return (k & 1) ? (int32_t)((k + 1) >> 1) : -(int32_t)(k >> 1); }
/* more_rbsp_data(): queda algo antes del rbsp_stop_one_bit */
static int mas_datos(Bits *b)
{
    Bits c = *b; int unos = 0;
    while (1) { uint32_t x = u(&c, 1); if (c.err) break; unos += (int)x; if (unos > 1) return 1; }
    return 0;                             /* solo queda el rbsp_stop_one_bit (y ceros) */
}

uint32_t vsp_h264_largo_rbsp(const uint8_t *nal, uint32_t len)
{
    uint32_t i, ceros = 0, epb = 0;
    for (i = 0; i < len; i++) {
        if (ceros >= 2 && nal[i] == 3) { epb++; ceros = 0; continue; }
        ceros = nal[i] ? 0 : ceros + 1;
    }
    return len - epb;
}

/* tablas por defecto (Tabla 7-3 / 7-4), en orden zigzag */
static const uint8_t D4I[16] = { 6,13,13,20,20,20,28,28,28,28,32,32,32,37,37,42 };
static const uint8_t D4P[16] = { 10,14,14,20,20,20,24,24,24,24,27,27,27,30,30,34 };
static const uint8_t D8I[64] = { 6,10,10,13,11,13,16,16,16,16,18,18,18,18,18,23,23,23,23,23,23,25,25,25,25,25,25,25,27,27,27,27,
                                 27,27,27,27,29,29,29,29,29,29,29,31,31,31,31,31,31,33,33,33,33,33,36,36,36,36,38,38,38,40,40,42 };
static const uint8_t D8P[64] = { 9,13,13,15,13,15,17,17,17,17,19,19,19,19,19,21,21,21,21,21,21,22,22,22,22,22,22,22,24,24,24,24,
                                 24,24,24,24,25,25,25,25,25,25,25,27,27,27,27,27,27,28,28,28,28,28,30,30,30,30,32,32,32,33,33,35 };
static void copiar(uint8_t *d, const uint8_t *s, int n) { while (n--) *d++ = *s++; }

/* scaling_list(): devuelve 1 si useDefaultScalingMatrixFlag */
static int lista(Bits *b, uint8_t *l, int n)
{
    int last = 8, next = 8, j;
    for (j = 0; j < n; j++) {
        if (next) { int32_t d = se(b); next = (last + d + 256) % 256; if (j == 0 && next == 0) return 1; }
        l[j] = (uint8_t)(next ? next : last); last = l[j];
    }
    return 0;
}
/* lee las listas (n = 6 + 2 con 8x8 en 4:2:0) con las reglas de respaldo A (es_sps) o B (pps, con las del sps como respaldo) */
static void listas(Bits *b, int n, uint8_t l4[6][16], uint8_t l8[2][64], const VspSps *sps)
{
    int i;
    for (i = 0; i < n; i++) {
        int presente = (int)u(b, 1);
        if (i < 6) {
            if (presente) { if (lista(b, l4[i], 16)) copiar(l4[i], i < 3 ? D4I : D4P, 16); }
            else if (i == 0 || i == 3) copiar(l4[i], sps ? sps->scaling4x4[i] : (i ? D4P : D4I), 16);   /* respaldo A/B */
            else copiar(l4[i], l4[i - 1], 16);
        } else {
            int k = i - 6;
            if (presente) { if (lista(b, l8[k], 64)) copiar(l8[k], k ? D8P : D8I, 64); }
            else copiar(l8[k], sps ? sps->scaling8x8[k] : (k ? D8P : D8I), 64);
        }
    }
    for (; i < 8; i++) copiar(l8[i - 6], sps ? sps->scaling8x8[i - 6] : (i == 7 ? D8P : D8I), 64);
}
static void planas(uint8_t l4[6][16], uint8_t l8[2][64])
{
    int i, j;
    for (i = 0; i < 6; i++) for (j = 0; j < 16; j++) l4[i][j] = 16;
    for (i = 0; i < 2; i++) for (j = 0; j < 64; j++) l8[i][j] = 16;
}

static int parse_sps(VspParamSets *ps, Bits *b)
{
    VspSps s; uint32_t id, i;
    uint8_t *z = (uint8_t *)&s; for (i = 0; i < sizeof s; i++) z[i] = 0;
    s.profile_idc = (uint8_t)u(b, 8); u(b, 16);              /* constraint flags + level */
    id = ue(b); if (id > 31) return VSP_ERR_DATOS;
    s.chroma_format_idc = 1; planas(s.scaling4x4, s.scaling8x8);
    if (s.profile_idc == 100 || s.profile_idc == 110 || s.profile_idc == 122 || s.profile_idc == 244 || s.profile_idc == 44 ||
        s.profile_idc == 83 || s.profile_idc == 86 || s.profile_idc == 118 || s.profile_idc == 128 || s.profile_idc == 138 ||
        s.profile_idc == 139 || s.profile_idc == 134 || s.profile_idc == 135) {
        s.chroma_format_idc = (uint8_t)ue(b);
        if (s.chroma_format_idc == 3) u(b, 1);
        if (ue(b) || ue(b)) return VSP_ERR_NO_SOPORTA;        /* bit_depth > 8 */
        u(b, 1);                                             /* qpprime_y_zero_transform_bypass */
        s.scaling_present = (uint8_t)u(b, 1);
        if (s.scaling_present) listas(b, s.chroma_format_idc != 3 ? 8 : 12, s.scaling4x4, s.scaling8x8, 0);
    }
    if (s.chroma_format_idc != 1) return VSP_ERR_NO_SOPORTA;
    s.log2_max_frame_num = (uint8_t)(ue(b) + 4);
    s.poc_type = (uint8_t)ue(b);
    if (s.poc_type == 0) s.log2_max_poc_lsb = (uint8_t)(ue(b) + 4);
    else if (s.poc_type == 1) {
        s.delta_pic_order_always_zero = (uint8_t)u(b, 1);
        s.offset_for_non_ref_pic = se(b); s.offset_for_top_to_bottom = se(b);
        s.num_ref_frames_in_poc_cycle = (uint8_t)ue(b);
        for (i = 0; i < s.num_ref_frames_in_poc_cycle; i++) s.offset_for_ref_frame[i] = se(b);
    }
    s.max_num_ref_frames = (uint8_t)ue(b);
    s.gaps_allowed = (uint8_t)u(b, 1);
    s.width_mbs = (uint16_t)(ue(b) + 1); s.height_map_units = (uint16_t)(ue(b) + 1);
    s.frame_mbs_only = (uint8_t)u(b, 1);
    if (!s.frame_mbs_only) s.mbaff = (uint8_t)u(b, 1);
    s.direct_8x8 = (uint8_t)u(b, 1);
    if (u(b, 1)) {                                           /* frame_cropping: unidades de 2 pixeles en 4:2:0 */
        s.crop_left = (uint16_t)(2 * ue(b)); s.crop_right = (uint16_t)(2 * ue(b));
        s.crop_top = (uint16_t)(2 * ue(b) * (2 - s.frame_mbs_only)); s.crop_bottom = (uint16_t)(2 * ue(b) * (2 - s.frame_mbs_only));
    }
    /* VUI: no la necesitamos */
    if (b->err || s.log2_max_frame_num > 16 || s.poc_type > 2 || s.log2_max_poc_lsb > 16 || s.max_num_ref_frames > 16) return VSP_ERR_DATOS;
    s.valido = 1; s.id = (uint8_t)id; ps->sps[id] = s;
    return VSP_ERR_OK;
}

static int parse_pps(VspParamSets *ps, Bits *b)
{
    VspPps p; uint32_t id, i; const VspSps *sps;
    uint8_t *z = (uint8_t *)&p; for (i = 0; i < sizeof p; i++) z[i] = 0;
    id = ue(b); p.sps_id = (uint8_t)ue(b);
    if (id > 255 || p.sps_id > 31) return VSP_ERR_DATOS;
    sps = &ps->sps[p.sps_id];
    if (!sps->valido) return VSP_ERR_FALTA_PS;
    p.cabac = (uint8_t)u(b, 1); p.bottom_field_pic_order = (uint8_t)u(b, 1);
    if (ue(b) != 0) return VSP_ERR_NO_SOPORTA;               /* num_slice_groups_minus1: FMO */
    p.num_ref_l0_default = (uint8_t)(ue(b) + 1); p.num_ref_l1_default = (uint8_t)(ue(b) + 1);
    p.weighted_pred = (uint8_t)u(b, 1); p.weighted_bipred_idc = (uint8_t)u(b, 2);
    p.pic_init_qp_minus26 = (int8_t)se(b); p.pic_init_qs_minus26 = (int8_t)se(b);
    p.chroma_qp_offset = (int8_t)se(b);
    p.deblocking_control = (uint8_t)u(b, 1); p.constrained_intra = (uint8_t)u(b, 1); p.redundant_pic_cnt_present = (uint8_t)u(b, 1);
    p.second_chroma_qp_offset = p.chroma_qp_offset;
    copiar(&p.scaling4x4[0][0], &sps->scaling4x4[0][0], sizeof p.scaling4x4);
    copiar(&p.scaling8x8[0][0], &sps->scaling8x8[0][0], sizeof p.scaling8x8);
    if (mas_datos(b)) {
        p.transform_8x8 = (uint8_t)u(b, 1);
        p.scaling_present = (uint8_t)u(b, 1);
        if (p.scaling_present) {
            /* respaldo B usa las del SPS si el SPS las trae; si no, las por defecto (regla A) */
            listas(b, 6 + 2 * p.transform_8x8, p.scaling4x4, p.scaling8x8, sps->scaling_present ? sps : 0);
        }
        p.second_chroma_qp_offset = (int8_t)se(b);
    }
    if (b->err || p.num_ref_l0_default > 32 || p.num_ref_l1_default > 32) return VSP_ERR_DATOS;
    p.valido = 1; p.id = (uint8_t)id; ps->pps[id] = p;
    return VSP_ERR_OK;
}

static int parse_slice(VspParamSets *ps, Bits *b, uint8_t tipo, uint8_t ref_idc, VspSlice *s)
{
    const VspPps *pp; const VspSps *sp; uint32_t i, l, n;
    uint8_t *z = (uint8_t *)s; for (i = 0; i < sizeof *s; i++) z[i] = 0;
    s->nal_unit_type = tipo; s->nal_ref_idc = ref_idc; s->idr = tipo == 5;
    s->first_mb = ue(b);
    s->slice_type = (uint8_t)(ue(b) % 5);
    if (s->slice_type > 2) return VSP_ERR_NO_SOPORTA;         /* SP / SI */
    s->pps_id = (uint8_t)ue(b);
    pp = &ps->pps[s->pps_id]; if (!pp->valido) return VSP_ERR_FALTA_PS;
    sp = &ps->sps[pp->sps_id]; if (!sp->valido) return VSP_ERR_FALTA_PS;
    if (!sp->frame_mbs_only) return VSP_ERR_NO_SOPORTA;       /* entrelazado: pendiente */
    s->frame_num = u(b, sp->log2_max_frame_num);
    if (s->idr) s->idr_pic_id = ue(b);
    if (sp->poc_type == 0) {
        s->poc_lsb = u(b, sp->log2_max_poc_lsb);
        if (pp->bottom_field_pic_order) s->delta_poc_bottom = se(b);
    } else if (sp->poc_type == 1 && !sp->delta_pic_order_always_zero) {
        s->delta_poc[0] = se(b);
        if (pp->bottom_field_pic_order) s->delta_poc[1] = se(b);
    }
    if (pp->redundant_pic_cnt_present) ue(b);
    if (s->slice_type == 1) s->direct_spatial = (uint8_t)u(b, 1);
    s->num_ref_l0 = pp->num_ref_l0_default; s->num_ref_l1 = pp->num_ref_l1_default;
    if (s->slice_type != 2) {
        s->num_ref_override = (uint8_t)u(b, 1);
        if (s->num_ref_override) {
            s->num_ref_l0 = (uint8_t)(ue(b) + 1);
            if (s->slice_type == 1) s->num_ref_l1 = (uint8_t)(ue(b) + 1);
        }
    }
    if (s->num_ref_l0 > 32 || s->num_ref_l1 > 32) return VSP_ERR_DATOS;
    /* ref_pic_list_modification */
    for (l = 0; l < 2; l++) {
        if (s->slice_type == 2 || (l == 1 && s->slice_type != 1)) break;
        if (u(b, 1)) {
            for (n = 0; n < 33; n++) {
                uint32_t idc = ue(b);
                if (idc == 3 || b->err) break;
                if (idc > 5) return VSP_ERR_DATOS;
                s->mod[l][n].idc = (uint8_t)idc; s->mod[l][n].valor = ue(b);
            }
            s->nmod[l] = (uint8_t)n;
        }
    }
    /* pred_weight_table (los valores por defecto se ponen siempre) */
    {
        int explicito = (pp->weighted_pred && s->slice_type == 0) || (pp->weighted_bipred_idc == 1 && s->slice_type == 1);
        if (explicito) { s->luma_denom = (uint8_t)ue(b); s->chroma_denom = (uint8_t)ue(b); if (s->luma_denom > 7 || s->chroma_denom > 7) return VSP_ERR_DATOS; }
        for (l = 0; l < 2; l++) {
            uint32_t nl = l ? s->num_ref_l1 : s->num_ref_l0;
            for (i = 0; i < 32; i++) {
                s->w[l][i][0] = (int16_t)(1 << s->luma_denom); s->w[l][i][1] = s->w[l][i][2] = (int16_t)(1 << s->chroma_denom);
                s->o[l][i][0] = s->o[l][i][1] = s->o[l][i][2] = 0;
            }
            if (!explicito || (l == 1 && s->slice_type != 1)) continue;
            for (i = 0; i < nl; i++) {
                if (u(b, 1)) { s->w[l][i][0] = (int16_t)se(b); s->o[l][i][0] = (int16_t)se(b); }
                if (u(b, 1)) { int c; for (c = 1; c < 3; c++) { s->w[l][i][c] = (int16_t)se(b); s->o[l][i][c] = (int16_t)se(b); } }
            }
        }
    }
    /* dec_ref_pic_marking */
    if (ref_idc) {
        if (s->idr) { s->no_output_of_prior_pics = (uint8_t)u(b, 1); s->long_term_reference = (uint8_t)u(b, 1); }
        else {
            s->adaptive_marking = (uint8_t)u(b, 1);
            if (s->adaptive_marking) {
                for (n = 0; n < 66; n++) {
                    uint32_t op = ue(b);
                    if (op == 0 || b->err) break;
                    if (op > 6) return VSP_ERR_DATOS;
                    s->mmco[n].op = (uint8_t)op;
                    if (op == 1 || op == 3) s->mmco[n].a = ue(b);
                    if (op == 2) s->mmco[n].a = ue(b);
                    if (op == 3 || op == 6) s->mmco[n].b = ue(b);
                    if (op == 4) s->mmco[n].a = ue(b);
                }
                s->nmmco = (uint8_t)n;
            }
        }
    }
    if (pp->cabac && s->slice_type != 2) s->cabac_init_idc = (uint8_t)ue(b);
    s->slice_qp_delta = (int8_t)se(b);
    if (pp->deblocking_control) {
        s->disable_deblock = (uint8_t)ue(b);
        if (s->disable_deblock != 1) { s->alpha_div2 = (int8_t)se(b); s->beta_div2 = (int8_t)se(b); }
    }
    if (b->err || s->cabac_init_idc > 2 || s->disable_deblock > 2) return VSP_ERR_DATOS;
    s->bits_cabecera = b->pos;            /* sin cabac_alignment_one_bit: el VSP alinea solo */
    return VSP_ERR_OK;
}

int vsp_h264_parse_nal(VspParamSets *ps, const uint8_t *nal, uint32_t len, VspSlice *sl)
{
    Bits b; uint32_t tipo, ref;
    if (len < 2) return VSP_ERR_DATOS;
    b_init(&b, nal, len);
    if (u(&b, 1)) return VSP_ERR_DATOS;   /* forbidden_zero_bit */
    ref = u(&b, 2); tipo = u(&b, 5);
    if (tipo == 7) return parse_sps(ps, &b);
    if (tipo == 8) return parse_pps(ps, &b);
    if (tipo == 1 || tipo == 5) return parse_slice(ps, &b, (uint8_t)tipo, (uint8_t)ref, sl);
    return VSP_ERR_OK;
}
