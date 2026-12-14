/* vspdec.exe video.h264 salida.yuv mapa.txt
 * Decodificador H.264 COMPLETO corriendo en Windows (tablet): lee el video, lo parsea con NUESTRO codigo
 * (vsp_h264_parse + vsp_h264_dec + vsp_h264), y el VSP decodifica via \\.\WinsocVsp. Sin CRT. Proyecto WINSOC. */
#include "vsp_h264_dec.h"
typedef unsigned long DWORD; typedef unsigned int UINT; typedef void *HANDLE; typedef int BOOL; typedef unsigned long long U64;
typedef long long I64; typedef unsigned char BYTE;
#define WINAPI __stdcall
__declspec(dllimport) HANDLE WINAPI CreateFileA(const char *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
__declspec(dllimport) BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) void *WINAPI VirtualAlloc(void *, U64, DWORD, DWORD);
__declspec(dllimport) BOOL WINAPI DeviceIoControl(HANDLE, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *);
__declspec(dllimport) HANDLE WINAPI GetStdHandle(DWORD);
__declspec(dllimport) void WINAPI ExitProcess(UINT);
__declspec(dllimport) DWORD WINAPI GetLastError(void);
__declspec(dllimport) BOOL WINAPI QueryPerformanceCounter(I64 *);
__declspec(dllimport) BOOL WINAPI QueryPerformanceFrequency(I64 *);
__declspec(dllimport) BOOL WINAPI GetFileSizeEx(HANDLE, I64 *);
__declspec(dllimport) char *WINAPI GetCommandLineA(void);

/* el compilador puede pedir estas dos (copias de estructuras) */
void *memcpy(void *d, const void *s, unsigned long long n) { volatile BYTE *a = (volatile BYTE *)d; const volatile BYTE *b = (const volatile BYTE *)s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, unsigned long long n) { volatile BYTE *a = (volatile BYTE *)d; while (n--) *a++ = (BYTE)c; return d; }

#define CTL(n) ((0x22u << 16) | ((0x900u + (n)) << 2))
#define IOVA 0x20000000u
#define STREAM_MAX 0x100000u
typedef struct { U64 va; DWORD largo; DWORD iova; } MAPEO;
typedef struct { DWORD n, banderas; unsigned short off[1400]; DWORD val[1400]; } TRABAJO;   /* = VSP_TRABAJO del driver */

static HANDLE out;
static void P(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void H(DWORD v) { char b[11]; int i; b[0] = '0'; b[1] = 'x'; for (i = 0; i < 8; i++) b[2 + i] = "0123456789ABCDEF"[(v >> (28 - 4 * i)) & 15]; b[10] = 0; P(b); }
static void D(DWORD v) { char b[12]; int i = 11; b[i] = 0; do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v); P(b + i); }
static void Di(int v) { if (v < 0) { P("-"); D((DWORD)-v); } else D((DWORD)v); }
static void Fallar(const char *m, DWORD c) { P("ERROR: "); P(m); P(" "); H(c); P("\r\n"); ExitProcess(1); }

static VspH264Dec Dec; static VspEscrituras E; static TRABAJO T;
static HANDLE dev, fsal, fmapa; static BYTE *buf; static DWORD tam_y, ncuadros;
static char linea[64]; static DWORD cada = 1, ndec;

static void CuadroListo(const VspCuadroListo *L)
{
    DWORD w, n = 0, k; char *p = linea;
    if (!L->listo) return;
    if (ndec++ % cada) return;                   /* guardar solo 1 de cada N cuadros (se decodifican todos) */
    WriteFile(fsal, buf + (Dec.dir[L->slot].y - IOVA), tam_y * 3 / 2, &w, 0);
    /* mapa: "k poc slot offset" como dec_prueba */
    { DWORD v = ncuadros; char t[12]; int i = 11; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); for (; t[i]; i++) *p++ = t[i]; }
    *p++ = ' ';
    { int v = L->poc; char t[12]; int i = 11; t[i] = 0; if (v < 0) { *p++ = '-'; v = -v; } do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); for (; t[i]; i++) *p++ = t[i]; }
    *p++ = ' '; *p++ = (char)('0' + L->slot / 10); *p++ = (char)('0' + L->slot % 10); *p++ = ' ';
    { DWORD v = ncuadros * (tam_y * 3 / 2); for (k = 0; k < 8; k++) { DWORD x = (v >> (28 - 4 * k)) & 15; *p++ = "0123456789abcdef"[x]; } }
    *p++ = '\r'; *p++ = '\n'; n = (DWORD)(p - linea);
    WriteFile(fmapa, linea, n, &w, 0);
    ncuadros++;
}

static const char *Arg(char **c)
{
    char *s = *c, *r;
    while (*s == ' ') s++;
    if (*s == '"') { r = ++s; while (*s && *s != '"') s++; } else { r = s; while (*s && *s != ' ') s++; }
    if (*s) *s++ = 0;
    *c = s; return r;
}

void mainCRTStartup(void)
{
    char *cl = GetCommandLineA(); const char *a_video, *a_sal, *a_mapa;
    HANDLE h; I64 tam, fr, t0, t1, t_ini, t_vsp = 0, t_cpu = 0; BYTE *v; DWORD n, r; DWORD i, ini = 0, hay = 0, trabajos = 0, malos = 0;
    VspCuadroListo L;
    out = GetStdHandle((DWORD)-11); QueryPerformanceFrequency(&fr);
    Arg(&cl); a_video = Arg(&cl); a_sal = Arg(&cl); a_mapa = Arg(&cl);
    { const char *c = Arg(&cl); if (*c) { cada = 0; while (*c >= '0' && *c <= '9') cada = cada * 10 + (DWORD)(*c++ - '0'); if (!cada) cada = 1; } }
    if (!*a_video || !*a_sal || !*a_mapa) { P("uso: vspdec video.h264 salida.yuv mapa.txt\r\n"); ExitProcess(1); }
    h = CreateFileA(a_video, 0x80000000, 1, 0, 3, 0x80, 0);
    if (h == (HANDLE)-1 || !GetFileSizeEx(h, &tam) || tam <= 0 || tam > 512LL * 1024 * 1024) Fallar("no abre el video", GetLastError());
    v = (BYTE *)VirtualAlloc(0, (U64)tam + 16, 0x3000, 0x04);
    if (!v || !ReadFile(h, v, (DWORD)tam, &n, 0) || n != (DWORD)tam) Fallar("no lee el video", GetLastError());
    CloseHandle(h);
    fsal = CreateFileA(a_sal, 0x40000000, 0, 0, 2, 0x80, 0); fmapa = CreateFileA(a_mapa, 0x40000000, 0, 0, 2, 0x80, 0);
    if (fsal == (HANDLE)-1 || fmapa == (HANDLE)-1) Fallar("no crea la salida", GetLastError());
    dev = CreateFileA("\\\\.\\WinsocVsp", 0xC0000000, 0, 0, 3, 0, 0);
    if (dev == (HANDLE)-1) Fallar("no abre WinsocVsp", GetLastError());
    vsp_h264_dec_init(&Dec);
    QueryPerformanceCounter(&t_ini);
    /* recorrer las NAL (start codes 00 00 01) */
    for (i = 0; i + 2 < (DWORD)tam || hay; ) {
        DWORD j = i, fin;
        while (j + 2 < (DWORD)tam && !(v[j] == 0 && v[j + 1] == 0 && v[j + 2] == 1)) j++;
        if (j + 2 >= (DWORD)tam) j = (DWORD)tam;
        fin = (j < (DWORD)tam && j > 0 && v[j - 1] == 0) ? j - 1 : j;
        if (hay && fin > ini) {
            DWORD t = v[ini] & 31; int res;
            if ((t == 1 || t == 5) && !Dec.nslots) {          /* primer slice: memoria segun el SPS */
                VspSps *sp = 0; int k; MAPEO m; VspSlotDir dirs[VSP_MAX_SLOTS]; DWORD W, Hm, tam_mv, tam_slot, ns, total;
                for (k = 0; k < 32; k++) if (Dec.ps.sps[k].valido) { sp = &Dec.ps.sps[k]; break; }
                if (!sp) Fallar("slice sin SPS", 0);
                W = sp->width_mbs; Hm = sp->height_map_units;
                tam_y = W * Hm * 256; tam_mv = (W * Hm * 80 + 0xFFF) & ~0xFFFu;
                tam_slot = ((tam_y * 3 / 2 + 0xFFF) & ~0xFFFu) + 3 * tam_mv; ns = sp->max_num_ref_frames + 2u;
                total = (STREAM_MAX + ns * tam_slot + 0xFFFF) & ~0xFFFFu;
                buf = (BYTE *)VirtualAlloc(0, total, 0x3000, 0x04 | 0x200);
                if (!buf) Fallar("VirtualAlloc", GetLastError());
                m.va = (U64)buf; m.largo = total; m.iova = 0;
                if (!DeviceIoControl(dev, CTL(1), &m, sizeof m, &m, sizeof m, &r, 0) || m.iova != IOVA) Fallar("MAPEAR", GetLastError());
                for (k = 0; k < (int)ns; k++) {
                    DWORD b = IOVA + STREAM_MAX + (DWORD)k * tam_slot, z;
                    dirs[k].y = b; dirs[k].uv = b + tam_y;
                    for (z = 0; z < 3; z++) dirs[k].mv[z] = b + ((tam_y * 3 / 2 + 0xFFF) & ~0xFFFu) + z * tam_mv;
                }
                vsp_h264_dec_buffers(&Dec, ns, dirs, W, Hm);
                P("video "); D(W * 16); P("x"); D(Hm * 16); P(", "); D(ns); P(" buffers, "); D(total >> 20); P(" MB\r\n");
            }
            QueryPerformanceCounter(&t0);
            res = vsp_h264_dec_nal(&Dec, v + ini, fin - ini, IOVA, &E, &L);
            QueryPerformanceCounter(&t1); t_cpu += t1 - t0;
            if (res < 0) { P("NAL tipo "); D(t); P(" no soportada/invalida: "); Di(res); P("\r\n"); if (res != VSP_ERR_NO_SOPORTA) malos++; }
            CuadroListo(&L);                                  /* el cuadro anterior ya esta en memoria */
            if (res == 1) {
                DWORD k, sl = fin - ini;
                if (sl + 4 > STREAM_MAX) Fallar("NAL demasiado grande", sl);
                buf[0] = 0; buf[1] = 0; buf[2] = 0; buf[3] = 1;
                for (k = 0; k < sl; k++) buf[4 + k] = v[ini + k];
                for (k = 4 + sl; k < 4 + sl + 64 && k < STREAM_MAX; k++) buf[k] = 0;
                T.n = E.n; T.banderas = 0;
                for (k = 0; k < E.n; k++) { T.off[k] = E.off[k]; T.val[k] = E.val[k]; }
                QueryPerformanceCounter(&t0);
                if (!DeviceIoControl(dev, CTL(3), &T, sizeof T, &T, sizeof T, &r, 0)) Fallar("EJECUTAR", GetLastError());
                QueryPerformanceCounter(&t1); t_vsp += t1 - t0;
                if ((*(DWORD *)&T & 0x80000034) != 4) { malos++; P("trabajo "); D(trabajos); P(": INT_RAW "); H(*(DWORD *)&T); P("\r\n"); }
                trabajos++;
            }
        }
        if (j >= (DWORD)tam) { if (!hay) break; hay = 0; break; }
        ini = j + 3; i = j + 3; hay = 1;
    }
    vsp_h264_dec_fin(&Dec, &L); CuadroListo(&L);
    QueryPerformanceCounter(&t1);
    CloseHandle(fsal); CloseHandle(fmapa); CloseHandle(dev);
    P("cuadros decodificados "); D(ndec); P(", guardados "); D(ncuadros); P(", trabajos "); D(trabajos); P(", con error "); D(malos); P("\r\n");
    P("promedio por cuadro: VSP+driver "); D((DWORD)(t_vsp * 1000000 / fr / (trabajos ? trabajos : 1)));
    P(" us, cerebro (CPU) "); D((DWORD)(t_cpu * 1000000 / fr / (trabajos ? trabajos : 1)));
    P(" us, total "); D((DWORD)((t1 - t_ini) * 1000000 / fr / (ndec ? ndec : 1))); P(" us (incluye escribir el archivo)\r\n");
    ExitProcess(malos ? 2 : 0);
}
