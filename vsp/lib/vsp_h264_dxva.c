/*
 * vsp_h264_dxva.c - Puente DXVA -> VSP para H.264 (ver vsp_h264_dxva.h). Proyecto WINSOC.
 * Escrito desde la norma ITU-T H.264 (7.4.3, 8.2.4) y la especificacion DXVA de H.264. Sin codigo de Samsung.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "vsp_h264_dxva.h"

static const uint8_t ZZ4[16] = { 0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15 };
static const uint8_t ZZ8[64] = { 0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
                                 35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };

static void cero(void *p, uint32_t n) { uint8_t *b = (uint8_t *)p; while (n--) *b++ = 0; }

void vsp_dxva_init(VspDxva *x) { cero(x, sizeof *x); x->primera_vez = 1; }

int vsp_dxva_h264_soporta(const V383_DXVA_PicParams_H264 *pp)
{
    if (pp->bit_depth_luma_minus8 || pp->bit_depth_chroma_minus8) return VSP_ERR_NO_SOPORTA;
    if (V383_PP_GET(pp, V383_PP_CHROMA_FORMAT_IDC, 2) != 1) return VSP_ERR_NO_SOPORTA;
    if (!V383_PP_GET(pp, V383_PP_FRAME_MBS_ONLY, 1) || V383_PP_GET(pp, V383_PP_FIELD_PIC_FLAG, 1)) return VSP_ERR_NO_SOPORTA;
    if (pp->num_slice_groups_minus1) return VSP_ERR_NO_SOPORTA;
    if ((pp->wFrameWidthInMbsMinus1 + 1u) * 16u > VSP_DXVA_MAX_ANCHO) return VSP_ERR_NO_SOPORTA;
    if (pp->pic_order_cnt_type > 2) return VSP_ERR_DATOS;
    return 0;
}

/* lector minimo (con bytes de prevencion) para sacar pps_id de la cabecera del slice */
typedef struct { const uint8_t *p; uint32_t n, pos, ceros; int err; } DxLect;
static uint32_t dx_bit(DxLect *l)
{
    uint32_t byte = l->pos >> 3;
    if (byte >= l->n) { l->err = 1; return 0; }
    {   uint32_t v = (l->p[byte] >> (7 - (l->pos & 7))) & 1;
        l->pos++;
        if ((l->pos & 7) == 0) {                   /* fin de byte: contar ceros y saltar 00 00 03 */
            l->ceros = l->p[byte] == 0 ? l->ceros + 1 : 0;
            if (l->ceros >= 2 && byte + 1 < l->n && l->p[byte + 1] == 3) { l->pos += 8; l->ceros = 0; }
        }
        return v; }
}
static uint32_t dx_ue(DxLect *l)
{
    uint32_t z = 0, v = 0, i;
    while (!dx_bit(l)) { if (++z > 31 || l->err) { l->err = 1; return 0; } }
    for (i = 0; i < z; i++) v = (v << 1) | dx_bit(l);
    return ((1u << z) - 1u) + v;
}

/* SPS/PPS sacados de los PicParams (lo que la cabecera de slice necesita para leerse) */
static void armar_ps(VspDxva *x, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm, uint32_t pps_id)
{
    VspSps *s = &x->ps.sps[0]; VspPps *p = &x->ps.pps[pps_id]; uint32_t i, l;
    cero(s, sizeof *s); cero(p, sizeof *p);
    s->valido = 1; s->id = 0; s->profile_idc = 100; s->chroma_format_idc = 1;
    s->frame_mbs_only = 1; s->mbaff = 0; s->direct_8x8 = pp->direct_8x8_inference_flag;
    s->log2_max_frame_num = (uint8_t)(pp->log2_max_frame_num_minus4 + 4);
    s->poc_type = pp->pic_order_cnt_type;
    s->log2_max_poc_lsb = (uint8_t)(pp->log2_max_pic_order_cnt_lsb_minus4 + 4);
    s->delta_pic_order_always_zero = pp->delta_pic_order_always_zero_flag;
    s->max_num_ref_frames = pp->num_ref_frames;
    s->width_mbs = (uint16_t)(pp->wFrameWidthInMbsMinus1 + 1);
    s->height_map_units = (uint16_t)(pp->wFrameHeightInMbsMinus1 + 1);
    p->valido = 1; p->id = (uint8_t)pps_id; p->sps_id = 0;
    p->cabac = pp->entropy_coding_mode_flag;
    p->bottom_field_pic_order = pp->pic_order_present_flag;
    p->num_ref_l0_default = (uint8_t)(pp->num_ref_idx_l0_active_minus1 + 1);
    p->num_ref_l1_default = (uint8_t)(pp->num_ref_idx_l1_active_minus1 + 1);
    p->weighted_pred = (uint8_t)V383_PP_GET(pp, V383_PP_WEIGHTED_PRED, 1);
    p->weighted_bipred_idc = (uint8_t)V383_PP_GET(pp, V383_PP_WEIGHTED_BIPRED_IDC, 2);
    p->deblocking_control = pp->deblocking_filter_control_present_flag;
    p->constrained_intra = (uint8_t)V383_PP_GET(pp, V383_PP_CONSTRAINED_INTRA_PRED, 1);
    p->redundant_pic_cnt_present = pp->redundant_pic_cnt_present_flag;
    p->transform_8x8 = (uint8_t)V383_PP_GET(pp, V383_PP_TRANSFORM_8X8, 1);
    p->pic_init_qp_minus26 = pp->pic_init_qp_minus26;
    p->pic_init_qs_minus26 = pp->pic_init_qs_minus26;
    p->chroma_qp_offset = pp->chroma_qp_index_offset;
    p->second_chroma_qp_offset = pp->second_chroma_qp_index_offset;
    /* DXVA manda las matrices en orden zigzag (como en el bitstream), igual que guarda el lector */
    p->scaling_present = 0;
    for (l = 0; l < 6; l++) for (i = 0; i < 16; i++) {
        uint8_t v = qm ? qm->bScalingLists4x4[l][i] : 16; p->scaling4x4[l][i] = v; if (v != 16) p->scaling_present = 1; }
    for (l = 0; l < 2; l++) for (i = 0; i < 64; i++) {
        uint8_t v = qm ? qm->bScalingLists8x8[l][i] : 16; p->scaling8x8[l][i] = v; if (v != 16) p->scaling_present = 1; }
}

/* una entrada del DPB de la app */
typedef struct { uint8_t idx, largo; uint32_t fn; int32_t poc, picnum; } Ref;

static void ordenar(Ref *v, uint32_t n, int (*antes)(const Ref *, const Ref *))
{
    uint32_t i, j;
    for (i = 1; i < n; i++) for (j = i; j > 0 && antes(&v[j], &v[j - 1]); j--) { Ref t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
}
static int pn_desc(const Ref *a, const Ref *b) { return a->picnum > b->picnum; }
static int poc_desc(const Ref *a, const Ref *b) { return a->poc > b->poc; }
static int poc_asc(const Ref *a, const Ref *b) { return a->poc < b->poc; }
static int lt_asc(const Ref *a, const Ref *b) { return a->fn < b->fn; }

/* 8.2.4.3 */
static uint32_t reordenar(const VspSlice *s, int X, Ref *L, uint32_t n, uint32_t nact, uint32_t maxfn, const Ref *dpb, uint32_t nd)
{
    uint32_t i, k, idx = 0; int32_t pred = (int32_t)s->frame_num;
    if (n > nact) n = nact;
    for (i = 0; i < s->nmod[X]; i++) {
        const VspModLista *m = &s->mod[X][i]; int e = -1;
        if (m->idc <= 1) {
            int32_t dd = (int32_t)m->valor + 1, pnn = m->idc == 0 ? pred - dd : pred + dd, pn;
            if (pnn < 0) pnn += (int32_t)maxfn; else if (pnn >= (int32_t)maxfn) pnn -= (int32_t)maxfn;
            pred = pnn; pn = pnn > (int32_t)s->frame_num ? pnn - (int32_t)maxfn : pnn;
            for (k = 0; k < nd; k++) if (!dpb[k].largo && dpb[k].picnum == pn) { e = (int)k; break; }
        } else if (m->idc == 2) {
            for (k = 0; k < nd; k++) if (dpb[k].largo && dpb[k].fn == m->valor) { e = (int)k; break; }
        }
        if (e < 0) continue;
        {   Ref t[34]; uint32_t m2 = 0;
            for (k = 0; k < idx && k < n; k++) t[m2++] = L[k];
            t[m2++] = dpb[e];
            for (k = idx; k < n; k++) if (L[k].idx != dpb[e].idx) t[m2++] = L[k];
            n = m2 > nact ? nact : m2;
            for (k = 0; k < n; k++) L[k] = t[k];
            idx++; }
    }
    return n;
}

int vsp_dxva_h264_slice(VspDxva *x, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
                        const VspSlotDir surf[VSP_DXVA_MAX_SURF], const uint8_t *nal, uint32_t len,
                        uint32_t stream_iova, uint32_t nslice, VspEscrituras *out)
{
    VspSlice *s = &x->sl; DxLect lc; uint32_t pps_id, maxfn, i, l, nd = 0, n0 = 0, n1 = 0, cur;
    Ref dpb[16], L0[34], L1[34]; int32_t cpoc; int r;

    if (!len) return VSP_ERR_DATOS;
    if ((nal[0] & 31) != 1 && (nal[0] & 31) != 5) return 0;
    if ((r = vsp_dxva_h264_soporta(pp)) != 0) return r;
    cur = V383_PIC_INDEX(pp->CurrPic);
    if (cur >= VSP_DXVA_MAX_SURF) return VSP_ERR_NO_SOPORTA;

    lc.p = nal + 1; lc.n = len - 1; lc.pos = 0; lc.ceros = 0; lc.err = 0;
    dx_ue(&lc); dx_ue(&lc); pps_id = dx_ue(&lc);               /* first_mb, slice_type, pps_id */
    if (lc.err || pps_id > 255) return VSP_ERR_DATOS;
    armar_ps(x, pp, qm, pps_id);
    r = vsp_h264_parse_nal(&x->ps, nal, len, s);
    if (r) return r;
    maxfn = 1u << (pp->log2_max_frame_num_minus4 + 4);

    /* DPB de la app: RefFrameList + UsedForReferenceFlags (AssociatedFlag = largo plazo) */
    for (i = 0; i < 16; i++) {
        const V383_DXVA_PicEntry_H264 e = pp->RefFrameList[i];
        if (V383_PIC_UNUSED(e) || !((pp->UsedForReferenceFlags >> (2 * i)) & 3)) continue;
        if (V383_PIC_INDEX(e) >= VSP_DXVA_MAX_SURF) return VSP_ERR_NO_SOPORTA;
        dpb[nd].idx = (uint8_t)V383_PIC_INDEX(e); dpb[nd].largo = (uint8_t)V383_PIC_FLAG(e);
        dpb[nd].fn = pp->FrameNumList[i];
        {   int32_t t = pp->FieldOrderCntList[i][0], b = pp->FieldOrderCntList[i][1];
            dpb[nd].poc = t < b ? t : b; }
        dpb[nd].picnum = dpb[nd].largo ? (int32_t)dpb[nd].fn
                       : (dpb[nd].fn > s->frame_num ? (int32_t)dpb[nd].fn - (int32_t)maxfn : (int32_t)dpb[nd].fn);
        nd++;
    }
    cpoc = pp->CurrFieldOrderCnt[0] < pp->CurrFieldOrderCnt[1] ? pp->CurrFieldOrderCnt[0] : pp->CurrFieldOrderCnt[1];

    /* listas iniciales (8.2.4.2.1 y 8.2.4.2.3) */
    if (s->slice_type == 0) {
        for (i = 0; i < nd; i++) if (!dpb[i].largo) L0[n0++] = dpb[i];
        ordenar(L0, n0, pn_desc);
    } else if (s->slice_type == 1) {
        Ref an[16], de[16]; uint32_t na = 0, nde = 0;
        for (i = 0; i < nd; i++) {
            if (dpb[i].largo) continue;
            if (dpb[i].poc < cpoc) an[na++] = dpb[i]; else if (dpb[i].poc > cpoc) de[nde++] = dpb[i];
        }
        ordenar(an, na, poc_desc); ordenar(de, nde, poc_asc);
        for (i = 0; i < na; i++) L0[n0++] = an[i];
        for (i = 0; i < nde; i++) L0[n0++] = de[i];
        for (i = 0; i < nde; i++) L1[n1++] = de[i];
        for (i = 0; i < na; i++) L1[n1++] = an[i];
    }
    if (s->slice_type != 2) {
        Ref lp[16]; uint32_t nl = 0;
        for (i = 0; i < nd; i++) if (dpb[i].largo) lp[nl++] = dpb[i];
        ordenar(lp, nl, lt_asc);
        for (i = 0; i < nl; i++) { L0[n0++] = lp[i]; if (s->slice_type == 1) L1[n1++] = lp[i]; }
    }
    if (s->slice_type == 1 && n1 > 1 && n0 == n1) {
        int igual = 1; for (i = 0; i < n0; i++) if (L0[i].idx != L1[i].idx) igual = 0;
        if (igual) { Ref t = L1[0]; L1[0] = L1[1]; L1[1] = t; }
    }
    n0 = s->slice_type != 2 ? reordenar(s, 0, L0, n0, s->num_ref_l0, maxfn, dpb, nd) : 0;
    n1 = s->slice_type == 1 ? reordenar(s, 1, L1, n1, s->num_ref_l1, maxfn, dpb, nd) : 0;

    {   VspH264Pic *p = &x->p; VspH264Slice *t = &x->s; const VspPps *ps = &x->ps.pps[pps_id];
        const VspSlotDir *dc = &surf[cur];
        cero(p, sizeof *p); cero(t, sizeof *t);
        p->width_mbs = (uint16_t)(pp->wFrameWidthInMbsMinus1 + 1);
        p->height_map_units = (uint16_t)(pp->wFrameHeightInMbsMinus1 + 1);
        p->frame_mbs_only = 1; p->mbaff = 0;
        p->seq_scaling_present = 0; p->pic_scaling_present = ps->scaling_present;
        p->cabac = ps->cabac; p->transform_8x8 = ps->transform_8x8;
        p->weighted_pred = ps->weighted_pred; p->weighted_bipred_idc = ps->weighted_bipred_idc;
        p->pic_init_qp_minus26 = ps->pic_init_qp_minus26;
        p->chroma_qp_offset = ps->chroma_qp_offset; p->second_chroma_qp_offset = ps->second_chroma_qp_offset;
        for (l = 0; l < 6; l++) for (i = 0; i < 16; i++) p->scaling4x4[l][ZZ4[i]] = ps->scaling4x4[l][i];
        for (l = 0; l < 2; l++) for (i = 0; i < 64; i++) p->scaling8x8[l][ZZ8[i]] = ps->scaling8x8[l][i];
        p->poc_top = pp->CurrFieldOrderCnt[0]; p->poc_bottom = pp->CurrFieldOrderCnt[1];
        p->dst_y = dc->y; p->dst_uv = dc->uv; p->dst_mv = dc->mv[nslice % 3];
        t->type = s->slice_type == 0 ? VSP_SLICE_P : s->slice_type == 1 ? VSP_SLICE_B : VSP_SLICE_I;
        t->first_mb = s->first_mb; t->qp_delta = s->slice_qp_delta; t->disable_deblock = s->disable_deblock;
        t->alpha_div2 = s->alpha_div2; t->beta_div2 = s->beta_div2;
        t->direct_spatial = s->direct_spatial; t->cabac_init_idc = s->cabac_init_idc;
        t->num_ref_l0 = s->num_ref_l0; t->num_ref_l1 = s->num_ref_l1;
        for (i = 0; i < n0; i++) { const VspSlotDir *d = &surf[L0[i].idx];
            t->ref[0][i].y = d->y; t->ref[0][i].uv = d->uv; t->ref[0][i].mv = d->mv[0]; t->ref[0][i].poc = L0[i].poc; t->ref[0][i].id = L0[i].idx; }
        for (i = 0; i < n1; i++) { const VspSlotDir *d = &surf[L1[i].idx];
            t->ref[1][i].y = d->y; t->ref[1][i].uv = d->uv; t->ref[1][i].mv = d->mv[0]; t->ref[1][i].poc = L1[i].poc; t->ref[1][i].id = L1[i].idx; }
        t->luma_denom = s->luma_denom; t->chroma_denom = s->chroma_denom;
        for (l = 0; l < 2; l++) for (i = 0; i < 32; i++) { int k; for (k = 0; k < 3; k++) { t->w[l][i][k] = s->w[l][i][k]; t->o[l][i][k] = s->o[l][i][k]; } }
        t->stream_iova = stream_iova; t->data_len = vsp_h264_largo_rbsp(nal, len);
        out->n = 0;
        vsp_h264_bsm(out, stream_iova, 4, len, s->bits_cabecera);
        vsp_h264_slice(p, t, out, 1);   /* igual que el cerebro: tras el reset de cada trabajo se sube todo */
        vsp_h264_go(out);
        x->primera_vez = 0;
    }
    (void)cpoc;
    return 1;
}

int vsp_dxva_siguiente_nal(const uint8_t *buf, uint32_t len, uint32_t *pos, uint32_t *ini, uint32_t *largo)
{
    uint32_t i = *pos, j;
    while (i + 3 <= len && !(buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1)) i++;
    if (i + 3 > len) { *pos = len; return 0; }
    i += 3;
    for (j = i; j + 3 <= len; j++)
        if (buf[j] == 0 && buf[j + 1] == 0 && (buf[j + 2] == 1 || (buf[j + 2] == 0 && j + 3 < len && buf[j + 3] == 1))) break;
    if (j + 3 > len) j = len;
    *ini = i; *largo = j - i; *pos = j;
    while (*largo && buf[i + *largo - 1] == 0) (*largo)--;   /* ceros de relleno / del start code de 4 bytes */
    return *largo != 0;
}
