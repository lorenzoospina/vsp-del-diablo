# Pruebas en PC (sin tablet)

`dxva_vs_cerebro.c`: una "app falsa" arma los DXVA_PicParams_H264 desde el DPB del cerebro (vsp_h264_dec) y compara,
registro por registro, las escrituras del camino DXVA (vsp_h264_dxva) contra las del cerebro (ya validado bit a bit en la tablet).

```
ffmpeg -f lavfi -i testsrc2=size=320x240:rate=30 -t 3 -pix_fmt yuv420p -c:v libx264 -x264-params "weightp=2:bframes=3:direct=temporal:ref=5:slices=3:cqm=jvt" c.h264
L=vsp/lib; gcc -std=gnu99 -O1 -I$L -Ivideo/vdpu383/lib vsp/pruebas/dxva_vs_cerebro.c $L/vsp_h264_dxva.c $L/vsp_h264_dec.c $L/vsp_h264.c $L/vsp_h264_parse.c $L/vsp_h264_tablas.c -o cmp && ./cmp c.h264
```
Resultado (14-dic-2026): 900 slices en 5 videos (piramide B, 4 slices, pesos, direct temporal, CQM JVT, open-GOP, CAVLC 8 refs): 0 diferencias.
