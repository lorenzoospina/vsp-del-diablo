/* Prueba de vsp_vp9.c contra los volcados de libvpx (hdr_NN, fc_NN, cnt_NN) y, opcional, escribe trabajos VSPN
 * con la misma disposicion que trabajos_vp9.py para compararlos byte a byte.
 * Uso: prueba video.ivf carpeta [trabajos.bin] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vsp_vp9.h"

static int leer_hdr(const char *dir, int f, VspVp9Cab *c, int *new_fb, int act[3])
{
    char n[600], l[600]; FILE *fp; int i;
    snprintf(n, sizeof n, "%s/hdr_%02d.txt", dir, f);
    if (!(fp = fopen(n, "r"))) return 0;
    memset(c, 0, sizeof *c);
    while (fgets(l, sizeof l, fp)) {
        char k[64]; int v[8] = {0}; int nn = sscanf(l, "%63s %d %d %d %d %d %d %d %d", k, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
        if (nn < 2 && strncmp(k, "seg_", 4)) continue;
#define K(s) (!strcmp(k, s))
        if (K("frame_type")) c->clave = v[0] == 0;
        else if (K("intra_only")) c->intra_only = v[0];
        else if (K("show_frame")) c->mostrar = v[0];
        else if (K("width")) c->ancho = v[0];
        else if (K("height")) c->alto = v[0];
        else if (K("base_qindex")) c->q_base = v[0];
        else if (K("y_dc_delta_q")) c->dq_y_dc = v[0];
        else if (K("uv_dc_delta_q")) c->dq_uv_dc = v[0];
        else if (K("uv_ac_delta_q")) c->dq_uv_ac = v[0];
        else if (K("filter_level")) c->nivel_lf = v[0];
        else if (K("sharpness")) c->nitidez = v[0];
        else if (K("mode_ref_delta_enabled")) c->lf_deltas = v[0];
        else if (K("ref_deltas")) for (i = 0; i < 4; i++) c->ref_deltas[i] = v[i];
        else if (K("mode_deltas")) for (i = 0; i < 2; i++) c->mode_deltas[i] = v[i];
        else if (K("seg_enabled")) c->seg_on = v[0];
        else if (K("seg_update_map")) c->seg_mapa = v[0];
        else if (K("seg_abs_delta")) c->seg_abs = v[0];
        else if (K("seg_temporal_update")) c->seg_temporal = v[0];
        else if (K("seg_tree_probs")) for (i = 0; i < 7; i++) c->seg_arbol[i] = v[i];
        else if (K("seg_pred_probs")) for (i = 0; i < 3; i++) c->seg_pred[i] = v[i];
        else if (k[0] == 's' && k[1] == 'e' && k[2] == 'g' && k[3] == '_' && k[4] >= '0' && k[4] <= '7' && !k[5]) {
            int s = k[4] - '0', m, d0, d1, d2, d3;
            if (sscanf(l, "%*s mask %d data %d %d %d %d", &m, &d0, &d1, &d2, &d3) == 5) {
                c->seg_mascara[s] = m; c->seg_datos[s][0] = d0; c->seg_datos[s][1] = d1; c->seg_datos[s][2] = d2; c->seg_datos[s][3] = d3;
            }
        }
        else if (K("interp_filter")) c->filtro_interp = v[0];
        else if (K("allow_hp")) c->alta_prec = v[0];
        else if (K("refresh_frame_context")) c->refrescar_ctx = v[0];
        else if (K("frame_parallel")) c->paralelo = v[0];
        else if (K("error_resilient")) c->err_res = v[0];
        else if (K("frame_context_idx")) c->idx_ctx = v[0];
        else if (K("reset_frame_context")) c->reset_ctx = v[0];
        else if (K("log2_tile_cols")) c->log2_tiles = v[0];
        else if (K("log2_tile_rows")) c->log2_filas = v[0];
        else if (K("first_partition_size")) c->tam_part1 = v[0];
        else if (K("uncomp_bytes")) c->bytes_cab = v[0];
        else if (K("sign_bias")) for (i = 0; i < 4; i++) c->signo_ref[i] = v[i];
        else if (K("new_fb_idx")) *new_fb = v[0];
        else if (K("active_ref_idx")) for (i = 0; i < 3; i++) act[i] = v[i];
    }
    fclose(fp);
    return 1;
}
static unsigned char *leer_todo(const char *n, long *t) { FILE *f = fopen(n, "rb"); unsigned char *b; if (!f) return 0; fseek(f, 0, 2); *t = ftell(f); fseek(f, 0, 0); b = malloc(*t + 1); fread(b, 1, *t, f); fclose(f); return b; }

static unsigned char *paq[4096]; static unsigned paq_n[4096]; static int npaq;
static void agregar(unsigned char *p, unsigned n) { if (!((p[0] >> 3) & 1)) { paq[npaq] = p; paq_n[npaq++] = n; } }
static unsigned al(unsigned x, unsigned a) { return (x + a - 1) / a * a; }

int main(int argc, char **argv)
{
    long t, pos = 32; unsigned char *d = leer_todo(argv[1], &t);
    static VspVp9Estado s; static uint32_t cont[VSP_VP9_NCONT]; static VspVp9Escr e;
    int f, malos_fc = 0, ncnt = 0; FILE *out = argc > 3 ? fopen(argv[3], "wb") : 0;
    unsigned W = 0, H = 0, YSZ = 0, SLOT = 0, IOVA = 0x20000000, PPA = 0x200000, SEG = 0x600000, BORDE = 0x680000, FR = 0x700000;
    long ntrab_pos = 0; unsigned ntrab = 0;
    while (pos + 12 <= t) {
        unsigned n = d[pos] | d[pos+1] << 8 | d[pos+2] << 16 | (unsigned)d[pos+3] << 24; unsigned char *p = d + pos + 12, b = p[n - 1];
        if ((b & 0xe0) == 0xc0) {
            unsigned nf = (b & 7) + 1, mag = ((b >> 3) & 3) + 1, ti = 2 + mag * nf, q = 0, i, k;
            if (n >= ti && p[n - ti] == b) {
                for (i = 0; i < nf; i++) { unsigned sz = 0; for (k = 0; k < mag; k++) sz |= (unsigned)p[n - ti + 1 + i * mag + k] << (8 * k); agregar(p + q, sz); q += sz; }
                pos += 12 + n; continue;
            }
        }
        agregar(p, n); pos += 12 + n;
    }
    vsp_vp9_reiniciar(&s);
    if (out) { fwrite("VSPN", 1, 4, out); unsigned z[2] = {0, 0}; ntrab_pos = 4; fwrite(z, 4, 2, out); }
    for (f = 0; f < npaq; f++) {
        VspVp9Cab c; int nfb = 0, act[3] = {0}, r; char nm[600]; long tf; unsigned char *fc; VspVp9Tile tl[64]; uint32_t nt, i;
        if (!leer_hdr(argv[2], f, &c, &nfb, act)) { printf("sin hdr %d\n", f); break; }
        if (!W) { W = c.ancho; H = c.alto; YSZ = al(W, 64) * al(H, 64); SLOT = al(YSZ * 3 / 2, 4096); }
        r = vsp_vp9_empezar(&s, &c, paq[f], paq_n[f]);
        snprintf(nm, sizeof nm, "%s/fc_%02d.bin", argv[2], f); fc = leer_todo(nm, &tf);
        if (r || !fc || memcmp(fc, s.fc, VSP_VP9_FC)) {
            int k, nd = 0, pr = -1; for (k = 0; k < VSP_VP9_FC && fc; k++) if (fc[k] != s.fc[k]) { nd++; if (pr < 0) pr = k; }
            printf("cuadro %d: r=%d fc distinto en %d bytes (primero %d: libvpx %d nuestro %d)\n", f, r, nd, pr, pr >= 0 ? fc[pr] : 0, pr >= 0 ? s.fc[pr] : 0); malos_fc++;
        }
        r = vsp_vp9_tiles(&c, paq[f], paq_n[f], tl, &nt);
        if (r) { printf("cuadro %d: tiles r=%d\n", f, r); return 1; }
        if (out) {
            VspVp9Dir dd; unsigned y = IOVA + FR + nfb * SLOT;
            dd.flujo = IOVA; dd.y = y; dd.uv = y + YSZ; dd.ppa = IOVA + PPA; dd.seg = IOVA + SEG; dd.borde = IOVA + BORDE;
            for (i = 0; i < 3; i++) { dd.ref_y[i] = IOVA + FR + act[i] * SLOT; dd.ref_uv[i] = dd.ref_y[i] + YSZ; }
            for (i = 0; i < nt; i++) {
                unsigned dm[2] = { i == nt - 1 ? y - IOVA : 0, i == nt - 1 ? YSZ * 3 / 2 : 0 }, sl[2] = { 0, paq_n[f] + 64 }, k;
                static unsigned char cero[64];
                vsp_vp9_trabajo(&s, &c, tl, i, &dd, &e);
                fwrite(dm, 4, 2, out); fwrite(sl, 4, 2, out); fwrite(paq[f], 1, paq_n[f], out); fwrite(cero, 1, 64, out);
                fwrite(&e.n, 4, 1, out); for (k = 0; k < e.n; k++) { unsigned ov[2] = { e.off[k], e.val[k] }; fwrite(ov, 4, 2, out); }
                ntrab++;
            }
        }
        snprintf(nm, sizeof nm, "%s/cnt_%02d.bin", argv[2], ncnt);
        if (!c.err_res && !c.paralelo) { long tc; unsigned char *cc = leer_todo(nm, &tc); if (!cc) { printf("falta %s\n", nm); return 1; } memcpy(cont, cc, sizeof cont); free(cc); ncnt++; vsp_vp9_terminar(&s, &c, cont); }
        else vsp_vp9_terminar(&s, &c, 0);
        free(fc);
    }
    if (out) { unsigned tam = FR + 12 * SLOT; fseek(out, ntrab_pos, 0); fwrite(&tam, 4, 1, out); fwrite(&ntrab, 4, 1, out); fclose(out); }
    printf("cuadros %d, fc distintos %d, trabajos %u\n", npaq, malos_fc, ntrab);
    return 0;
}
