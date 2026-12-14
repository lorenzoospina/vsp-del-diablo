/* El puente DXVA alimentado por h264parse (tools/windows/vdectest: arma los PicParams como una app, con su
 * propio DPB e indices de superficie), comparado registro por registro contra el cerebro (vsp_h264_dec).
 * Los indices DXVA se traducen a los slots del cerebro para que direcciones e ids coincidan. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vsp_h264_dxva.h"
#include "h264parse.h"
static VspH264Dec *d; static VspDxva *x; static VspEscrituras *o1, *o2; static VspSlotDir dd[17];
static int mapa[128], bufs, slices, malos, errores;
static int cb(void *ctx, const H264Picture *pic)
{
  uint32_t pos = 0, ini, lg, ns = 0; VspCuadroListo li; (void)ctx;
  while (vsp_dxva_siguiente_nal(pic->stream, (uint32_t)pic->stream_len, &pos, &ini, &lg)) {
    const uint8_t *nal = pic->stream + ini; int t = nal[0] & 31;
    if (t != 1 && t != 5) continue;
    if (!bufs) { for (int i = 0; i < 17; i++) { dd[i].y = 0x100000*(i+1); dd[i].uv = dd[i].y + 0x80000; for (int k=0;k<3;k++) dd[i].mv[k] = 0x4000000 + 0x100000*i + 0x10000*k; }
      vsp_h264_dec_buffers(d, 17, dd, pic->pp.wFrameWidthInMbsMinus1 + 1, pic->pp.wFrameHeightInMbsMinus1 + 1); bufs = 1; }
    int r = vsp_h264_dec_nal(d, nal, lg, 0x9000000, o1, &li);
    if (r != 1) { printf("cerebro err %d\n", r); errores++; return 0; }
    if (ns == 0) mapa[V383_PIC_INDEX(pic->pp.CurrPic)] = (int)d->actual;
    V383_DXVA_PicParams_H264 pp = pic->pp;
    pp.CurrPic.bPicEntry = V383_PIC_ENTRY(mapa[V383_PIC_INDEX(pp.CurrPic)], 0);
    for (int i = 0; i < 16; i++) if (!V383_PIC_UNUSED(pp.RefFrameList[i]))
      pp.RefFrameList[i].bPicEntry = V383_PIC_ENTRY(mapa[V383_PIC_INDEX(pp.RefFrameList[i])], V383_PIC_FLAG(pp.RefFrameList[i]));
    int r2 = vsp_dxva_h264_slice(x, &pp, &pic->qm, dd, nal, lg, 0x9000000, ns, o2);
    slices++; ns++;
    if (r2 != 1 || o1->n != o2->n || memcmp(o1->off, o2->off, o1->n*2) || memcmp(o1->val, o2->val, o1->n*4)) {
      if (++malos < 4) { printf("slice %d distinto r2=%d n %u/%u\n", slices, r2, o1->n, o2->n);
        for (uint32_t i = 0; i < o1->n && i < o2->n; i++) if (o1->off[i]!=o2->off[i]||o1->val[i]!=o2->val[i]) { printf("  [%u] %04x=%08x vs %04x=%08x\n", i, o1->off[i], o1->val[i], o2->off[i], o2->val[i]); break; } }
    }
  }
  return 0;
}
static void sal(void *c, int s, unsigned di, int poc) { (void)c; (void)s; (void)di; (void)poc; }
int main(int c, char **v)
{
  static uint8_t buf[16<<20]; FILE *f = fopen(v[1], "rb"); uint32_t n = (uint32_t)fread(buf, 1, sizeof buf, f), pos = 0, ini, lg; fclose(f);
  d = calloc(1, sizeof *d); x = calloc(1, sizeof *x); o1 = calloc(1, sizeof *o1); o2 = calloc(1, sizeof *o2);
  vsp_h264_dec_init(d); vsp_dxva_init(x);
  { VspSlice s; while (vsp_dxva_siguiente_nal(buf, n, &pos, &ini, &lg)) { int t = buf[ini] & 31; if (t == 7 || t == 8) vsp_h264_parse_nal(&d->ps, buf + ini, lg, &s); } }
  H264Parser *p = calloc(1, sizeof *p); h264_init(p, sal, NULL);
  int rc = h264_run(p, buf, n, 0, cb, NULL);
  printf("%s: rc=%d, %d slices, %d distintos, %d errores\n", v[1], rc, slices, malos, errores);
  return malos || errores;
}
