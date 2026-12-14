/*
 * WinsocVspMft.dll - Decodificador H.264 de Media Foundation sobre el VSP de la Unisoc T618 (Proyecto WINSOC).
 * MFT sincrono (IMFTransform): entrada MFVideoFormat_H264 (Annex B, como la entrega la fuente MP4 de Media Foundation),
 * salida NV12 en orden de presentacion. El cerebro (vsp_h264_parse + vsp_h264_dec + vsp_h264) corre aqui, en modo
 * usuario; el kernel (\\.\WinsocVsp) solo enciende el VSP, traduce memoria (IOMMU) y ejecuta los trabajos.
 * Si algo no se puede (ancho > 1920, entrelazado, el VSP ocupado), el MFT se niega y Windows usa su decodificador.
 * Sin CRT. Registro: regsvr32 WinsocVspMft.dll (MFTRegister + preferido para H.264).
 */
#define COBJMACROS
#define CINTERFACE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <stddef.h>
#include "vsp_h264_dec.h"
#include <arm_neon.h>

/* {5E1B2C3A-7D4F-4A8B-9C61-0B57A11C0DE5} */
DEFINE_GUID(CLSID_WinsocVspMft, 0x5e1b2c3a, 0x7d4f, 0x4a8b, 0x9c, 0x61, 0x0b, 0x57, 0xa1, 0x1c, 0x0d, 0xe5);
DEFINE_GUID(IID_IUnknown, 0x00000000, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
DEFINE_GUID(IID_IMFTransform, 0xbf94c121, 0x5b05, 0x4e6f, 0x80, 0x00, 0xba, 0x59, 0x89, 0x61, 0x41, 0x4d);
DEFINE_GUID(IID_IMFMediaEventGenerator, 0x2cd0bd52, 0xbcd5, 0x4b89, 0xb6, 0x2c, 0xea, 0xdc, 0x0c, 0x03, 0x1e, 0x7d);
DEFINE_GUID(IID_IMFShutdown, 0x97ec2ea4, 0x0e42, 0x4937, 0x97, 0xac, 0x9d, 0x6d, 0x32, 0x88, 0x24, 0xe1);
DEFINE_GUID(IID_IClassFactory, 0x00000001, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
int memcmp(const void *a, const void *b, size_t n) { const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b; for (; n; n--, x++, y++) if (*x != *y) return *x - *y; return 0; }
static const WCHAR CLSID_TXT[] = L"{5E1B2C3A-7D4F-4A8B-9C61-0B57A11C0DE5}";

void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n)
{   /* rapido para los cuadros: de a 8 bytes */
    unsigned char *a = (unsigned char *)d; const unsigned char *b = (const unsigned char *)s;
    if ((((size_t)a | (size_t)b) & 7) == 0) { while (n >= 64) { const unsigned long long *x = (const unsigned long long *)b; unsigned long long *y = (unsigned long long *)a;
        y[0] = x[0]; y[1] = x[1]; y[2] = x[2]; y[3] = x[3]; y[4] = x[4]; y[5] = x[5]; y[6] = x[6]; y[7] = x[7]; a += 64; b += 64; n -= 64; } }
    { volatile unsigned char *va = a; while (n--) *va++ = *b++; }
    return d;
}
void *memset(void *d, int c, size_t n) { volatile unsigned char *a = (volatile unsigned char *)d; while (n--) *a++ = (unsigned char)c; return d; }
void *memmove(void *d, const void *s, size_t n)
{
    volatile unsigned char *a = (volatile unsigned char *)d; const unsigned char *b = (const unsigned char *)s;
    if (a < b) while (n--) *a++ = *b++; else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
int _fltused = 0;

/* ---- interfaz con el driver (winsocvsp.h) ---- */
#define CTL(n) ((0x22u << 16) | ((0x900u + (n)) << 2))
typedef struct { unsigned long long va; DWORD largo; DWORD iova; } MAPEO;
typedef struct { DWORD n, banderas; unsigned short off[1400]; DWORD val[1400]; } TRABAJO;
typedef struct { DWORD iova, largo, op; } CACHEOP;      /* IOCTL 5: 1 = limpiar (CPU -> VSP), 2 = invalidar (VSP -> CPU) */
#define STREAM_MAX 0x100000u
#define MAX_PEND 20

static HMODULE g_mod; static volatile LONG g_obj, g_lock;

/* ---- registro de diagnostico: C:\WINSOC\vsp\mft_log.txt (si se puede; en apps encerradas no) ---- */
static void Log(const char *s)
{
    HANDLE h = CreateFileA("C:\\WINSOC\\vsp\\mft_log.txt", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_ALWAYS, 0, 0);
    DWORD n = 0, w; if (h == INVALID_HANDLE_VALUE) return;
    while (s[n]) n++;
    WriteFile(h, s, n, &w, 0); WriteFile(h, "\r\n", 2, &w, 0); CloseHandle(h);
}
static void LogN(const char *s, long long v)
{
    char b[160]; int i = 0, j; char t[24]; int k = 0; unsigned long long u = v < 0 ? (unsigned long long)-v : (unsigned long long)v;
    while (s[i] && i < 120) { b[i] = s[i]; i++; }
    b[i++] = ' '; if (v < 0) b[i++] = '-';
    do { t[k++] = (char)('0' + u % 10); u /= 10; } while (u);
    for (j = k - 1; j >= 0; j--) b[i++] = t[j];
    b[i] = 0; Log(b);
}

/* ---- el MFT ---- */
typedef struct { IMFSample *s; int poc; } Pend;
typedef struct Mft {
    IMFTransform iface;
    IMFMediaEventGenerator gen;                   /* MFT asincrono (de "hardware") */
    IMFShutdown apagar;
    IMFAttributes *attr; IMFMediaEventQueue *cola;
    int pedidos, drenando, apagado;               /* NeedInput pendientes; drenando hasta entregar todo */
    volatile LONG ref;
    CRITICAL_SECTION cs;
    IMFMediaType *tin, *tout;
    UINT32 ancho, alto, ancho_a, alto_a;          /* visible y alineado a 16 */
    UINT64 fps;                                   /* MF_MT_FRAME_RATE */
    /* VSP */
    HANDLE dev; BYTE *buf; DWORD buf_tam, iova, tam_y;
    VspH264Dec dec; VspEscrituras esc; TRABAJO trab;
    int listo_dec, error;
    /* tiempos por slot (el PTS de la muestra donde empezo cada cuadro) */
    LONGLONG pts_slot[VSP_MAX_SLOTS], dur_slot[VSP_MAX_SLOTS]; LONGLONG pts_in, dur_in; int hay_pts;
    /* reordenamiento por POC y salida */
    Pend pend[MAX_PEND]; int npend, prof;
    IMFSample *listos[MAX_PEND * 2]; int nlistos;
    int cuadros, avisados;
} Mft;

static const GUID g_cero = { 0 };
#define M(p) ((Mft *)(p))
#define DESDE_GEN(p) ((Mft *)((BYTE *)(p) - offsetof(Mft, gen)))
#define DESDE_APAGAR(p) ((Mft *)((BYTE *)(p) - offsetof(Mft, apagar)))
static void PedirEntrada(Mft *m)
{
    IMFMediaEvent *e;
    if (!m->cola || m->apagado) return;
    if (SUCCEEDED(MFCreateMediaEvent(METransformNeedInput, &g_cero, S_OK, 0, &e))) {
        IMFMediaEvent_SetUINT32(e, &MF_EVENT_MFT_INPUT_STREAM_ID, 0);
        IMFMediaEventQueue_QueueEvent(m->cola, e); IMFMediaEvent_Release(e); m->pedidos++;
    }
}
static void AvisarSalida(Mft *m)
{
    IMFMediaEvent *e;
    if (!m->cola || m->apagado) return;
    if (SUCCEEDED(MFCreateMediaEvent(METransformHaveOutput, &g_cero, S_OK, 0, &e))) { IMFMediaEventQueue_QueueEvent(m->cola, e); IMFMediaEvent_Release(e); }
}
static void AvisarDrenado(Mft *m)
{
    IMFMediaEvent *e;
    if (!m->cola || m->apagado) return;
    if (SUCCEEDED(MFCreateMediaEvent(METransformDrainComplete, &g_cero, S_OK, 0, &e))) {
        IMFMediaEvent_SetUINT32(e, &MF_EVENT_MFT_INPUT_STREAM_ID, 0);
        IMFMediaEventQueue_QueueEvent(m->cola, e); IMFMediaEvent_Release(e);
    }
}
static int Bloqueado(Mft *m) { UINT32 u = 0; if (!m->attr) return 0; IMFAttributes_GetUINT32(m->attr, &MF_TRANSFORM_ASYNC_UNLOCK, &u); return !u; }
#define CHEQUEAR(m) do { if (Bloqueado(m)) return MF_E_TRANSFORM_ASYNC_LOCKED; if ((m)->apagado) return MF_E_SHUTDOWN; } while (0)

static void LiberarVsp(Mft *m)
{
    if (m->dev && m->dev != INVALID_HANDLE_VALUE) CloseHandle(m->dev);   /* el driver desmapea al cerrar */
    m->dev = 0;
    if (m->buf) VirtualFree(m->buf, 0, MEM_RELEASE);
    m->buf = 0; m->listo_dec = 0;
}
static void VaciarColas(Mft *m)
{
    int i;
    for (i = 0; i < m->npend; i++) IMFSample_Release(m->pend[i].s);
    for (i = 0; i < m->nlistos; i++) IMFSample_Release(m->listos[i]);
    m->npend = m->nlistos = 0;
}

/* Copia desde la memoria del VSP (sin cache): lecturas NEON de 64 bytes, mucho mas rapidas que de a 8. */
static void CopiarRapido(BYTE *d, const BYTE *s, DWORD n)
{
    while (n >= 64) { uint8x16x4_t v = vld1q_u8_x4(s); vst1q_u8_x4(d, v); s += 64; d += 64; n -= 64; }
    while (n--) *d++ = *s++;
}

/* Copia el cuadro terminado (slot) a una muestra NV12 nueva y lo pone en la cola de reordenamiento. */
static void Cache(Mft *m, DWORD iova, DWORD largo, DWORD op)
{
    CACHEOP c; DWORD r; c.iova = iova; c.largo = largo; c.op = op;
    DeviceIoControl(m->dev, CTL(5), &c, sizeof c, 0, 0, &r, 0);
}
static void CuadroListo(Mft *m, const VspCuadroListo *L)
{
    IMFSample *s = 0; IMFMediaBuffer *b = 0; BYTE *p; DWORD cap; DWORD tam = m->ancho_a * m->alto_a * 3 / 2;
    if (!L->listo) return;
    if (FAILED(MFCreateSample(&s)) || FAILED(MFCreateMemoryBuffer(tam, &b))) { if (s) IMFSample_Release(s); m->error = 1; return; }
    if (SUCCEEDED(IMFMediaBuffer_Lock(b, &p, &cap, 0))) {
        const BYTE *src = m->buf + (m->dec.dir[L->slot].y - m->iova);
        Cache(m, m->dec.dir[L->slot].y, m->tam_y * 3 / 2, 2);       /* lo que escribio el VSP, sin datos viejos de la cache */
        /* el VSP escribe Y (tam_y) y UV seguidos, con el mismo ancho alineado: una sola copia */
        CopiarRapido(p, src, m->tam_y); CopiarRapido(p + m->ancho_a * m->alto_a, src + m->tam_y, m->tam_y / 2);
        IMFMediaBuffer_Unlock(b); IMFMediaBuffer_SetCurrentLength(b, tam);
    }
    IMFSample_AddBuffer(s, b); IMFMediaBuffer_Release(b);
    IMFSample_SetSampleTime(s, m->pts_slot[L->slot]);
    if (m->dur_slot[L->slot] > 0) IMFSample_SetSampleDuration(s, m->dur_slot[L->slot]);
    if (m->npend >= MAX_PEND) {                       /* no deberia pasar: sacar el menor */
        m->listos[m->nlistos++] = m->pend[0].s; memmove(&m->pend[0], &m->pend[1], (--m->npend) * sizeof(Pend));
    }
    {   /* insertar ordenado por POC */
        int i = m->npend;
        while (i > 0 && m->pend[i - 1].poc > L->poc) { m->pend[i] = m->pend[i - 1]; i--; }
        m->pend[i].s = s; m->pend[i].poc = L->poc; m->npend++;
    }
    while (m->npend > m->prof && m->nlistos < MAX_PEND * 2) {
        m->listos[m->nlistos++] = m->pend[0].s; m->npend--;
        { int i; for (i = 0; i < m->npend; i++) m->pend[i] = m->pend[i + 1]; }
    }
    m->cuadros++;
}
static void SoltarPendientes(Mft *m)
{
    int i;
    for (i = 0; i < m->npend && m->nlistos < MAX_PEND * 2; i++) m->listos[m->nlistos++] = m->pend[i].s;
    m->npend = 0;
}

/* Primer slice: con el SPS ya leido, reservar memoria, abrir y mapear el VSP. */
static int PrepararVsp(Mft *m)
{
    VspSps *sp = 0; int k; MAPEO mp; DWORD r, W, H, tam_mv, tam_slot, ns, z; VspSlotDir dirs[VSP_MAX_SLOTS];
    for (k = 0; k < 32; k++) if (m->dec.ps.sps[k].valido) { sp = &m->dec.ps.sps[k]; break; }
    if (!sp) return 0;
    W = sp->width_mbs; H = sp->height_map_units;
    if (W * 16 > 1920 || H * 16 > 1088 || W * 16 != m->ancho_a || H * 16 != m->alto_a) { LogN("tamano no soportado/distinto", W * 16); return 0; }
    m->tam_y = W * H * 256; tam_mv = (W * H * 80 + 0xFFF) & ~0xFFFu;
    tam_slot = ((m->tam_y * 3 / 2 + 0xFFF) & ~0xFFFu) + 3 * tam_mv; ns = sp->max_num_ref_frames + 2u;
    m->buf_tam = (STREAM_MAX + ns * tam_slot + 0xFFFF) & ~0xFFFFu;
    m->dev = CreateFileW(L"\\\\.\\WinsocVsp", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    if (m->dev == INVALID_HANDLE_VALUE) { m->dev = 0; LogN("no abre WinsocVsp, error", GetLastError()); return 0; }
    m->buf = (BYTE *)VirtualAlloc(0, m->buf_tam, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);   /* CON cache: el driver mantiene la coherencia */
    if (!m->buf) { LiberarVsp(m); return 0; }
    mp.va = (unsigned long long)m->buf; mp.largo = m->buf_tam; mp.iova = 0;
    if (!DeviceIoControl(m->dev, CTL(1), &mp, sizeof mp, &mp, sizeof mp, &r, 0) || !mp.iova) { LogN("MAPEAR fallo", GetLastError()); LiberarVsp(m); return 0; }
    m->iova = mp.iova;
    for (k = 0; k < (int)ns; k++) {
        DWORD b = m->iova + STREAM_MAX + (DWORD)k * tam_slot;
        dirs[k].y = b; dirs[k].uv = b + m->tam_y;
        for (z = 0; z < 3; z++) dirs[k].mv[z] = b + ((m->tam_y * 3 / 2 + 0xFFF) & ~0xFFFu) + z * tam_mv;
    }
    vsp_h264_dec_buffers(&m->dec, ns, dirs, W, H);
    m->prof = sp->max_num_ref_frames ? sp->max_num_ref_frames : 1;
    if (m->prof > MAX_PEND - 2) m->prof = MAX_PEND - 2;
    m->listo_dec = 1;
    LogN("VSP listo, ancho", W * 16); LogN("  alto", H * 16); LogN("  buffers", ns);
    return 1;
}

/* Una NAL (sin start code). */
static HRESULT UnaNal(Mft *m, const BYTE *nal, DWORD len)
{
    VspCuadroListo L; int r, t, k; DWORD w;
    if (!len) return S_OK;
    t = nal[0] & 31;
    if ((t == 1 || t == 5) && !m->listo_dec && !PrepararVsp(m)) return MF_E_UNSUPPORTED_FORMAT;
    if ((t == 1 || t == 5) && len + 4 > STREAM_MAX) return E_FAIL;
    r = vsp_h264_dec_nal(&m->dec, nal, len, m->iova, &m->esc, &L);
    if (r < 0 && r != VSP_ERR_NO_SOPORTA) { LogN("NAL invalida, tipo", t); }
    if (r == VSP_ERR_NO_SOPORTA) { LogN("NAL no soportada, tipo", t); return MF_E_UNSUPPORTED_FORMAT; }
    CuadroListo(m, &L);
    if (t == 5 && (nal[1] & 0x80)) SoltarPendientes(m);  /* IDR: el POC vuelve a 0, sale todo lo anterior */
    if (r == 1) {
        if ((nal[1] & 0x80) && m->hay_pts) { m->pts_slot[m->dec.actual] = m->pts_in; m->dur_slot[m->dec.actual] = m->dur_in; }
        m->buf[0] = 0; m->buf[1] = 0; m->buf[2] = 0; m->buf[3] = 1;
        memcpy(m->buf + 4, nal, len); memset(m->buf + 4 + len, 0, 64);
        Cache(m, m->iova, 4 + len + 64, 1);                          /* que el VSP vea la NAL */
        m->trab.n = m->esc.n; m->trab.banderas = 0;
        for (k = 0; k < (int)m->esc.n; k++) { m->trab.off[k] = m->esc.off[k]; m->trab.val[k] = m->esc.val[k]; }
        if (!DeviceIoControl(m->dev, CTL(3), &m->trab, sizeof m->trab, &m->trab, sizeof m->trab, &w, 0)) { LogN("EJECUTAR fallo", GetLastError()); return E_FAIL; }
        if ((*(DWORD *)&m->trab & 0x80000034) != 4) LogN("VSP INT_RAW", *(DWORD *)&m->trab);
    }
    return S_OK;
}
/* Un bloque Annex B (varias NAL con start codes). */
static HRESULT Bloque(Mft *m, const BYTE *d, DWORD n)
{
    DWORD i = 0, ini = 0; int hay = 0; HRESULT hr = S_OK;
    for (;;) {
        DWORD j = i, fin;
        while (j + 2 < n && !(d[j] == 0 && d[j + 1] == 0 && d[j + 2] == 1)) j++;
        if (j + 2 >= n) j = n;
        fin = (j < n && j > 0 && d[j - 1] == 0) ? j - 1 : j;
        if (hay && fin > ini) { hr = UnaNal(m, d + ini, fin - ini); if (FAILED(hr)) return hr; }
        if (j >= n) break;
        ini = j + 3; i = j + 3; hay = 1;
    }
    return hr;
}

/* ---- IUnknown ---- */
static HRESULT STDMETHODCALLTYPE QI(IMFTransform *t, REFIID iid, void **pp)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IMFTransform)) { *pp = t; IMFTransform_AddRef(t); return S_OK; }
    if (IsEqualIID(iid, &IID_IMFMediaEventGenerator)) { *pp = &M(t)->gen; IMFTransform_AddRef(t); return S_OK; }
    if (IsEqualIID(iid, &IID_IMFShutdown)) { *pp = &M(t)->apagar; IMFTransform_AddRef(t); return S_OK; }
    *pp = 0; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE AddRef(IMFTransform *t) { return (ULONG)InterlockedIncrement(&M(t)->ref); }
static ULONG STDMETHODCALLTYPE Release(IMFTransform *t)
{
    Mft *m = M(t); LONG r = InterlockedDecrement(&m->ref);
    if (r == 0) {
        VaciarColas(m); LiberarVsp(m);
        if (m->tin) IMFMediaType_Release(m->tin);
        if (m->tout) IMFMediaType_Release(m->tout);
        if (m->cuadros) LogN("MFT cerrado, cuadros decodificados por el VSP:", m->cuadros);
        if (m->cola) { IMFMediaEventQueue_Shutdown(m->cola); IMFMediaEventQueue_Release(m->cola); }
        if (m->attr) IMFAttributes_Release(m->attr);
        DeleteCriticalSection(&m->cs); VirtualFree(m, 0, MEM_RELEASE); InterlockedDecrement(&g_obj);
    }
    return (ULONG)r;
}

/* ---- IMFTransform ---- */
static HRESULT STDMETHODCALLTYPE GetStreamLimits(IMFTransform *t, DWORD *a, DWORD *b, DWORD *c, DWORD *d) { *a = *b = *c = *d = 1; return S_OK; }
static HRESULT STDMETHODCALLTYPE GetStreamCount(IMFTransform *t, DWORD *a, DWORD *b) { *a = *b = 1; return S_OK; }
static HRESULT STDMETHODCALLTYPE GetStreamIDs(IMFTransform *t, DWORD a, DWORD *b, DWORD c, DWORD *d) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE GetInputStreamInfo(IMFTransform *t, DWORD id, MFT_INPUT_STREAM_INFO *i)
{
    if (id) return MF_E_INVALIDSTREAMNUMBER;
    i->hnsMaxLatency = 0; i->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES | MFT_INPUT_STREAM_DOES_NOT_ADDREF;
    i->cbSize = 0; i->cbMaxLookahead = 0; i->cbAlignment = 0; return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetOutputStreamInfo(IMFTransform *t, DWORD id, MFT_OUTPUT_STREAM_INFO *i)
{
    Mft *m = M(t);
    if (id) return MF_E_INVALIDSTREAMNUMBER;
    i->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER | MFT_OUTPUT_STREAM_FIXED_SAMPLE_SIZE | MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
    i->cbSize = m->ancho_a * m->alto_a * 3 / 2; i->cbAlignment = 0; return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetAttributes(IMFTransform *t, IMFAttributes **a)
{
    Mft *m = M(t); if (!a) return E_POINTER; if (!m->attr) return E_NOTIMPL;
    *a = m->attr; IMFAttributes_AddRef(m->attr); return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetInputStreamAttributes(IMFTransform *t, DWORD id, IMFAttributes **a) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE GetOutputStreamAttributes(IMFTransform *t, DWORD id, IMFAttributes **a) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE DeleteInputStream(IMFTransform *t, DWORD id) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE AddInputStreams(IMFTransform *t, DWORD n, DWORD *ids) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE GetInputAvailableType(IMFTransform *t, DWORD id, DWORD k, IMFMediaType **pp)
{
    IMFMediaType *mt; if (id) return MF_E_INVALIDSTREAMNUMBER; if (k > 0) return MF_E_NO_MORE_TYPES;
    if (FAILED(MFCreateMediaType(&mt))) return E_OUTOFMEMORY;
    IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video); IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    *pp = mt; return S_OK;
}
static HRESULT TipoSalida(Mft *m, IMFMediaType **pp)
{
    IMFMediaType *mt; MFVideoArea a;
    if (FAILED(MFCreateMediaType(&mt))) return E_OUTOFMEMORY;
    IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video); IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_SIZE, ((UINT64)m->ancho_a << 32) | m->alto_a);
    if (m->fps) IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_RATE, m->fps);
    IMFMediaType_SetUINT64(mt, &MF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1);
    IMFMediaType_SetUINT32(mt, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT32(mt, &MF_MT_DEFAULT_STRIDE, m->ancho_a);
    IMFMediaType_SetUINT32(mt, &MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    IMFMediaType_SetUINT32(mt, &MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    IMFMediaType_SetUINT32(mt, &MF_MT_SAMPLE_SIZE, m->ancho_a * m->alto_a * 3 / 2);
    memset(&a, 0, sizeof a); a.Area.cx = (LONG)m->ancho; a.Area.cy = (LONG)m->alto;
    IMFMediaType_SetBlob(mt, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&a, sizeof a);
    IMFMediaType_SetBlob(mt, &MF_MT_GEOMETRIC_APERTURE, (UINT8 *)&a, sizeof a);
    *pp = mt; return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetOutputAvailableType(IMFTransform *t, DWORD id, DWORD k, IMFMediaType **pp)
{
    Mft *m = M(t); HRESULT hr;
    if (id) return MF_E_INVALIDSTREAMNUMBER; if (!m->tin) return MF_E_TRANSFORM_TYPE_NOT_SET; if (k > 0) return MF_E_NO_MORE_TYPES;
    EnterCriticalSection(&m->cs); hr = TipoSalida(m, pp); LeaveCriticalSection(&m->cs); return hr;
}
static HRESULT STDMETHODCALLTYPE SetInputType(IMFTransform *t, DWORD id, IMFMediaType *mt, DWORD fl)
{
    Mft *m = M(t); GUID g; UINT64 fs = 0; UINT32 il = 0;
    if (id) return MF_E_INVALIDSTREAMNUMBER;
    if (!mt) { if (!(fl & MFT_SET_TYPE_TEST_ONLY)) { EnterCriticalSection(&m->cs); if (m->tin) IMFMediaType_Release(m->tin); m->tin = 0; LeaveCriticalSection(&m->cs); } return S_OK; }
    if (FAILED(IMFMediaType_GetGUID(mt, &MF_MT_MAJOR_TYPE, &g)) || !IsEqualGUID(&g, &MFMediaType_Video)) { Log("rechazo: no es video"); return MF_E_INVALIDMEDIATYPE; }
    if (FAILED(IMFMediaType_GetGUID(mt, &MF_MT_SUBTYPE, &g)) || !(IsEqualGUID(&g, &MFVideoFormat_H264) || IsEqualGUID(&g, &MFVideoFormat_H264_ES))) { LogN("rechazo: subtipo", g.Data1); return MF_E_INVALIDMEDIATYPE; }
    if (FAILED(IMFMediaType_GetUINT64(mt, &MF_MT_FRAME_SIZE, &fs))) { Log("rechazo: sin MF_MT_FRAME_SIZE"); return MF_E_INVALIDMEDIATYPE; }
    if ((UINT32)(fs >> 32) == 0 || (UINT32)(fs >> 32) > 1920 || (UINT32)fs == 0 || (UINT32)fs > 1088) return MF_E_UNSUPPORTED_D3D_TYPE;   /* limite del VSP */
    if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &MF_MT_INTERLACE_MODE, &il)) && il != MFVideoInterlace_Progressive && il != MFVideoInterlace_Unknown && il != MFVideoInterlace_MixedInterlaceOrProgressive) return MF_E_INVALIDMEDIATYPE;
    {   /* el VSP debe existir: si el driver no esta, que Windows use su decodificador */
        HANDLE h = CreateFileW(L"\\\\.\\WinsocVsp", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
        DWORD e = GetLastError();
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        else if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) { Log("rechazo: no esta el driver WinsocVsp"); return MF_E_INVALIDMEDIATYPE; }
        else LogN("aviso: WinsocVsp no se pudo abrir para probar, error", e);
    }
    if (fl & MFT_SET_TYPE_TEST_ONLY) return S_OK;
    EnterCriticalSection(&m->cs);
    if (m->tin) IMFMediaType_Release(m->tin);
    m->tin = mt; IMFMediaType_AddRef(mt);
    m->ancho = (UINT32)(fs >> 32); m->alto = (UINT32)fs; m->ancho_a = (m->ancho + 15) & ~15u; m->alto_a = (m->alto + 15) & ~15u;
    m->fps = 0; IMFMediaType_GetUINT64(mt, &MF_MT_FRAME_RATE, &m->fps);
    if (m->tout) { IMFMediaType_Release(m->tout); m->tout = 0; }
    LeaveCriticalSection(&m->cs);
    LogN("SetInputType H.264, ancho", m->ancho); LogN("  alto", m->alto);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE SetOutputType(IMFTransform *t, DWORD id, IMFMediaType *mt, DWORD fl)
{
    Mft *m = M(t); GUID g; UINT64 fs = 0;
    if (id) return MF_E_INVALIDSTREAMNUMBER;
    if (!mt) { if (!(fl & MFT_SET_TYPE_TEST_ONLY)) { EnterCriticalSection(&m->cs); if (m->tout) IMFMediaType_Release(m->tout); m->tout = 0; LeaveCriticalSection(&m->cs); } return S_OK; }
    if (!m->tin) return MF_E_TRANSFORM_TYPE_NOT_SET;
    if (FAILED(IMFMediaType_GetGUID(mt, &MF_MT_SUBTYPE, &g)) || !IsEqualGUID(&g, &MFVideoFormat_NV12)) return MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(IMFMediaType_GetUINT64(mt, &MF_MT_FRAME_SIZE, &fs)) && ((UINT32)(fs >> 32) != m->ancho_a || (UINT32)fs != m->alto_a)) return MF_E_INVALIDMEDIATYPE;
    if (fl & MFT_SET_TYPE_TEST_ONLY) return S_OK;
    EnterCriticalSection(&m->cs);
    if (m->tout) IMFMediaType_Release(m->tout);
    m->tout = mt; IMFMediaType_AddRef(mt);
    LeaveCriticalSection(&m->cs);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetInputCurrentType(IMFTransform *t, DWORD id, IMFMediaType **pp)
{
    Mft *m = M(t); if (id) return MF_E_INVALIDSTREAMNUMBER; if (!m->tin) return MF_E_TRANSFORM_TYPE_NOT_SET;
    *pp = m->tin; IMFMediaType_AddRef(m->tin); return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetOutputCurrentType(IMFTransform *t, DWORD id, IMFMediaType **pp)
{
    Mft *m = M(t); if (id) return MF_E_INVALIDSTREAMNUMBER; if (!m->tout) return MF_E_TRANSFORM_TYPE_NOT_SET;
    *pp = m->tout; IMFMediaType_AddRef(m->tout); return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetInputStatus(IMFTransform *t, DWORD id, DWORD *f)
{
    Mft *m = M(t); if (id) return MF_E_INVALIDSTREAMNUMBER;
    *f = m->nlistos ? 0 : MFT_INPUT_STATUS_ACCEPT_DATA; return S_OK;
}
static HRESULT STDMETHODCALLTYPE GetOutputStatus(IMFTransform *t, DWORD *f) { *f = M(t)->nlistos ? MFT_OUTPUT_STATUS_SAMPLE_READY : 0; return S_OK; }
static HRESULT STDMETHODCALLTYPE SetOutputBounds(IMFTransform *t, LONGLONG a, LONGLONG b) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE ProcessEvent(IMFTransform *t, DWORD id, IMFMediaEvent *e) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE ProcessMessage(IMFTransform *t, MFT_MESSAGE_TYPE msg, ULONG_PTR p)
{
    Mft *m = M(t); VspCuadroListo L;
    CHEQUEAR(m);
    EnterCriticalSection(&m->cs);
    switch (msg) {
    case MFT_MESSAGE_COMMAND_FLUSH:
        VaciarColas(m);
        {   /* empezar de nuevo con el mismo VSP, buffers y SPS/PPS (despues de un salto se espera una IDR) */
            uint32_t i;
            m->dec.hay_actual = 0; m->dec.ndpb = 0; m->dec.prev_poc_msb = m->dec.prev_poc_lsb = 0;
            m->dec.prev_frame_num = m->dec.frame_num_offset = 0;
            for (i = 0; i < VSP_MAX_SLOTS; i++) { m->dec.pic[i].en_dpb = 0; m->dec.libre[i] = i < m->dec.nslots; }
            m->error = 0;
        }
        m->pedidos = 0; m->avisados = 0; m->drenando = 0;
        break;
    case MFT_MESSAGE_COMMAND_DRAIN:
        if (m->listo_dec) { vsp_h264_dec_fin(&m->dec, &L); CuadroListo(m, &L); }
        SoltarPendientes(m);
        if (m->nlistos) { int i; m->drenando = 1; for (i = m->avisados; i < m->nlistos; i++) AvisarSalida(m); m->avisados = m->nlistos; }
        else AvisarDrenado(m);
        m->pedidos = 0;
        break;
    case MFT_MESSAGE_NOTIFY_START_OF_STREAM:
        if (m->pedidos <= 0) PedirEntrada(m);
        break;
    default: break;
    }
    LeaveCriticalSection(&m->cs);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ProcessInput(IMFTransform *t, DWORD id, IMFSample *s, DWORD fl)
{
    Mft *m = M(t); IMFMediaBuffer *b = 0; BYTE *p; DWORD n; HRESULT hr; LONGLONG v;
    CHEQUEAR(m);
    if (id) return MF_E_INVALIDSTREAMNUMBER;
    if (!m->tin || !m->tout) return MF_E_TRANSFORM_TYPE_NOT_SET;
    EnterCriticalSection(&m->cs);
    if (m->pedidos <= 0) { LeaveCriticalSection(&m->cs); return MF_E_NOTACCEPTING; }
    m->pedidos--;
    if (m->error) { LeaveCriticalSection(&m->cs); return E_FAIL; }
    m->hay_pts = SUCCEEDED(IMFSample_GetSampleTime(s, &v)); m->pts_in = m->hay_pts ? v : 0;
    m->dur_in = SUCCEEDED(IMFSample_GetSampleDuration(s, &v)) ? v : 0;
    if (!m->listo_dec && m->cuadros == 0) {                  /* SPS/PPS del contenedor (MP4), una vez */
        UINT32 tam = 0; BYTE blob[512];
        if (SUCCEEDED(IMFMediaType_GetBlobSize(m->tin, &MF_MT_MPEG_SEQUENCE_HEADER, &tam)) && tam && tam <= sizeof blob &&
            SUCCEEDED(IMFMediaType_GetBlob(m->tin, &MF_MT_MPEG_SEQUENCE_HEADER, blob, sizeof blob, &tam)))
            Bloque(m, blob, tam);
    }
    hr = IMFSample_ConvertToContiguousBuffer(s, &b);
    if (SUCCEEDED(hr)) {
        hr = IMFMediaBuffer_Lock(b, &p, 0, &n);
        if (SUCCEEDED(hr)) { hr = Bloque(m, p, n); IMFMediaBuffer_Unlock(b); }
        IMFMediaBuffer_Release(b);
    }
    if (FAILED(hr)) { m->error = 1; LogN("ProcessInput fallo", hr); }
    else if (m->nlistos) { int i; for (i = 0; i < m->nlistos; i++) AvisarSalida(m); m->avisados = m->nlistos; }
    else PedirEntrada(m);
    LeaveCriticalSection(&m->cs);
    return hr;
}
static HRESULT STDMETHODCALLTYPE ProcessOutput(IMFTransform *t, DWORD fl, DWORD n, MFT_OUTPUT_DATA_BUFFER *o, DWORD *st)
{
    Mft *m = M(t); int i;
    CHEQUEAR(m);
    *st = 0;
    if (n != 1 || !o) return E_INVALIDARG;
    EnterCriticalSection(&m->cs);
    if (!m->nlistos) { LeaveCriticalSection(&m->cs); return MF_E_TRANSFORM_NEED_MORE_INPUT; }
    o[0].pSample = m->listos[0]; o[0].dwStatus = 0; o[0].pEvents = 0;
    for (i = 1; i < m->nlistos; i++) m->listos[i - 1] = m->listos[i];
    m->nlistos--; if (m->avisados) m->avisados--;
    if (!m->nlistos) { if (m->drenando) { m->drenando = 0; AvisarDrenado(m); } else if (m->pedidos <= 0) PedirEntrada(m); }
    LeaveCriticalSection(&m->cs);
    return S_OK;
}

static IMFTransformVtbl g_vt = {
    QI, AddRef, Release, GetStreamLimits, GetStreamCount, GetStreamIDs, GetInputStreamInfo, GetOutputStreamInfo,
    GetAttributes, GetInputStreamAttributes, GetOutputStreamAttributes, DeleteInputStream, AddInputStreams,
    GetInputAvailableType, GetOutputAvailableType, SetInputType, SetOutputType, GetInputCurrentType, GetOutputCurrentType,
    GetInputStatus, GetOutputStatus, SetOutputBounds, ProcessEvent, ProcessMessage, ProcessInput, ProcessOutput
};


static HRESULT STDMETHODCALLTYPE G_QI(IMFMediaEventGenerator *g, REFIID i, void **pp) { return QI(&DESDE_GEN(g)->iface, i, pp); }
static ULONG STDMETHODCALLTYPE G_AddRef(IMFMediaEventGenerator *g) { return AddRef(&DESDE_GEN(g)->iface); }
static ULONG STDMETHODCALLTYPE G_Release(IMFMediaEventGenerator *g) { return Release(&DESDE_GEN(g)->iface); }
static HRESULT STDMETHODCALLTYPE G_GetEvent(IMFMediaEventGenerator *g, DWORD f, IMFMediaEvent **e) { Mft *m = DESDE_GEN(g); if (m->apagado) return MF_E_SHUTDOWN; return IMFMediaEventQueue_GetEvent(m->cola, f, e); }
static HRESULT STDMETHODCALLTYPE G_BeginGetEvent(IMFMediaEventGenerator *g, IMFAsyncCallback *c, IUnknown *st) { Mft *m = DESDE_GEN(g); if (m->apagado) return MF_E_SHUTDOWN; return IMFMediaEventQueue_BeginGetEvent(m->cola, c, st); }
static HRESULT STDMETHODCALLTYPE G_EndGetEvent(IMFMediaEventGenerator *g, IMFAsyncResult *r, IMFMediaEvent **e) { Mft *m = DESDE_GEN(g); if (m->apagado) return MF_E_SHUTDOWN; return IMFMediaEventQueue_EndGetEvent(m->cola, r, e); }
static HRESULT STDMETHODCALLTYPE G_QueueEvent(IMFMediaEventGenerator *g, MediaEventType t, REFGUID x, HRESULT h, const PROPVARIANT *v) { Mft *m = DESDE_GEN(g); if (m->apagado) return MF_E_SHUTDOWN; return IMFMediaEventQueue_QueueEventParamVar(m->cola, t, x, h, v); }
static IMFMediaEventGeneratorVtbl g_genvt = { G_QI, G_AddRef, G_Release, G_GetEvent, G_BeginGetEvent, G_EndGetEvent, G_QueueEvent };
static HRESULT STDMETHODCALLTYPE S_QI(IMFShutdown *x, REFIID i, void **pp) { return QI(&DESDE_APAGAR(x)->iface, i, pp); }
static ULONG STDMETHODCALLTYPE S_AddRef(IMFShutdown *x) { return AddRef(&DESDE_APAGAR(x)->iface); }
static ULONG STDMETHODCALLTYPE S_Release(IMFShutdown *x) { return Release(&DESDE_APAGAR(x)->iface); }
static HRESULT STDMETHODCALLTYPE S_Shutdown(IMFShutdown *x)
{
    Mft *m = DESDE_APAGAR(x);
    EnterCriticalSection(&m->cs);
    if (!m->apagado) { m->apagado = 1; if (m->cola) IMFMediaEventQueue_Shutdown(m->cola); VaciarColas(m); LiberarVsp(m); }
    LeaveCriticalSection(&m->cs);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE S_GetStatus(IMFShutdown *x, MFSHUTDOWN_STATUS *st) { if (!DESDE_APAGAR(x)->apagado) return MF_E_INVALIDREQUEST; *st = MFSHUTDOWN_COMPLETED; return S_OK; }
static IMFShutdownVtbl g_apvt = { S_QI, S_AddRef, S_Release, S_Shutdown, S_GetStatus };

/* ---- fabrica de clase ---- */
static HRESULT STDMETHODCALLTYPE CF_QI(IClassFactory *f, REFIID iid, void **pp)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IClassFactory)) { *pp = f; return S_OK; }
    *pp = 0; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE CF_AddRef(IClassFactory *f) { return 2; }
static ULONG STDMETHODCALLTYPE CF_Release(IClassFactory *f) { return 1; }
static HRESULT STDMETHODCALLTYPE CF_Create(IClassFactory *f, IUnknown *outer, REFIID iid, void **pp)
{
    Mft *m; HRESULT hr;
    *pp = 0; if (outer) return CLASS_E_NOAGGREGATION;
    m = (Mft *)VirtualAlloc(0, sizeof(Mft), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);   /* llega en ceros */
    if (!m) return E_OUTOFMEMORY;
    m->iface.lpVtbl = &g_vt; m->gen.lpVtbl = &g_genvt; m->apagar.lpVtbl = &g_apvt; m->ref = 1; InitializeCriticalSection(&m->cs);
    if (FAILED(MFCreateEventQueue(&m->cola))) m->cola = 0;
    if (SUCCEEDED(MFCreateAttributes(&m->attr, 4))) {
        IMFAttributes_SetUINT32(m->attr, &MF_TRANSFORM_ASYNC, TRUE);
        IMFAttributes_SetUINT32(m->attr, &MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE, TRUE);
        IMFAttributes_SetString(m->attr, &MFT_ENUM_HARDWARE_URL_Attribute, L"\\\\.\\WinsocVsp");
        IMFAttributes_SetString(m->attr, &MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, L"VEN_434F5357");   /* VendorId DXGI de maliwddm ("WSOC") */
    }
    vsp_h264_dec_init(&m->dec); m->prof = 2;
    Log("MFT creado (CreateInstance)");
    InterlockedIncrement(&g_obj);
    hr = QI(&m->iface, iid, pp); Release(&m->iface);
    return hr;
}
static HRESULT STDMETHODCALLTYPE CF_Lock(IClassFactory *f, BOOL l) { if (l) InterlockedIncrement(&g_lock); else InterlockedDecrement(&g_lock); return S_OK; }
static IClassFactoryVtbl g_cfvt = { CF_QI, CF_AddRef, CF_Release, CF_Create, CF_Lock };
static IClassFactory g_cf = { &g_cfvt };

__declspec(dllexport) HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID c, REFIID i, void **pp)
{
    if (!IsEqualCLSID(c, &CLSID_WinsocVspMft)) { *pp = 0; return CLASS_E_CLASSNOTAVAILABLE; }
    return CF_QI(&g_cf, i, pp);
}
__declspec(dllexport) HRESULT STDAPICALLTYPE DllCanUnloadNow(void) { return (g_obj == 0 && g_lock == 0) ? S_OK : S_FALSE; }

/* ---- registro ---- */
static LONG PonerClave(HKEY raiz, const WCHAR *ruta, const WCHAR *nombre, const WCHAR *valor)
{
    HKEY k; LONG r = RegCreateKeyExW(raiz, ruta, 0, 0, 0, KEY_WRITE, 0, &k, 0); DWORD n = 0;
    if (r) return r;
    while (valor[n]) n++;
    r = RegSetValueExW(k, nombre, 0, REG_SZ, (const BYTE *)valor, (n + 1) * 2); RegCloseKey(k); return r;
}
static void Unir(WCHAR *d, const WCHAR *a, const WCHAR *b) { while (*a) *d++ = *a++; while (*b) *d++ = *b++; *d = 0; }
__declspec(dllexport) HRESULT STDAPICALLTYPE DllRegisterServer(void)
{
    WCHAR ruta[300], dll[MAX_PATH]; MFT_REGISTER_TYPE_INFO in[2], out[1]; HRESULT hr;
    GetModuleFileNameW(g_mod, dll, MAX_PATH);
    Unir(ruta, L"CLSID\\", CLSID_TXT);
    if (PonerClave(HKEY_CLASSES_ROOT, ruta, 0, L"WINSOC VSP H.264 (Unisoc T618)")) return E_ACCESSDENIED;
    Unir(ruta + 0, L"CLSID\\", CLSID_TXT); { WCHAR *p = ruta; while (*p) p++; Unir(p, L"\\InprocServer32", L""); }
    if (PonerClave(HKEY_CLASSES_ROOT, ruta, 0, dll) || PonerClave(HKEY_CLASSES_ROOT, ruta, L"ThreadingModel", L"Both")) return E_ACCESSDENIED;
    in[0].guidMajorType = MFMediaType_Video; in[0].guidSubtype = MFVideoFormat_H264;
    in[1].guidMajorType = MFMediaType_Video; in[1].guidSubtype = MFVideoFormat_H264_ES;
    out[0].guidMajorType = MFMediaType_Video; out[0].guidSubtype = MFVideoFormat_NV12;
    {   /* con merito: MFTEnumEx (SORTANDFILTER) pone los que tienen merito antes que los demas. Si rechazamos un video,
         * Windows sigue con el siguiente (el de Microsoft). */
        IMFAttributes *at = 0;
        MFCreateAttributes(&at, 1);
        /* (probado 14-dic: con MFT_CODEC_MERIT_Attribute sin certificado, Windows lo saca de la lista. Sin merito.) */
        if (at) IMFAttributes_SetString(at, &MFT_ENUM_HARDWARE_URL_Attribute, L"\\\\.\\WinsocVsp");
        if (at) IMFAttributes_SetString(at, &MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, L"VEN_434F5357");
        hr = MFTRegister(CLSID_WinsocVspMft, MFT_CATEGORY_VIDEO_DECODER, (LPWSTR)L"WINSOC VSP H.264 (Unisoc T618)",
                         MFT_ENUM_FLAG_HARDWARE, 2, in, 1, out, at);   /* las banderas de registro son excluyentes */
        if (at) IMFAttributes_Release(at);
    }
    return hr;
}
__declspec(dllexport) HRESULT STDAPICALLTYPE DllUnregisterServer(void)
{
    WCHAR ruta[300];
    MFTUnregister(CLSID_WinsocVspMft);
    Unir(ruta, L"CLSID\\", CLSID_TXT); RegDeleteTreeW(HKEY_CLASSES_ROOT, ruta);
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD r, LPVOID x) { if (r == DLL_PROCESS_ATTACH) { g_mod = h; DisableThreadLibraryCalls(h); } return TRUE; }
BOOL WINAPI _DllMainCRTStartup(HINSTANCE h, DWORD r, LPVOID x) { return DllMain(h, r, x); }
