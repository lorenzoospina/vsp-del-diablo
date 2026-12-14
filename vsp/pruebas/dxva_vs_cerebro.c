#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vsp_h264_dxva.h"
static uint8_t buf[8<<20];
int main(int c, char **v) {
  FILE *f = fopen(v[1], "rb"); uint32_t n = fread(buf, 1, sizeof buf, f), pos = 0, ini, lg; fclose(f);
  VspH264Dec *d = calloc(1, sizeof *d); VspDxva *x = calloc(1, sizeof *x);
  VspEscrituras *o1 = calloc(1, sizeof *o1), *o2 = calloc(1, sizeof *o2);
  V383_DXVA_PicParams_H264 *pp = calloc(1, sizeof *pp); V383_DXVA_Qmatrix_H264 qm; VspSlotDir surf[32];
  VspCuadroListo li; int bufs = 0, slices = 0, malos = 0;
  vsp_h264_dec_init(d); vsp_dxva_init(x);
  while (vsp_dxva_siguiente_nal(buf, n, &pos, &ini, &lg)) {
    const uint8_t *nal = buf + ini; int t = nal[0] & 31;
    if (!bufs && t >= 1 && t <= 5) {
      VspSps *s = NULL; for (int i = 0; i < 32; i++) if (d->ps.sps[i].valido) s = &d->ps.sps[i];
      VspSlotDir dd[17]; for (int i = 0; i < 17; i++) { dd[i].y = 0x100000*(i+1); dd[i].uv = dd[i].y + 0x80000; for (int k=0;k<3;k++) dd[i].mv[k] = 0x4000000 + 0x100000*i + 0x10000*k; }
      vsp_h264_dec_buffers(d, 17, dd, s->width_mbs, s->height_map_units); bufs = 1;
      memcpy(surf, dd, sizeof(VspSlotDir)*17);
    }
    int r = vsp_h264_dec_nal(d, nal, lg, 0x9000000, o1, &li);
    if (r != 1) { if (r < 0) printf("dec err %d\n", r); continue; }
    /* app falsa: PicParams desde el estado del cerebro */
    VspSlice *s = &d->sl; VspPps *P = &d->ps.pps[s->pps_id]; VspSps *S = &d->ps.sps[P->sps_id]; VspPic *c = &d->pic[d->actual];
    memset(pp, 0, sizeof *pp);
    pp->wFrameWidthInMbsMinus1 = S->width_mbs - 1; pp->wFrameHeightInMbsMinus1 = S->height_map_units - 1;
    pp->CurrPic.bPicEntry = d->actual; pp->num_ref_frames = S->max_num_ref_frames;
    V383_PP_SET(pp, V383_PP_CHROMA_FORMAT_IDC, 2, 1); V383_PP_SET(pp, V383_PP_FRAME_MBS_ONLY, 1, 1);
    V383_PP_SET(pp, V383_PP_WEIGHTED_PRED, 1, P->weighted_pred); V383_PP_SET(pp, V383_PP_WEIGHTED_BIPRED_IDC, 2, P->weighted_bipred_idc);
    V383_PP_SET(pp, V383_PP_TRANSFORM_8X8, 1, P->transform_8x8); V383_PP_SET(pp, V383_PP_CONSTRAINED_INTRA_PRED, 1, P->constrained_intra);
    for (int i = 0; i < 16; i++) pp->RefFrameList[i].bPicEntry = 0xFF;
    for (uint32_t i = 0; i < d->ndpb; i++) { VspPic *p = &d->pic[d->dpb[i]];
      pp->RefFrameList[i].bPicEntry = V383_PIC_ENTRY(d->dpb[i], p->largo); pp->FieldOrderCntList[i][0] = p->top; pp->FieldOrderCntList[i][1] = p->bot;
      pp->FrameNumList[i] = p->largo ? p->lt_idx : p->frame_num; pp->UsedForReferenceFlags |= 3u << (2*i); }
    pp->CurrFieldOrderCnt[0] = c->top; pp->CurrFieldOrderCnt[1] = c->bot;
    pp->pic_init_qs_minus26 = P->pic_init_qs_minus26; pp->chroma_qp_index_offset = P->chroma_qp_offset; pp->second_chroma_qp_index_offset = P->second_chroma_qp_offset;
    pp->pic_init_qp_minus26 = P->pic_init_qp_minus26; pp->num_ref_idx_l0_active_minus1 = P->num_ref_l0_default - 1; pp->num_ref_idx_l1_active_minus1 = P->num_ref_l1_default - 1;
    pp->frame_num = s->frame_num; pp->log2_max_frame_num_minus4 = S->log2_max_frame_num - 4; pp->pic_order_cnt_type = S->poc_type;
    pp->log2_max_pic_order_cnt_lsb_minus4 = S->log2_max_poc_lsb - 4; pp->delta_pic_order_always_zero_flag = S->delta_pic_order_always_zero;
    pp->direct_8x8_inference_flag = S->direct_8x8; pp->entropy_coding_mode_flag = P->cabac; pp->pic_order_present_flag = P->bottom_field_pic_order;
    pp->deblocking_filter_control_present_flag = P->deblocking_control; pp->redundant_pic_cnt_present_flag = P->redundant_pic_cnt_present;
    memcpy(qm.bScalingLists4x4, P->scaling4x4, 96); memcpy(qm.bScalingLists8x8, P->scaling8x8, 128);
    int r2 = vsp_dxva_h264_slice(x, pp, &qm, surf, nal, lg, 0x9000000, d->nslice - 1, o2);
    slices++;
    if (r2 != 1 || o1->n != o2->n || memcmp(o1->off, o2->off, o1->n*2) || memcmp(o1->val, o2->val, o1->n*4)) {
      malos++; if (malos < 4) { printf("slice %d distinto r2=%d n %u/%u\n", slices, r2, o1->n, o2->n);
        for (uint32_t i = 0; i < o1->n && i < o2->n; i++) if (o1->off[i]!=o2->off[i]||o1->val[i]!=o2->val[i]) { printf("  [%u] %04x=%08x vs %04x=%08x\n", i, o1->off[i], o1->val[i], o2->off[i], o2->val[i]); break; } }
    }
  }
  printf("%s: %d slices, %d distintos\n", v[1], slices, malos); return malos != 0;
}
