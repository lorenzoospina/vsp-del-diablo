/* vsp_h264_dec.c - ver vsp_h264_dec.h. Traduccion de armar_h264.py (Proyecto WINSOC). */
#include "vsp_h264_dec.h"

static const uint8_t ZZ4[16] = { 0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15 };
static const uint8_t ZZ8[64] = { 0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
                                 35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };

static void cero(void *p, uint32_t n) { uint8_t *b = (uint8_t *)p; while (n--) *b++ = 0; }

void vsp_h264_dec_init(VspH264Dec *d) { cero(d, sizeof *d); d->primera_vez = 1; }

void vsp_h264_dec_buffers(VspH264Dec *d, uint32_t n, const VspSlotDir *dirs, uint32_t ancho_mbs, uint32_t alto_mbs)
{
    uint32_t i;
    if (n > VSP_MAX_SLOTS) n = VSP_MAX_SLOTS;
    d->nslots = n; d->ancho_mbs = ancho_mbs; d->alto_mbs = alto_mbs;
    for (i = 0; i < n; i++) { d->dir[i] = dirs[i]; d->libre[i] = 1; }
    d->ndpb = 0;
}

static int32_t picnum(const VspPic *p, uint32_t fn, uint32_t maxfn)
{
    return p->frame_num > fn ? (int32_t)p->frame_num - (int32_t)maxfn : (int32_t)p->frame_num;
}

static void quitar_dpb(VspH264Dec *d, uint32_t k)
{
    uint32_t i;
    d->pic[d->dpb[k]].en_dpb = 0;
    for (i = k; i + 1 < d->ndpb; i++) d->dpb[i] = d->dpb[i + 1];
    d->ndpb--;
}

/* marcado de referencias al terminar el cuadro actual (8.2.5) */
static void marcar(VspH264Dec *d)
{
    VspSlice *s = &d->sl_actual; VspPic *c = &d->pic[d->actual];
    const VspSps *sps = &d->ps.sps[d->ps.pps[s->pps_id].sps_id];
    uint32_t maxfn = 1u << sps->log2_max_frame_num, i, k; int mm5 = 0;
    if (!s->nal_ref_idc) return;
    if (s->idr) {
        while (d->ndpb) quitar_dpb(d, 0);
        if (s->long_term_reference) { c->largo = 1; c->lt_idx = 0; }
    } else if (s->adaptive_marking) {
        for (i = 0; i < s->nmmco; i++) {
            const VspMmco *m = &s->mmco[i];
            if (m->op == 1 || m->op == 3) {
                int32_t pn = (int32_t)c->frame_num - (int32_t)(m->a + 1);
                if (m->op == 3) for (k = 0; k < d->ndpb; k++) if (d->pic[d->dpb[k]].largo && d->pic[d->dpb[k]].lt_idx == m->b) { quitar_dpb(d, k); break; }
                for (k = 0; k < d->ndpb; k++) {
                    VspPic *p = &d->pic[d->dpb[k]];
                    if (!p->largo && picnum(p, c->frame_num, maxfn) == pn) {
                        if (m->op == 1) quitar_dpb(d, k); else { p->largo = 1; p->lt_idx = (uint8_t)m->b; }
                        break;
                    }
                }
            } else if (m->op == 2) {
                for (k = 0; k < d->ndpb; k++) if (d->pic[d->dpb[k]].largo && d->pic[d->dpb[k]].lt_idx == m->a) { quitar_dpb(d, k); break; }
            } else if (m->op == 4) {
                for (k = 0; k < d->ndpb;) if (d->pic[d->dpb[k]].largo && d->pic[d->dpb[k]].lt_idx + 1 > m->a) quitar_dpb(d, k); else k++;
            } else if (m->op == 5) {
                while (d->ndpb) quitar_dpb(d, 0);
                mm5 = 1;
            } else if (m->op == 6) {
                for (k = 0; k < d->ndpb; k++) if (d->pic[d->dpb[k]].largo && d->pic[d->dpb[k]].lt_idx == m->b) { quitar_dpb(d, k); break; }
                c->largo = 1; c->lt_idx = (uint8_t)m->b;
            }
        }
    } else {
        uint32_t maxr = sps->max_num_ref_frames ? sps->max_num_ref_frames : 1;
        if (d->ndpb >= maxr) {
            int mejor = -1; int32_t mn = 0x7FFFFFFF;
            for (k = 0; k < d->ndpb; k++) {
                VspPic *p = &d->pic[d->dpb[k]];
                if (!p->largo && picnum(p, c->frame_num, maxfn) < mn) { mn = picnum(p, c->frame_num, maxfn); mejor = (int)k; }
            }
            if (mejor >= 0) quitar_dpb(d, (uint32_t)mejor);
        }
    }
    if (mm5) { c->poc = 0; c->frame_num = 0; }
    if (d->ndpb < VSP_MAX_SLOTS) { d->dpb[d->ndpb++] = (uint8_t)d->actual; c->en_dpb = 1; }
    if (mm5) { d->prev_poc_msb = 0; d->prev_poc_lsb = c->poc; }
    else { d->prev_poc_msb = c->poc_msb; d->prev_poc_lsb = c->poc_lsb; }
}

static void terminar(VspH264Dec *d, VspCuadroListo *listo)
{
    uint32_t i;
    if (!d->hay_actual) return;
    marcar(d);
    listo->listo = 1; listo->slot = d->actual; listo->poc = d->pic[d->actual].poc;
    /* liberar los slots que ya no son referencia (el que se acaba de mostrar incluido: quien llama ya lo copio) */
    for (i = 0; i < d->nslots; i++) d->libre[i] = !d->pic[i].en_dpb;
    d->hay_actual = 0;
}

void vsp_h264_dec_fin(VspH264Dec *d, VspCuadroListo *listo) { listo->listo = 0; terminar(d, listo); }

/* ordenamientos simples (listas de <= 16) */
static void ordenar(uint8_t *v, uint32_t n, const int32_t *clave)
{
    uint32_t i, j;
    for (i = 1; i < n; i++) for (j = i; j > 0 && clave[v[j - 1]] > clave[v[j]]; j--) { uint8_t t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
}

/* 8.2.4.3: reordenamiento de una lista */
static uint32_t reordenar(VspH264Dec *d, const VspSlice *s, int X, uint8_t *L, uint32_t n, uint32_t nact, uint32_t maxfn)
{
    uint32_t i, k, idx = 0; int32_t pred = (int32_t)s->frame_num;
    if (n > nact) n = nact;
    for (i = 0; i < s->nmod[X]; i++) {
        const VspModLista *m = &s->mod[X][i]; int encontrado = -1;
        if (m->idc <= 1) {
            int32_t dd = (int32_t)m->valor + 1, pnn = m->idc == 0 ? pred - dd : pred + dd, pn;
            if (pnn < 0) pnn += (int32_t)maxfn; else if (pnn >= (int32_t)maxfn) pnn -= (int32_t)maxfn;
            pred = pnn; pn = pnn > (int32_t)s->frame_num ? pnn - (int32_t)maxfn : pnn;
            for (k = 0; k < d->ndpb; k++) { VspPic *p = &d->pic[d->dpb[k]]; if (!p->largo && picnum(p, s->frame_num, maxfn) == pn) { encontrado = d->dpb[k]; break; } }
        } else if (m->idc == 2) {
            for (k = 0; k < d->ndpb; k++) { VspPic *p = &d->pic[d->dpb[k]]; if (p->largo && p->lt_idx == m->valor) { encontrado = d->dpb[k]; break; } }
        }
        if (encontrado < 0) continue;
        {   /* insertar en idx y quitar el duplicado de mas adelante */
            uint8_t t[34]; uint32_t m2 = 0;
            for (k = 0; k < idx && k < n; k++) t[m2++] = L[k];
            t[m2++] = (uint8_t)encontrado;
            for (k = idx; k < n; k++) if (L[k] != (uint8_t)encontrado) t[m2++] = L[k];
            n = m2 > nact ? nact : m2;
            for (k = 0; k < n; k++) L[k] = t[k];
            idx++;
        }
    }
    return n;
}

int vsp_h264_dec_nal(VspH264Dec *d, const uint8_t *nal, uint32_t len, uint32_t stream_iova, VspEscrituras *out, VspCuadroListo *listo)
{
    VspSlice *s = &d->sl; const VspSps *sps; const VspPps *pps; VspPic *c;
    uint32_t maxfn, i, l, n0 = 0, n1 = 0; uint8_t L0[34], L1[34]; int32_t clave[VSP_MAX_SLOTS];
    int r;
    listo->listo = 0;
    r = vsp_h264_parse_nal(&d->ps, nal, len, s);
    if (r) return r;
    if ((nal[0] & 31) != 1 && (nal[0] & 31) != 5) return 0;
    pps = &d->ps.pps[s->pps_id]; sps = &d->ps.sps[pps->sps_id];
    if (!d->nslots || sps->width_mbs != d->ancho_mbs || sps->height_map_units != d->alto_mbs) return VSP_ERR_NO_SOPORTA;   /* buffers no cuadran */
    maxfn = 1u << sps->log2_max_frame_num;

    if (s->first_mb == 0) {                                  /* cuadro nuevo */
        int32_t top, bot, msb = 0, lsb = 0; int slot = -1;
        terminar(d, listo);
        if (s->idr) { d->prev_poc_msb = 0; d->prev_poc_lsb = 0; }
        if (sps->poc_type == 0) {
            int32_t maxl = 1 << sps->log2_max_poc_lsb; lsb = (int32_t)s->poc_lsb;
            if (lsb < d->prev_poc_lsb && d->prev_poc_lsb - lsb >= maxl / 2) msb = d->prev_poc_msb + maxl;
            else if (lsb > d->prev_poc_lsb && lsb - d->prev_poc_lsb > maxl / 2) msb = d->prev_poc_msb - maxl;
            else msb = d->prev_poc_msb;
            top = msb + lsb; bot = top + s->delta_poc_bottom;
        } else if (sps->poc_type == 2) {
            if (s->idr) d->frame_num_offset = 0;
            else if (d->prev_frame_num > s->frame_num) d->frame_num_offset += maxfn;
            top = bot = s->idr ? 0 : (int32_t)(2 * (d->frame_num_offset + s->frame_num)) - (s->nal_ref_idc ? 0 : 1);
        } else return VSP_ERR_NO_SOPORTA;                    /* POC tipo 1: pendiente */
        d->prev_frame_num = s->frame_num;
        for (i = 0; i < d->nslots; i++) if (d->libre[i] && !d->pic[i].en_dpb) { slot = (int)i; break; }
        if (slot < 0) return VSP_ERR_DATOS;                  /* sin buffers libres */
        d->libre[slot] = 0; d->actual = (uint32_t)slot; d->nslice = 0; d->hay_actual = 1;
        c = &d->pic[slot];
        c->en_dpb = 0; c->largo = 0; c->lt_idx = 0; c->frame_num = s->frame_num;
        c->top = top; c->bot = bot; c->poc = top < bot ? top : bot; c->poc_msb = msb; c->poc_lsb = sps->poc_type == 0 ? lsb : 0;
        d->sl_actual = *s;
    } else if (!d->hay_actual) return VSP_ERR_DATOS;         /* slice sin el primero */
    c = &d->pic[d->actual];

    /* listas de referencia iniciales (8.2.4.2) */
    for (i = 0; i < d->ndpb; i++) {
        uint8_t k = d->dpb[i];
        if (d->pic[k].largo) continue;
        if (s->slice_type == 0) clave[k] = -picnum(&d->pic[k], s->frame_num, maxfn);
    }
    if (s->slice_type == 0) {
        for (i = 0; i < d->ndpb; i++) if (!d->pic[d->dpb[i]].largo) L0[n0++] = d->dpb[i];
        ordenar(L0, n0, clave);
    } else if (s->slice_type == 1) {
        uint8_t antes[VSP_MAX_SLOTS], desp[VSP_MAX_SLOTS]; uint32_t na = 0, nd = 0;
        for (i = 0; i < d->ndpb; i++) {
            uint8_t k = d->dpb[i]; if (d->pic[k].largo) continue;
            if (d->pic[k].poc < c->poc) { antes[na++] = k; clave[k] = -d->pic[k].poc; }
            else if (d->pic[k].poc > c->poc) { desp[nd++] = k; clave[k] = d->pic[k].poc; }
        }
        ordenar(antes, na, clave); ordenar(desp, nd, clave);
        for (i = 0; i < na; i++) L0[n0++] = antes[i];
        for (i = 0; i < nd; i++) L0[n0++] = desp[i];
        for (i = 0; i < nd; i++) L1[n1++] = desp[i];
        for (i = 0; i < na; i++) L1[n1++] = antes[i];
    }
    if (s->slice_type != 2) {                                /* largo plazo al final, por LongTermFrameIdx */
        uint8_t lp[VSP_MAX_SLOTS]; uint32_t nl = 0;
        for (i = 0; i < d->ndpb; i++) { uint8_t k = d->dpb[i]; if (d->pic[k].largo) { lp[nl++] = k; clave[k] = d->pic[k].lt_idx; } }
        ordenar(lp, nl, clave);
        for (i = 0; i < nl; i++) { L0[n0++] = lp[i]; if (s->slice_type == 1) L1[n1++] = lp[i]; }
    }
    if (s->slice_type == 1 && n1 > 1 && n0 == n1) {
        int igual = 1; for (i = 0; i < n0; i++) if (L0[i] != L1[i]) igual = 0;
        if (igual) { uint8_t t = L1[0]; L1[0] = L1[1]; L1[1] = t; }
    }
    if (s->slice_type != 2) n0 = reordenar(d, s, 0, L0, n0, s->num_ref_l0, maxfn); else n0 = 0;
    if (s->slice_type == 1) n1 = reordenar(d, s, 1, L1, n1, s->num_ref_l1, maxfn); else n1 = 0;

    /* parametros para el programador de registros */
    {
        VspH264Pic *p = &d->p; VspH264Slice *t = &d->s; const VspSlotDir *dc = &d->dir[d->actual];
        cero(p, sizeof *p); cero(t, sizeof *t);
        p->width_mbs = sps->width_mbs; p->height_map_units = sps->height_map_units; p->frame_mbs_only = 1; p->mbaff = 0;
        p->seq_scaling_present = sps->scaling_present; p->cabac = pps->cabac; p->transform_8x8 = pps->transform_8x8;
        p->weighted_pred = pps->weighted_pred; p->weighted_bipred_idc = pps->weighted_bipred_idc; p->pic_scaling_present = pps->scaling_present;
        p->pic_init_qp_minus26 = pps->pic_init_qp_minus26; p->chroma_qp_offset = pps->chroma_qp_offset; p->second_chroma_qp_offset = pps->second_chroma_qp_offset;
        for (l = 0; l < 6; l++) for (i = 0; i < 16; i++) p->scaling4x4[l][ZZ4[i]] = pps->scaling4x4[l][i];
        for (l = 0; l < 2; l++) for (i = 0; i < 64; i++) p->scaling8x8[l][ZZ8[i]] = pps->scaling8x8[l][i];
        p->poc_top = c->top; p->poc_bottom = c->bot;
        p->dst_y = dc->y; p->dst_uv = dc->uv; p->dst_mv = dc->mv[d->nslice % 3];
        t->type = s->slice_type == 0 ? VSP_SLICE_P : s->slice_type == 1 ? VSP_SLICE_B : VSP_SLICE_I;
        t->first_mb = s->first_mb; t->qp_delta = s->slice_qp_delta; t->disable_deblock = s->disable_deblock;
        t->alpha_div2 = s->alpha_div2; t->beta_div2 = s->beta_div2; t->direct_spatial = s->direct_spatial; t->cabac_init_idc = s->cabac_init_idc;
        t->num_ref_l0 = s->num_ref_l0; t->num_ref_l1 = s->num_ref_l1;
        for (i = 0; i < n0; i++) { const VspSlotDir *r_ = &d->dir[L0[i]]; t->ref[0][i].y = r_->y; t->ref[0][i].uv = r_->uv; t->ref[0][i].mv = r_->mv[0]; t->ref[0][i].poc = d->pic[L0[i]].poc; t->ref[0][i].id = L0[i]; }
        for (i = 0; i < n1; i++) { const VspSlotDir *r_ = &d->dir[L1[i]]; t->ref[1][i].y = r_->y; t->ref[1][i].uv = r_->uv; t->ref[1][i].mv = r_->mv[0]; t->ref[1][i].poc = d->pic[L1[i]].poc; t->ref[1][i].id = L1[i]; }
        t->luma_denom = s->luma_denom; t->chroma_denom = s->chroma_denom;
        for (l = 0; l < 2; l++) for (i = 0; i < 32; i++) { int k; for (k = 0; k < 3; k++) { t->w[l][i][k] = s->w[l][i][k]; t->o[l][i][k] = s->o[l][i][k]; } }
        t->stream_iova = stream_iova; t->data_len = vsp_h264_largo_rbsp(nal, len);
        out->n = 0;
        vsp_h264_bsm(out, stream_iova, 4, len, s->bits_cabecera);
        vsp_h264_slice(p, t, out, 1);
        vsp_h264_go(out);
        d->primera_vez = 0;
    }
    d->nslice++;
    return 1;
}
