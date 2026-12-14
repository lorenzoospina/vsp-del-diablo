/*
 * vsp_h264.c - Programador de registros del VSP (Unisoc T618) para H.264. Ver vsp_h264.h.
 * Reglas validadas contra la libreria original en el emulador (MAPA_REGISTROS_H264.md).
 */
#include "vsp_h264.h"

extern const int8_t vsp_h264_cabac_mn[4][460][2];
extern const uint32_t vsp_h264_cavlc[69];

static void W(VspEscrituras *o, uint32_t off, uint32_t v)
{
    if (o->n < VSP_MAX_ESCRITURAS) { o->off[o->n] = (uint16_t)off; o->val[o->n] = v; o->n++; }
}

static int clip(int lo, int hi, int v) { return v < lo ? lo : v > hi ? hi : v; }

/* posicion del VSP (0..453) -> ctxIdx de la norma; -1 = valor fijo 0 (ctx 276, end_of_slice) */
static int ctx_de_pos(int i)
{
    if (i < 30)  return i + 3;      /* 3..32 */
    if (i < 270) return i + 6;      /* 36..275 */
    if (i == 270) return -1;
    if (i < 308) return i + 128;    /* 399..435 */
    if (i < 430) return i - 31;     /* 277..398 */
    return i + 6;                   /* 436..459 */
}

void vsp_h264_cabac_ctx(int es_I, int idc, int qp, uint8_t out[454])
{
    static const uint8_t ctx_I_8_17[10] = { 3, 4, 5, 4, 5, 6, 7, 8, 9, 10 };
    const int8_t (*tab)[2] = vsp_h264_cabac_mn[es_I ? 0 : 1 + (idc & 3) % 3];
    int q = clip(0, 51, qp);
    for (int i = 0; i < 454; i++) {
        int c = ctx_de_pos(i);
        if (c < 0) { out[i] = 0; continue; }
        if (es_I) {
            if (i >= 8 && i <= 17) c = ctx_I_8_17[i - 8];
            else if (c >= 11 && c <= 59) { out[i] = 1; continue; }   /* contextos solo P/B */
        } else if (c <= 10) { out[i] = 1; continue; }                /* contextos solo I */
        int pre = clip(1, 126, ((tab[c][0] * q) >> 4) + tab[c][1]);
        out[i] = (uint8_t)(pre <= 63 ? (63 - pre) << 1 : ((pre - 64) << 1) | 1);
    }
}

void vsp_h264_slice(const VspH264Pic *p, const VspH264Slice *s, VspEscrituras *o, int primera_vez)
{
    uint32_t Wm = p->width_mbs, Hm = p->height_map_units * (2u - p->frame_mbs_only);
    uint32_t mbaff = p->mbaff, nfmo = 1u - p->frame_mbs_only;
    int qp = 26 + p->pic_init_qp_minus26 + s->qp_delta;
    uint32_t scal = p->seq_scaling_present | p->pic_scaling_present;
    uint32_t fm = s->first_mb * (1 + mbaff);
    uint32_t nl0 = s->type == VSP_SLICE_I ? 0 : s->num_ref_l0;
    uint32_t nl1 = s->type == VSP_SLICE_B ? s->num_ref_l1 : 0;
    int pesos = (s->type == VSP_SLICE_P && p->weighted_pred) || (s->type == VSP_SLICE_B && p->weighted_bipred_idc == 1);
    int implicito = s->type == VSP_SLICE_B && p->weighted_bipred_idc == 2;
    int i, l;

    /* tabla CAVLC: fija, una vez por sesion (la libreria la sube al iniciar cada NAL con CAVLC) */
    if (primera_vez)            /* Samsung la sube siempre, tambien con CABAC */
        for (i = 0; i < 69; i++) W(o, 0x3000 + 4 * i, vsp_h264_cavlc[i]);

    /* registros/tablas internas que Samsung siempre limpia: si no, quedan con basura de la SRAM
     * (el reset del AHB no los borra) y la decodificacion falla en un macrobloque aleatorio */
    W(o, 0x1040, 0); W(o, 0x105C, 0);
    for (i = 0; i < 4; i++) W(o, 0x1184 + 4 * i, 0);
    W(o, 0x1198, 0);
    for (i = 0; i < 32; i++) W(o, 0x2000 + 4 * i, 0);
    for (i = 0; i < 3; i++) W(o, 0x3114 + 4 * i, 0);
    if (!pesos && !implicito) W(o, 0x1284, 0);

    /* direcciones del cuadro destino (modo lineal NV12) */
    W(o, 0x1088, p->dst_y >> 4);
    W(o, 0x108C, p->dst_uv >> 4);
    W(o, 0x1090, p->dst_mv >> 4);

    /* referencias: 32 entradas por lista, las vacias apuntan al cuadro actual */
    for (l = 0; l < 2; l++) {
        uint32_t n = l ? nl1 : nl0;
        for (i = 0; i < 32; i++) {
            const VspH264Ref *r = &s->ref[l][i];
            int ok = (uint32_t)i < n;
            W(o, 0x2400 + 0x80 * l + 4 * i, (ok ? r->y : p->dst_y) >> 4);
            W(o, 0x2500 + 0x80 * l + 4 * i, (ok ? r->uv : p->dst_uv) >> 4);
            W(o, 0x2600 + 0x80 * l + 4 * i, (ok ? r->mv : p->dst_mv) >> 4);
        }
    }

    /* parametros */
    W(o, 0x1020, 0x11000004u | ((uint32_t)s->type << 16) | (mbaff << 19) | (nfmo << 20));
    W(o, 0x1024, (Hm << 8) | Wm);
    W(o, 0x103C, 0x80000000u | ((uint32_t)(qp & 0x3F) << 25) | ((Wm * Hm) & 0xFFFF));
    W(o, 0x1044, ((uint32_t)p->cabac << 31) | (scal << 29) | (s->first_mb << 16) | ((fm / Wm) << 8) | (fm % Wm));
    W(o, 0x1048, ((uint32_t)(s->alpha_div2 * 2) & 0x1F) | (((uint32_t)(s->beta_div2 * 2) & 0x1F) << 5)
                 | ((uint32_t)s->direct_spatial << 11) | (1u << 12) | ((uint32_t)p->transform_8x8 << 13)
                 | ((uint32_t)p->cabac << 14) | ((uint32_t)(pesos || implicito) << 15) | ((uint32_t)p->weighted_pred << 16)
                 | ((uint32_t)p->weighted_bipred_idc << 17) | ((uint32_t)s->disable_deblock << 19) | (nfmo << 21));
    {
        uint32_t a0 = nl0 * (1 + mbaff), a1 = nl1 * (1 + mbaff);
        W(o, 0x104C, ((uint32_t)p->chroma_qp_offset & 0x1F) | (((uint32_t)p->second_chroma_qp_offset & 0x1F) << 5)
                     | (((nl0 - 1) & 0x1F) << 10) | (((nl1 - 1) & 0x1F) << 15) | (a0 << 20) | (a1 << 25));
    }
    W(o, 0x1050, (uint32_t)(p->poc_top < p->poc_bottom ? p->poc_top : p->poc_bottom));
    W(o, 0x1054, (uint32_t)p->poc_top);
    W(o, 0x1058, (uint32_t)p->poc_bottom);
    W(o, 0x1180, ((Hm * 16) << 16) | (Wm * 16));

    /* listas: IDs de 6 bits (5 por registro) y POCs */
    {
        uint32_t ids[2][15];
        for (l = 0; l < 2; l++) for (i = 0; i < 15; i++) {
            uint32_t v = 0;
            for (int k = 4; k >= 0; k--) {
                int idx = i * 5 + k;
                uint32_t n = l ? nl1 : nl0;
                v = (v << 6) | ((uint32_t)idx < n && idx < 32 ? (s->ref[l][idx].id & 0x3F) : 0x3F);
            }
            ids[l][i] = s->type == VSP_SLICE_I ? 0 : (v | 0xC0000000u);   /* Samsung: 0 en I */
        }
        {   /* sin significado conocido; Samsung: 0 en I, todo unos en P/B */
            uint32_t x = s->type == VSP_SLICE_I ? 0 : 0xFFFFFFFFu;
            W(o, 0x1060, 0); W(o, 0x1064, x);
            for (i = 0; i < 5; i++) W(o, 0x1160 + 4 * i, x);
        }
        W(o, 0x1068, ids[0][0]); W(o, 0x106C, ids[0][1]); W(o, 0x1070, ids[0][2]);
        W(o, 0x1074, ids[1][0]); W(o, 0x1078, ids[1][1]); W(o, 0x107C, ids[1][2]);
        for (l = 0; l < 2; l++) {
            uint32_t n = l ? nl1 : nl0;
            for (i = 0; i < 16; i++) W(o, 0x1200 + 0x40 * l + 4 * i, (uint32_t)i < n ? (uint32_t)s->ref[l][i].poc : 0);
        }
        uint32_t m0 = nl0 * (1 + mbaff), m1 = nl1 * (1 + mbaff);
        W(o, 0x1280, (~((1u << m0) - 1) & 0xFFFF) | ((~((1u << m1) - 1) & 0xFFFF) << 16));
        W(o, 0x2080, 0xFFFFFFFF);   /* constante en todas las pruebas (I/P/B) */
    }

    /* pesos */
    if (pesos) {
        W(o, 0x1284, ((uint32_t)s->chroma_denom << 8) | s->luma_denom);
        W(o, 0x2084, ((uint32_t)s->chroma_denom << 8) | s->luma_denom);
        for (l = 0; l < (s->type == VSP_SLICE_B ? 2 : 1); l++) {
            uint32_t base = l ? 0x2088 : 0x1288, n = l ? nl1 : nl0;
            for (i = 0; i < 32; i++) {
                int ok = (uint32_t)i < n;
                int wy = ok ? s->w[l][i][0] : 1 << s->luma_denom, wb = ok ? s->w[l][i][1] : 1 << s->chroma_denom, wr = ok ? s->w[l][i][2] : 1 << s->chroma_denom;
                int oy = ok ? s->o[l][i][0] : 0, ob = ok ? s->o[l][i][1] : 0, orr = ok ? s->o[l][i][2] : 0;
                W(o, base + 8 * i, ((uint32_t)wy & 0x1FF) | (((uint32_t)wb & 0x1FF) << 9) | (((uint32_t)wr & 0x1FF) << 18));
                W(o, base + 8 * i + 4, ((uint32_t)oy & 0xFF) | (((uint32_t)ob & 0xFF) << 8) | (((uint32_t)orr & 0xFF) << 16));
            }
        }
    } else if (implicito) {
        W(o, 0x1284, 0x505);
    }

    /* matrices de escalado: 0x1400 inter 4x4 (Y,Cb,Cr), 0x1440 intra 4x4, 0x1480 inter 8x8, 0x14C0 intra 8x8 */
    if (scal) {
        for (l = 0; l < 3; l++) for (i = 0; i < 4; i++) {
            const uint8_t *a = &p->scaling4x4[3 + l][4 * i], *b = &p->scaling4x4[l][4 * i];
            W(o, 0x1400 + 16 * l + 4 * i, a[0] | (a[1] << 8) | (a[2] << 16) | ((uint32_t)a[3] << 24));
            W(o, 0x1440 + 16 * l + 4 * i, b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24));
        }
        for (l = 0; l < 2; l++) for (i = 0; i < 16; i++) {
            const uint8_t *a = &p->scaling8x8[1 - l][4 * i];   /* 0x1480 inter, 0x14C0 intra */
            W(o, 0x1480 + 64 * l + 4 * i, a[0] | (a[1] << 8) | (a[2] << 16) | ((uint32_t)a[3] << 24));
        }
    }

    /* contextos CABAC */
    if (p->cabac) {
        uint8_t c[454];
        vsp_h264_cabac_ctx(s->type == VSP_SLICE_I, s->cabac_init_idc, qp, c);
        for (i = 0; i < 454; i++) W(o, 0x1800 + 4 * i, c[i]);
    }

    /* bitstream */
    W(o, 0x1080, s->stream_iova >> 4);
    W(o, 0x1084, s->stream_iova >> 4);
    W(o, 0x1034, s->data_len);
}

/* Lector de bits: apunta a la NAL (despues del start code) y salta los bits de la cabecera del slice
 * (cabecera NAL + slice_header, contados en RBSP; el hardware quita solo los bytes 0x03). */
void vsp_h264_bsm(VspEscrituras *o, uint32_t buf_iova, uint32_t off_nal, uint32_t len_nal, uint32_t bits_cabecera)
{
    /* elegir el codec ANTES de tocar el BSM: con 0x1020=4 (H.264) el lector quita los bytes de prevencion 00 00 03.
     * Despues de un reset 0x1020 vale 0 y el BSM lee los 03 como datos (falla en cuadros con muchos ceros). */
    W(o, 0x1028, 0);
    W(o, 0x1020, 4);
    W(o, 0x1080, buf_iova >> 4);
    W(o, 0x1084, buf_iova >> 4);
    W(o, 0x8008, 6);                                         /* limpiar */
    W(o, 0x8004, 0x80000000u | off_nal);                     /* desplazamiento, modo lectura */
    W(o, 0x8000, 0x80000000u | (off_nal + len_nal + 0x400)); /* largo + arrancar */
    while (bits_cabecera) {
        uint32_t n = bits_cabecera > 16 ? 16 : bits_cabecera;
        W(o, 0x8008, (n << 24) | 1);                         /* consumir n bits */
        bits_cabecera -= n;
    }
}

void vsp_h264_go(VspEscrituras *o)
{
    W(o, 0x1008, 0x7FF);        /* limpiar interrupciones */
    W(o, 0x1004, 0x1035);       /* mascara: fin de cuadro + errores */
    W(o, 0x00A0, 0xFF);         /* VAU: interrupciones del IOMMU */
    W(o, 0x1038, 0xFFFFF);      /* timeout del hardware */
    W(o, 0x1028, 1);            /* arrancar */
    W(o, 0x1030, 0xA);          /* GO */
}
