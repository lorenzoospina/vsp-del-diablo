/*
 * vdec_vsp.c - Backend VSP (Unisoc T618, \\.\WinsocVsp) del decodificador de video del UMD. Proyecto WINSOC.
 *
 * Se incluye desde video/vdec.c (asi no hay que tocar el meson.build de los parches de Mesa). Cuando no hay
 * VDPU383 y existe \\.\WinsocVsp, D3D11 Video (DXVA) decodifica H.264 con el VSP:
 *   PicParams + slices de la app -> vsp/lib/vsp_h264_dxva.c (escrituras de registros) -> IOCTL_VSP_EJECUTAR.
 * Version 1: copia. El VSP escribe en superficies propias (NV12, paso = ancho en MBs * 16, UV justo despues
 * de Y) y vdec entrega el puntero (vdec_picture.data) para que el UMD lo copie a la textura.
 * VP9 perfil 0 (15-dic): vsp/lib/vsp_vp9.c lee la cabecera comprimida y adapta las probabilidades en la CPU con
 * los contadores del VSP; el trabajo de cada cuadro (~1800 escrituras) va en dos llamadas (VSP_B_ACUMULAR).
 * Limites del VSP: H.264 8 bits 4:2:0 progresivo y VP9 perfil 0, ancho <= 1920. No toca reguladores ni frecuencias.
 *
 * Prueba sin hardware (CI): D3D10UMD_VSP_FAKE=1 -> memoria normal, sin ejecutar nada.
 * SPDX-License-Identifier: GPL-2.0-only
 */

/* la libreria del VSP, en esta misma unidad de compilacion */
#include "../vsp/lib/vsp_h264_tablas.c"
#include "../vsp/lib/vsp_h264_parse.c"
#include "../vsp/lib/vsp_h264.c"
#include "../vsp/lib/vsp_h264_dxva.c"
#include "../vsp/lib/vsp_vp9_tablas.c"
#include "../vsp/lib/vsp_vp9.c"


#include "vsp_kmd.h"

#define VSPB_STREAM   (4u << 20)            /* buffer de bitstream: un slice cada vez */
#define VSPB_GRUPO    4u                    /* superficies por mapeo (el driver admite 16 mapeos) */
#define VSPB_GRUPOS   (VSP_DXVA_MAX_SURF / VSPB_GRUPO)

/* las estructuras de winsocvsp.h, con tipos de tamano fijo (ULONG = 4 bytes en Windows) */
typedef struct { uint64_t va; uint32_t largo, iova; } vspb_mapeo;
typedef struct { uint32_t iova, largo, op; } vspb_cache;
typedef struct { uint32_t n, banderas; uint16_t off[VSP_MAX_ESCRITURAS]; uint32_t val[VSP_MAX_ESCRITURAS]; } vspb_trabajo;

typedef char vspb_chk_trabajo[sizeof(vspb_trabajo) == VSP_KMD_TRABAJO_SIZE ? 1 : -1];
typedef char vspb_chk_mapeo[sizeof(vspb_mapeo) == VSP_KMD_MAPEO_SIZE ? 1 : -1];

typedef struct vspb_region { uint8_t *cpu; uint32_t iova, tam; } vspb_region;

typedef struct vsp_be {
#ifdef _WIN32
    HANDLE dev;                             /* camino directo */
#endif
    int abierto;
    VspDxva x;
    VspEscrituras esc;
    vspb_trabajo trab;
    VSP_KMD_CALL call;                      /* camino por maliwddm */
    vspb_region strm, grupo[VSPB_GRUPOS], vp9buf;     /* vp9buf: vectores, mapa de segmentos y franja entre tiles */
    VspVp9Escr esc9;
    uint32_t w_mbs, h_mbs, tam_y, tam_nv12, tam_mv, tam_slot;
    VspSlotDir surf[VSP_DXVA_MAX_SURF];
    uint8_t *cpu[VSP_DXVA_MAX_SURF];
    uint32_t fake_iova;
} vsp_be;

static int g_vsp_fake = -1;
static int g_vsp_via;                       /* 0 nada, 1 maliwddm (MW_ESCAPE_VSP_CALL), 2 \\.\WinsocVsp directo */
/* Un motor por proceso (WinsocVsp es exclusivo), compartido por los decodificadores: Chrome/Edge crea el
 * decodificador de verdad (1920x1088) ANTES de destruir el de prueba (1920x1080). La sesion se abre con el
 * primero y se cierra con el ultimo; la memoria se mapea con el primer cuadro. El puente DXVA no guarda nada
 * entre cuadros, asi que compartirlo no mezcla videos; el candado hace que el VSP haga un trabajo a la vez. */
static vsp_be *g_motor;
static int g_motor_refs;
#ifdef _WIN32
static SRWLOCK g_motor_lock = SRWLOCK_INIT;
#define VSPB_LOCK()   AcquireSRWLockExclusive(&g_motor_lock)
#define VSPB_UNLOCK() ReleaseSRWLockExclusive(&g_motor_lock)
#else
#define VSPB_LOCK()   ((void)0)
#define VSPB_UNLOCK() ((void)0)
#endif

static int vspb_es_fake(void)
{
    if (g_vsp_fake < 0) {
        const char *f = getenv("D3D10UMD_VSP_FAKE");
        g_vsp_fake = f && f[0] == '1';
    }
    return g_vsp_fake;
}

#ifdef _WIN32
typedef LONG (APIENTRY *vspb_kmt_fn)(void *);
static struct {
    vspb_kmt_fn enum2, create_device, escape, close_adapter;
    D3DKMT_HANDLE adapter, device;
} g_vk;

static vspb_kmt_fn vspb_kmt(const char *name)
{
    HMODULE g = GetModuleHandleA("gdi32.dll");
    if (!g)
        g = LoadLibraryA("gdi32.dll");
    return g ? (vspb_kmt_fn)(void *)GetProcAddress(g, name) : NULL;
}

static long vspb_escape(D3DKMT_HANDLE adapter, D3DKMT_HANDLE device, VSP_KMD_CALL *c)
{
    D3DKMT_ESCAPE e;
    memset(&e, 0, sizeof(e));
    e.hAdapter = adapter;
    e.hDevice = device;
    e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    e.pPrivateDriverData = c;
    e.PrivateDriverDataSize = (UINT)sizeof(*c);
    return (long)g_vk.escape(&e);
}

/* maliwddm ofrece el VSP? (sonda en cada adaptador; el que responde queda abierto con un dispositivo propio) */
static int vspb_kmd_abrir(void)
{
    D3DKMT_ADAPTERINFO info[16];
    D3DKMT_ENUMADAPTERS2 en;
    D3DKMT_CREATEDEVICE cd;
    VSP_KMD_CALL *c;
    ULONG i;
    int ok = 0;

    g_vk.enum2 = vspb_kmt("D3DKMTEnumAdapters2");
    g_vk.create_device = vspb_kmt("D3DKMTCreateDevice");
    g_vk.escape = vspb_kmt("D3DKMTEscape");
    g_vk.close_adapter = vspb_kmt("D3DKMTCloseAdapter");
    if (!g_vk.enum2 || !g_vk.create_device || !g_vk.escape)
        return 0;
    memset(&en, 0, sizeof(en));
    en.NumAdapters = 16;
    en.pAdapters = info;
    if (g_vk.enum2(&en) < 0)
        return 0;
    c = (VSP_KMD_CALL *)calloc(1, sizeof(*c));
    for (i = 0; i < en.NumAdapters; i++) {
        if (!ok && c) {
            memset(c, 0, sizeof(*c));
            c->Code = MW_ESCAPE_VSP_CALL;
            c->Version = VSP_KMD_VERSION;
            c->Ioctl = VSP_KMD_PROBE;
            if (vspb_escape(info[i].hAdapter, 0, c) >= 0 && c->Magic == VSP_KMD_MAGIC &&
                c->Returned >= sizeof(VSP_KMD_INFO) && ((const VSP_KMD_INFO *)(const void *)c->Data)->On) {
                memset(&cd, 0, sizeof(cd));
                cd.hAdapter = info[i].hAdapter;
                if (g_vk.create_device(&cd) >= 0 && cd.hDevice) {
                    g_vk.adapter = info[i].hAdapter;
                    g_vk.device = cd.hDevice;
                    ok = 1;
                    continue;               /* este adaptador queda abierto */
                }
            }
        }
        if (g_vk.close_adapter) {
            D3DKMT_CLOSEADAPTER ca;
            ca.hAdapter = info[i].hAdapter;
            (void)g_vk.close_adapter(&ca);
        }
    }
    free(c);
    return ok;
}
#endif

/* Hay VSP? Primero por maliwddm (sirve tambien en el sandbox de Chrome/Edge); si no, \\.\WinsocVsp directo
 * (sin dejarlo abierto: el driver lo enciende al abrir y lo apaga al cerrar). */
static int vspb_existe(void)
{
    if (vspb_es_fake())
        return 1;
#ifdef _WIN32
    {
        const char *via = getenv("D3D10UMD_VSP_PATH");          /* "directo" o "kmd" para probar uno solo */
        if (!(via && !strcmp(via, "directo")) && vspb_kmd_abrir()) {
            g_vsp_via = 1;
            return 1;
        }
        if (!(via && !strcmp(via, "kmd"))) {
            HANDLE h = CreateFileW(L"\\\\.\\WinsocVsp", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
                g_vsp_via = 2;
                return 1;
            }
        }
        return 0;
    }
#else
    return 0;
#endif
}

/* Una llamada a WinsocVsp por el camino en uso: 0 bien, si no el error (Win32 o NTSTATUS). */
static unsigned vspb_llamar(vsp_be *b, uint32_t code, const void *in, uint32_t in_size, void *out, uint32_t out_size)
{
#ifdef _WIN32
    if (g_vsp_via == 1) {
        VSP_KMD_CALL *c = &b->call;
        c->Code = MW_ESCAPE_VSP_CALL;
        c->Version = VSP_KMD_VERSION;
        c->Ioctl = code;
        c->InSize = in_size;
        c->OutSize = out_size;
        c->Returned = 0;
        c->Status = -1;
        c->Magic = 0;
        if (in_size)
            memcpy(c->Data, in, in_size);
        if (vspb_escape(g_vk.adapter, g_vk.device, c) < 0 || c->Magic != VSP_KMD_MAGIC)
            return 0xE0000001u;
        if (c->Status < 0)
            return (unsigned)c->Status;
        if (out_size && c->Returned)
            memcpy(out, c->Data, c->Returned < out_size ? c->Returned : out_size);
        return 0;
    }
    {
        DWORD got = 0;
        if (!DeviceIoControl(b->dev, code, (void *)in, in_size, out, out_size, &got, NULL))
            return (unsigned)GetLastError();
        return 0;
    }
#else
    (void)b; (void)code; (void)in; (void)in_size; (void)out; (void)out_size;
    return 1;
#endif
}

static void vspb_cache_op(vsp_be *b, uint32_t iova, uint32_t largo, uint32_t op)
{
    vspb_cache c;
    if (vspb_es_fake())
        return;
    c.iova = iova; c.largo = largo; c.op = op;          /* 1: limpiar (CPU -> VSP), 2: invalidar (VSP -> CPU) */
    (void)vspb_llamar(b, VSP_KMD_CACHE, &c, sizeof(c), NULL, 0);
}

static int vspb_mapear(vsp_be *b, uint32_t tam, vspb_region *r)
{
    tam = (tam + 0xFFFFu) & ~0xFFFFu;
    memset(r, 0, sizeof(*r));
    if (vspb_es_fake()) {
        r->cpu = (uint8_t *)calloc(1, tam);
        if (!r->cpu)
            return -1;
        r->iova = b->fake_iova ? b->fake_iova : 0x10000000u;
        b->fake_iova = r->iova + tam + 0x10000u;
        r->tam = tam;
        return 0;
    }
#ifdef _WIN32
    {
        vspb_mapeo m;
        r->cpu = (uint8_t *)VirtualAlloc(NULL, tam, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);  /* con cache */
        if (!r->cpu)
            return -1;
        m.va = (uint64_t)(uintptr_t)r->cpu; m.largo = tam; m.iova = 0;
        if (vspb_llamar(b, VSP_KMD_MAPEAR, &m, sizeof(m), &m, sizeof(m)) || !m.iova) {
            VirtualFree(r->cpu, 0, MEM_RELEASE);
            r->cpu = NULL;
            return -1;
        }
        r->iova = m.iova;
        r->tam = tam;
        return 0;
    }
#else
    return -1;
#endif
}

/* El driver no desmapea por partes: todo se libera al cerrar la sesion. Por eso se cierra primero. */
static void vspb_soltar(vspb_region *r)
{
    if (!r->cpu)
        return;
    if (vspb_es_fake())
        free(r->cpu);
#ifdef _WIN32
    else
        VirtualFree(r->cpu, 0, MEM_RELEASE);
#endif
    memset(r, 0, sizeof(*r));
}

static void vspb_cerrar(vsp_be *b)
{
    unsigned i;
    if (b->abierto && !vspb_es_fake()) {
#ifdef _WIN32
        if (g_vsp_via == 1)
            (void)vspb_llamar(b, VSP_KMD_CLOSE, NULL, 0, NULL, 0);     /* desmapea todo y apaga el VSP */
        else if (b->dev && b->dev != INVALID_HANDLE_VALUE)
            CloseHandle(b->dev);
        b->dev = NULL;
#endif
    }
    b->abierto = 0;
    for (i = 0; i < VSPB_GRUPOS; i++)
        vspb_soltar(&b->grupo[i]);
    vspb_soltar(&b->strm);
    vspb_soltar(&b->vp9buf);
    b->fake_iova = 0;
}

static void vspb_destruir(vsp_be *b)
{
    if (!b)
        return;
    VSPB_LOCK();
    if (b == g_motor && --g_motor_refs <= 0) {
        vspb_cerrar(b);                     /* el ultimo decodificador: suelta el VSP */
        free(b);
        g_motor = NULL;
        g_motor_refs = 0;
    }
    VSPB_UNLOCK();
}

static int vspb_abrir(vsp_be *b, char *err, size_t errlen)
{
#ifdef _WIN32
    if (!vspb_es_fake() && g_vsp_via == 2) {
        /* exclusivo: el driver tiene un solo juego de mapeos */
        b->dev = CreateFileW(L"\\\\.\\WinsocVsp", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (b->dev == INVALID_HANDLE_VALUE) {
            set_err(err, errlen, "\\\\.\\WinsocVsp did not open (%u; another process has it?)", (unsigned)GetLastError(), 0);
            b->dev = NULL;
            return -1;
        }
    }
#else
    (void)err; (void)errlen;
#endif
    b->abierto = 1;                         /* por maliwddm, la sesion se abre con la primera llamada */
    return 0;
}

/* el buffer del bitstream, con el primer cuadro (el decodificador de prueba de Chrome no gasta nada) */
static int vspb_stream(vsp_be *b, char *err, size_t errlen)
{
    if (b->strm.cpu)
        return 0;
    if (vspb_mapear(b, VSPB_STREAM, &b->strm)) {
        set_err(err, errlen, "VSP bitstream buffer not mapped (busy: another process has the VSP?)", 0, 0);
        return -1;
    }
    return 0;
}

static vsp_be *vspb_crear(unsigned w, unsigned h, char *err, size_t errlen)
{
    vsp_be *b;
    if (w > VSP_DXVA_MAX_ANCHO || h > 1088 + 16) {
        set_err(err, errlen, "the VSP decodes up to 1920 wide (asked %ux%u)", w, h);
        return NULL;
    }
    VSPB_LOCK();
    if (!g_motor) {
        b = (vsp_be *)calloc(1, sizeof(*b));
        if (b) {
            vsp_dxva_init(&b->x);
            if (vspb_abrir(b, err, errlen)) {
                free(b);
                b = NULL;
            }
        }
        g_motor = b;
        g_motor_refs = 0;
    }
    b = g_motor;
    if (b)
        g_motor_refs++;
    VSPB_UNLOCK();
    return b;
}

/* geometria (la del primer cuadro; si cambia, se rehacen las superficies) */
static int vspb_geometria(vsp_be *b, uint32_t w_mbs, uint32_t h_mbs, char *err, size_t errlen)
{
    if (b->w_mbs == w_mbs && b->h_mbs == h_mbs)
        return 0;
    if (b->w_mbs) {                                      /* cambio de tamano: reabrir (unico modo de desmapear) */
        vspb_cerrar(b);
        if (vspb_abrir(b, err, errlen))
            return -1;
    }
    memset(b->surf, 0, sizeof(b->surf));
    memset(b->cpu, 0, sizeof(b->cpu));
    b->w_mbs = w_mbs; b->h_mbs = h_mbs;
    b->tam_y = w_mbs * h_mbs * 256u;
    b->tam_nv12 = align_up(b->tam_y * 3u / 2u, 4096);
    b->tam_mv = align_up(w_mbs * h_mbs * 80u, 4096);
    b->tam_slot = b->tam_nv12 + 3u * b->tam_mv;
    vsp_dxva_init(&b->x);
    return 0;
}

/* superficie de un indice DXVA: se mapea por grupos al usarla la primera vez */
static int vspb_superficie(vsp_be *b, unsigned idx, char *err, size_t errlen)
{
    unsigned g = idx / VSPB_GRUPO, k, z;
    if (idx >= VSP_DXVA_MAX_SURF) {
        set_err(err, errlen, "surface index %u (the VSP backend takes 0..%u)", idx, VSP_DXVA_MAX_SURF - 1);
        return -1;
    }
    if (b->grupo[g].cpu)
        return 0;
    if (vspb_mapear(b, VSPB_GRUPO * b->tam_slot, &b->grupo[g])) {
        set_err(err, errlen, "VSP surfaces not mapped (group %u)", g, 0);
        return -1;
    }
    memset(b->grupo[g].cpu, 0, b->grupo[g].tam);         /* una referencia nunca decodificada: negro */
    vspb_cache_op(b, b->grupo[g].iova, b->grupo[g].tam, 1);
    for (k = 0; k < VSPB_GRUPO; k++) {
        unsigned i = g * VSPB_GRUPO + k;
        uint32_t base = b->grupo[g].iova + k * b->tam_slot;
        b->cpu[i] = b->grupo[g].cpu + k * b->tam_slot;
        b->surf[i].y = base;
        b->surf[i].uv = base + b->tam_y;
        for (z = 0; z < 3; z++)
            b->surf[i].mv[z] = base + b->tam_nv12 + z * b->tam_mv;
    }
    return 0;
}

static int vspb_ejecutar(vsp_be *b, char *err, size_t errlen)
{
    uint32_t k, raw;
    unsigned r;
    if (vspb_es_fake())
        return 0;
    b->trab.n = b->esc.n;
    b->trab.banderas = 0;
    for (k = 0; k < b->esc.n; k++) {
        b->trab.off[k] = b->esc.off[k];
        b->trab.val[k] = b->esc.val[k];
    }
    r = vspb_llamar(b, VSP_KMD_EJECUTAR, &b->trab, sizeof(b->trab), &b->trab, sizeof(b->trab));
    if (r) {
        set_err(err, errlen, "IOCTL_VSP_EJECUTAR failed (0x%x, path %u)", r, (unsigned)g_vsp_via);
        return -1;
    }
    raw = b->trab.n;                                     /* INT_RAW del VSP (primera palabra de la salida) */
    if ((raw & 0x80000034u) != 4u) {
        set_err(err, errlen, "VSP INT_RAW 0x%08x", raw, 0);
        return -1;
    }
    return 0;
}

/* Un cuadro H.264 completo (todos sus slices en bitstream, con start codes). */
static int vspb_h264_1(vsp_be *b, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
                       const uint8_t *bs, unsigned len, vdec_picture *out, char *err, size_t errlen);

static int vspb_h264(vsp_be *b, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
                     const uint8_t *bs, unsigned len, vdec_picture *out, char *err, size_t errlen)
{
    int r;
    VSPB_LOCK();
    r = vspb_h264_1(b, pp, qm, bs, len, out, err, errlen);
    VSPB_UNLOCK();
    return r;
}

static int vspb_h264_1(vsp_be *b, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
                       const uint8_t *bs, unsigned len, vdec_picture *out, char *err, size_t errlen)
{
    uint32_t pos = 0, ini, lg, ns = 0, cur, i;
    int r;

    if (vsp_dxva_h264_soporta(pp)) {
        set_err(err, errlen, "the VSP does not take this stream (%u wide, frame_mbs_only %u)",
                (pp->wFrameWidthInMbsMinus1 + 1u) * 16u, V383_PP_GET(pp, V383_PP_FRAME_MBS_ONLY, 1));
        return -1;
    }
    if (vspb_geometria(b, pp->wFrameWidthInMbsMinus1 + 1u, pp->wFrameHeightInMbsMinus1 + 1u, err, errlen))
        return -1;
    if (vspb_stream(b, err, errlen))
        return -1;
    cur = V383_PIC_INDEX(pp->CurrPic);
    if (vspb_superficie(b, cur, err, errlen))
        return -1;
    for (i = 0; i < 16; i++)
        if (!V383_PIC_UNUSED(pp->RefFrameList[i]) && vspb_superficie(b, V383_PIC_INDEX(pp->RefFrameList[i]), err, errlen))
            return -1;

    while (vsp_dxva_siguiente_nal(bs, len, &pos, &ini, &lg)) {
        uint8_t *s = b->strm.cpu;
        if (lg + 4 + 64 > b->strm.tam) {
            set_err(err, errlen, "slice of %u bytes (the VSP buffer takes %u)", lg, b->strm.tam - 68);
            return -1;
        }
        s[0] = 0; s[1] = 0; s[2] = 0; s[3] = 1;
        memcpy(s + 4, bs + ini, lg);
        memset(s + 4 + lg, 0, 64);
        r = vsp_dxva_h264_slice(&b->x, pp, qm, b->surf, s + 4, lg, b->strm.iova, ns, &b->esc);
        if (r == 0)
            continue;                                    /* no es un slice (SEI, AUD...) */
        if (r < 0) {
            set_err(err, errlen, "slice %u refused by the VSP bridge (%d)", ns, (unsigned)r);
            return -1;
        }
        vspb_cache_op(b, b->strm.iova, 4 + lg + 64, 1);  /* que el VSP vea el slice */
        if (vspb_ejecutar(b, err, errlen))
            return -1;
        ns++;
    }
    if (!ns) {
        set_err(err, errlen, "no slice in the picture", 0, 0);
        return -1;
    }
    vspb_cache_op(b, b->surf[cur].y, b->tam_y * 3u / 2u, 2); /* lo que escribio el VSP, sin datos viejos de la cache */
    if (vspb_es_fake()) {                                /* el patron del decodificador falso (tests/vdec-host) */
        uint8_t *y = b->cpu[cur], *c = y + b->tam_y;
        memset(y, vdec_fake_luma(pp->StatusReportFeedbackNumber), b->tam_y);
        for (i = 0; i + 1 < b->tam_y / 2; i += 2) {
            c[i] = vdec_fake_chroma(cur);
            c[i + 1] = vdec_fake_chroma_v(cur);
        }
    }
    out->in_target = 0;
    out->data = b->cpu[cur];
    out->stride = b->w_mbs * 16u;
    out->luma_rows = b->h_mbs * 16u;
    out->width = b->w_mbs * 16u;
    out->height = b->h_mbs * 16u;
    return 0;
}

/* ---- VP9 perfil 0 ---- */
#define VSPB_VP9_PPA    (4u << 20)          /* vectores del cuadro (lo escribe el cuadro y lo lee el siguiente) */
#define VSPB_VP9_SEG    (512u << 10)        /* mapa de segmentos */

/* El trabajo de un tile: en trozos de VSP_KMD_ESCR; todos menos el ultimo se acumulan en el driver. */
static int vspb_ejecutar9(vsp_be *b, const VspVp9Escr *e, char *err, size_t errlen)
{
    uint32_t hecho = 0, k, raw;
    unsigned r;
    if (vspb_es_fake())
        return 0;
    while (hecho < e->n) {
        uint32_t n = e->n - hecho > VSP_KMD_ESCR ? VSP_KMD_ESCR : e->n - hecho;
        b->trab.n = n;
        b->trab.banderas = hecho + n < e->n ? 0x100u : 0;     /* VSP_B_ACUMULAR (winsocvsp.h) */
        for (k = 0; k < n; k++) {
            b->trab.off[k] = e->off[hecho + k];
            b->trab.val[k] = e->val[hecho + k];
        }
        r = vspb_llamar(b, VSP_KMD_EJECUTAR, &b->trab, sizeof(b->trab), &b->trab, sizeof(b->trab));
        if (r) {
            set_err(err, errlen, "IOCTL_VSP_EJECUTAR failed (0x%x; WinsocVsp v6 or later?)", r, 0);
            return -1;
        }
        hecho += n;
    }
    raw = b->trab.n;
    if ((raw & 0x80002034u) != 4u) {                     /* 0x2000: el IOMMU bloqueo un acceso fuera de la ventana */
        set_err(err, errlen, "VSP INT_RAW 0x%08x (VP9)", raw, 0);
        return -1;
    }
    return 0;
}

/* los contadores de simbolos del cuadro (dos trozos, VSP_B_CONTADORES) */
static int vspb_contadores9(vsp_be *b, uint32_t *cont)
{
    uint32_t k, i;
    for (k = 0; k < 2; k++) {
        b->trab.n = 0;
        b->trab.banderas = 0x200u | k << 10;
        if (vspb_llamar(b, VSP_KMD_EJECUTAR, &b->trab, sizeof(b->trab), &b->trab, sizeof(b->trab)))
            return -1;
        for (i = 0; i < 1651u && k * 1651u + i < VSP_VP9_NCONT; i++)
            cont[k * 1651u + i] = ((const uint32_t *)&b->trab)[i];
    }
    return 0;
}

static void vspb_cab9(const V383_DXVA_PicParams_VP9 *pp, VspVp9Cab *c)
{
    unsigned i, j;
    memset(c, 0, sizeof(*c));
    c->ancho = pp->width; c->alto = pp->height;
    c->clave = V383_VP9_FRAME_TYPE(pp) == 0;
    c->mostrar = (uint8_t)V383_VP9_SHOW_FRAME(pp);
    c->err_res = (uint8_t)V383_VP9_ERROR_RESILIENT(pp);
    c->intra_only = (uint8_t)V383_VP9_INTRA_ONLY(pp);
    c->refrescar_ctx = (uint8_t)V383_VP9_REFRESH_CTX(pp);
    c->paralelo = (uint8_t)V383_VP9_PARALLEL_MODE(pp);
    c->idx_ctx = (uint8_t)V383_VP9_FRAME_CTX_IDX(pp);
    c->reset_ctx = (uint8_t)V383_VP9_RESET_CTX(pp);
    c->alta_prec = (uint8_t)V383_VP9_ALLOW_HP_MV(pp);
    c->filtro_interp = pp->interp_filter;
    c->nivel_lf = (uint8_t)pp->filter_level;
    c->nitidez = (uint8_t)pp->sharpness_level;
    c->lf_deltas = (uint8_t)V383_VP9_LF_DELTA_ENABLED(pp);
    for (i = 0; i < 4; i++) { c->ref_deltas[i] = pp->ref_deltas[i]; c->signo_ref[i] = pp->ref_frame_sign_bias[i]; }
    for (i = 0; i < 2; i++) c->mode_deltas[i] = pp->mode_deltas[i];
    c->q_base = pp->base_qindex;
    c->dq_y_dc = pp->y_dc_delta_q; c->dq_uv_dc = pp->uv_dc_delta_q; c->dq_uv_ac = pp->uv_ac_delta_q;
    c->seg_on = (uint8_t)V383_VP9_SEG_ENABLED(pp);
    c->seg_mapa = (uint8_t)V383_VP9_SEG_UPDATE_MAP(pp);
    c->seg_temporal = (uint8_t)V383_VP9_SEG_TEMPORAL(pp);
    c->seg_abs = (uint8_t)V383_VP9_SEG_ABS_DELTA(pp);
    memcpy(c->seg_arbol, pp->stVP9Segments.tree_probs, 7);
    memcpy(c->seg_pred, pp->stVP9Segments.pred_probs, 3);
    for (i = 0; i < 8; i++) {
        c->seg_mascara[i] = pp->stVP9Segments.feature_mask[i];
        for (j = 0; j < 4; j++) c->seg_datos[i][j] = pp->stVP9Segments.feature_data[i][j];
    }
    c->log2_tiles = pp->log2_tile_cols; c->log2_filas = pp->log2_tile_rows;
    c->bytes_cab = pp->uncompressed_header_size_byte_aligned;
    c->tam_part1 = pp->first_partition_size;
}

static int vspb_vp9_1(vsp_be *b, VspVp9Estado *st, const V383_DXVA_PicParams_VP9 *pp, const uint8_t *frame,
                      unsigned len, vdec_picture *out, char *err, size_t errlen)
{
    static uint32_t cont[VSP_VP9_NCONT];
    VspVp9Cab c;
    VspVp9Tile tl[VSP_VP9_MAX_TILES];
    VspVp9Dir dd;
    uint32_t nt, i, cur, w64, h64;
    int r;

    vspb_cab9(pp, &c);
    if (!c.ancho || !c.alto || c.ancho > VSP_DXVA_MAX_ANCHO || c.alto > 1088) {
        set_err(err, errlen, "VP9 %ux%u (the VSP takes up to 1920x1088)", c.ancho, c.alto);
        return -1;
    }
    w64 = (c.ancho + 63u) & ~63u; h64 = (c.alto + 63u) & ~63u;
    if (vspb_geometria(b, w64 / 16u, h64 / 16u, err, errlen) || vspb_stream(b, err, errlen))
        return -1;
    if (!b->vp9buf.cpu) {
        if (vspb_mapear(b, VSPB_VP9_PPA + VSPB_VP9_SEG + h64 * 48u + 4096u, &b->vp9buf)) {
            set_err(err, errlen, "VP9 buffers not mapped", 0, 0);
            return -1;
        }
        memset(b->vp9buf.cpu, 0, b->vp9buf.tam);
        vspb_cache_op(b, b->vp9buf.iova, b->vp9buf.tam, 1);
    }
    if (len + 0x400u + 64u > b->strm.tam) {
        set_err(err, errlen, "VP9 frame of %u bytes (the VSP buffer takes %u)", len, b->strm.tam - 0x440u);
        return -1;
    }
    cur = V383_PIC_INDEX(pp->CurrPic);
    if (vspb_superficie(b, cur, err, errlen))
        return -1;
    for (i = 0; i < 3; i++)
        if (!V383_VP9_NO_SURFACE(pp->frame_refs[i]) && vspb_superficie(b, V383_PIC_INDEX(pp->frame_refs[i]), err, errlen))
            return -1;
    r = vsp_vp9_empezar(st, &c, frame, len);
    if (!r)
        r = vsp_vp9_tiles(&c, frame, len, tl, &nt);
    if (r) {
        set_err(err, errlen, r == VSP_VP9_E_NO ? "VP9 frame the VSP does not take (lossless or tile rows)" :
                "VP9 header could not be read", 0, 0);
        vsp_vp9_terminar(st, &c, NULL);
        return -1;
    }
    memcpy(b->strm.cpu, frame, len);
    memset(b->strm.cpu + len, 0, 0x400u + 64u);          /* el VSP lee hasta 0x400 bytes de mas */
    vspb_cache_op(b, b->strm.iova, len + 0x440u, 1);
    dd.flujo = b->strm.iova; dd.y = b->surf[cur].y; dd.uv = b->surf[cur].uv;
    for (i = 0; i < 3; i++) {
        unsigned ri = V383_VP9_NO_SURFACE(pp->frame_refs[i]) ? cur : V383_PIC_INDEX(pp->frame_refs[i]);
        dd.ref_y[i] = b->surf[ri].y; dd.ref_uv[i] = b->surf[ri].uv;
    }
    dd.ppa = b->vp9buf.iova; dd.seg = b->vp9buf.iova + VSPB_VP9_PPA; dd.borde = dd.seg + VSPB_VP9_SEG;
    for (i = 0; i < nt; i++) {
        if (vsp_vp9_trabajo(st, &c, tl, i, &dd, &b->esc9)) {
            set_err(err, errlen, "VP9 tile %u: too many register writes", i, 0);
            vsp_vp9_terminar(st, &c, NULL);
            return -1;
        }
        if (vspb_ejecutar9(b, &b->esc9, err, errlen)) {
            vsp_vp9_terminar(st, &c, NULL);
            return -1;
        }
    }
    if (!c.err_res && !c.paralelo && !vspb_es_fake()) {
        if (vspb_contadores9(b, cont)) {
            set_err(err, errlen, "VP9 counters could not be read", 0, 0);
            vsp_vp9_terminar(st, &c, NULL);
            return -1;
        }
        vsp_vp9_terminar(st, &c, cont);
    } else
        vsp_vp9_terminar(st, &c, NULL);
    vspb_cache_op(b, b->surf[cur].y, b->tam_y * 3u / 2u, 2);
    if (vspb_es_fake()) {                                /* el patron del decodificador falso (tests/vdec-host) */
        uint8_t *y = b->cpu[cur], *cc = y + b->tam_y;
        memset(y, vdec_fake_luma(pp->StatusReportFeedbackNumber), b->tam_y);
        for (i = 0; i + 1 < b->tam_y / 2; i += 2) {
            cc[i] = vdec_fake_chroma(cur);
            cc[i + 1] = vdec_fake_chroma_v(cur);
        }
    }
    out->in_target = 0;
    out->data = b->cpu[cur];
    out->stride = b->w_mbs * 16u;
    out->luma_rows = b->h_mbs * 16u;
    out->width = c.ancho;
    out->height = c.alto;
    return 0;
}

static int vspb_vp9(vsp_be *b, VspVp9Estado *st, const V383_DXVA_PicParams_VP9 *pp, const uint8_t *frame,
                    unsigned len, vdec_picture *out, char *err, size_t errlen)
{
    int r;
    VSPB_LOCK();
    r = vspb_vp9_1(b, st, pp, frame, len, out, err, errlen);
    VSPB_UNLOCK();
    return r;
}
