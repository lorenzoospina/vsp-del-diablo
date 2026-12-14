/* vsppruebam: varios cuadros seguidos en el VSP. Lee C:\WINSOC\vsp\trabajos.bin, guarda C:\WINSOC\vsp\salidam.bin y mide tiempos. */
typedef unsigned long DWORD; typedef unsigned int UINT; typedef void *HANDLE; typedef int BOOL; typedef unsigned long long U64;
typedef unsigned short USHORT; typedef unsigned char BYTE; typedef long long I64;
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
#define CTL(n) ((0x22u << 16) | ((0x900u + (n)) << 2))
typedef struct { U64 va; DWORD largo; DWORD iova; } MAPEO;
typedef struct { DWORD n, frecuencia; USHORT off[1400]; DWORD val[1400]; } TRABAJO;
static HANDLE out;
static void P(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void H(DWORD v) { char b[11]; int i; b[0] = '0'; b[1] = 'x'; for (i = 0; i < 8; i++) b[2 + i] = "0123456789ABCDEF"[(v >> (28 - 4 * i)) & 15]; b[10] = 0; P(b); }
static void D(DWORD v) { char b[12]; int i = 11; b[i] = 0; do { b[--i] = '0' + v % 10; v /= 10; } while (v); P(b + i); }
static TRABAJO T; static BYTE f[24 * 1024 * 1024];
void mainCRTStartup(void)
{
    HANDLE d, h; BYTE *buf, *p; MAPEO m; DWORD n, i, k, r, tam, nt, raw, ok = 0; I64 fr, t0, t1, total = 0;
    out = GetStdHandle((DWORD)-11); QueryPerformanceFrequency(&fr);
    h = CreateFileA("C:\\WINSOC\\vsp\\trabajos.bin", 0x80000000, 1, 0, 3, 0x80, 0);
    if (h == (HANDLE)-1) { P("ERROR: trabajos.bin\r\n"); ExitProcess(1); }
    ReadFile(h, f, sizeof f, &n, 0); CloseHandle(h);
    if (f[0] != 'V' || (f[3] != 'M' && f[3] != 'N')) { P("ERROR: formato\r\n"); ExitProcess(2); }
    /* VSPN: cada trabajo empieza con (dump_off, dump_len): al terminar se copia esa zona (el cuadro listo) a salidam.bin */
    { HANDLE hs; int vspn = f[3] == 'N'; HANDLE so_ = 0;
    tam = *(DWORD *)(f + 4); nt = *(DWORD *)(f + 8); p = f + 12;
    T.frecuencia = tam >> 28; tam &= 0x0FFFFFFF;        /* bits altos de tam: banderas de prueba del driver (no frecuencias) */
    P("buffer "); D(tam / 1024); P(" KB, trabajos "); D(nt); P("\r\n");
    buf = (BYTE *)VirtualAlloc(0, tam, 0x3000, 0x04 | 0x200);
    if (!buf) { P("ERROR: VirtualAlloc\r\n"); ExitProcess(3); }
    for (i = 0; i < tam; i += 4) *(volatile DWORD *)(buf + i) = 0;
    d = CreateFileA("\\\\.\\WinsocVsp", 0xC0000000, 0, 0, 3, 0, 0);
    if (d == (HANDLE)-1) { P("ERROR: no abre WinsocVsp "); H(GetLastError()); P("\r\n"); ExitProcess(4); }
    m.va = (U64)buf; m.largo = tam; m.iova = 0;
    if (!DeviceIoControl(d, CTL(1), &m, sizeof m, &m, sizeof m, &r, 0) || m.iova != 0x20000000) { P("ERROR: MAPEAR\r\n"); ExitProcess(5); }
    if (vspn) so_ = CreateFileA("C:\\WINSOC\\vsp\\salidam.bin", 0x40000000, 0, 0, 2, 0x80, 0);
    for (k = 0; k < nt; k++) {
        DWORD doff = 0, dlen = 0, so, sl;
        if (vspn) { doff = *(DWORD *)p; dlen = *(DWORD *)(p + 4); p += 8; }
        so = *(DWORD *)p; sl = *(DWORD *)(p + 4); p += 8;
        for (i = 0; i < sl; i += 4) *(volatile DWORD *)(buf + so + i) = *(DWORD *)(p + i);
        p += sl; T.n = *(DWORD *)p; p += 4;
        if (T.n > 1400) { P("ERROR: trabajo grande\r\n"); ExitProcess(6); }
        T.frecuencia = *(DWORD *)(f + 4) >> 28;
        for (i = 0; i < T.n; i++) { T.off[i] = (USHORT)((DWORD *)p)[2 * i]; T.val[i] = ((DWORD *)p)[2 * i + 1]; }
        p += 8 * T.n;
        QueryPerformanceCounter(&t0);
        if (!DeviceIoControl(d, CTL(3), &T, sizeof T, &T, sizeof T, &r, 0)) { P("ERROR: EJECUTAR "); H(GetLastError()); P("\r\n"); ExitProcess(7); }
        QueryPerformanceCounter(&t1); total += t1 - t0;
        raw = *(DWORD *)&T;
        P("cuadro "); D(k); P(": INT_RAW "); H(raw); P("  "); D((DWORD)((t1 - t0) * 1000000 / fr)); P(" us");
        P((raw & 0x80000000) ? "  TIMEOUT\r\n" : (raw & 0x30) ? "  ERROR\r\n" : (raw & 4) ? "  ok\r\n" : "  ?\r\n");
        if ((raw & 0x80000034) == 4) ok++;
        { DWORD *g = (DWORD *)&T, j; P("    mb="); H(g[1]); P(" bsm18="); H(g[2]); P(" bits="); H(g[3]); P(" vau40..6C:");
          for (j = 5; j < 17; j++) { P(" "); H(g[j]); } P(" vauA0..AC:"); for (j = 17; j < 21; j++) { P(" "); H(g[j]); }
          P(" 1018="); H(g[21]); P(" 101C="); H(g[22]); P(" 1124="); H(g[23]); P("\r\n"); }
        if (vspn && dlen && so_ != (HANDLE)-1) WriteFile(so_, buf + doff, dlen, &n, 0);
    }
    if (vspn) { CloseHandle(so_); P("listos "); D(ok); P(" de "); D(nt); P(", promedio "); D((DWORD)(total * 1000000 / fr / (nt ? nt : 1))); P(" us por trabajo\r\nsalidam.bin (cuadros) guardado\r\n"); CloseHandle(d); ExitProcess(0); }
    hs = 0; (void)hs; }
    P("listos "); D(ok); P(" de "); D(nt); P(", promedio "); D((DWORD)(total * 1000000 / fr / (nt ? nt : 1))); P(" us por cuadro (incluye llamada al driver)\r\n");
    h = CreateFileA("C:\\WINSOC\\vsp\\salidam.bin", 0x40000000, 0, 0, 2, 0x80, 0);
    if (h != (HANDLE)-1) { WriteFile(h, buf, tam, &n, 0); CloseHandle(h); P("salidam.bin guardado\r\n"); }
    CloseHandle(d); ExitProcess(0);
}
