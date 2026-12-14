/*
 * vdec_vsp.c - Backend VSP (Unisoc T618, \\.\WinsocVsp) del decodificador de video del UMD. Proyecto WINSOC.
 *
 * Se incluye desde video/vdec.c (asi no hay que tocar el meson.build de los parches de Mesa). Cuando no hay
 * VDPU383 y existe \\.\WinsocVsp, D3D11 Video (DXVA) decodifica H.264 con el VSP:
 *   PicParams + slices de la app -> vsp/lib/vsp_h264_dxva.c (escrituras de registros) -> IOCTL_VSP_EJECUTAR.
 * Version 1: copia. El VSP escribe en superficies propias (NV12, paso = ancho en MBs * 16, UV justo despues
 * de Y) y vdec entrega el puntero (vdec_picture.data) para que el UMD lo copie a la textura.
 * Limites del VSP: solo H.264 8 bits 4:2:0 progresivo, ancho <= 1920. No toca reguladores ni frecuencias.
 *
 * Prueba sin hardware (CI): D3D10UMD_VSP_FAKE=1 -> memoria normal, sin ejecutar nada.
 * SPDX-License-Identifier: GPL-2.0-only
 */

/* la libreria del VSP, en esta misma unidad de compilacion */
#include "../vsp/lib/vsp_h264_tablas.c"
#include "../vsp/lib/vsp_h264_parse.c"
#include "../vsp/lib/vsp_h264.c"
#include "../vsp/lib/vsp_h264_dxva.c"


#define VSPB_STREAM   (4u << 20)            /* buffer de bitstream: un slice cada vez */
#define VSPB_GRUPO    4u                    /* superficies por mapeo (el driver admite 16 mapeos) */
#define VSPB_GRUPOS   (VSP_DXVA_MAX_SURF / VSPB_GRUPO)

#ifdef _WIN32
/* CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900 + n, METHOD_BUFFERED, FILE_ANY_ACCESS), sin depender de winioctl.h */
#define VSPB_CTL(n) ((DWORD)((0x22u << 16) | ((0x900u + (n)) << 2)))
#endif

typedef struct { unsigned long long va; unsigned long largo, iova; } vspb_mapeo;   /* = VSP_MAPEO */
typedef struct { unsigned long iova, largo, op; } vspb_cache;                       /* = VSP_CACHE_OP */
typedef struct { unsigned long n, banderas; unsigned short off[VSP_MAX_ESCRITURAS]; unsigned long val[VSP_MAX_ESCRITURAS]; } vspb_trabajo;

typedef struct vspb_region { uint8_t *cpu; uint32_t iova, tam; } vspb_region;

typedef struct vsp_be {
#ifdef _WIN32
    HANDLE dev;
#endif
    VspDxva x;
    VspEscrituras esc;
    vspb_trabajo trab;
    vspb_region strm, grupo[VSPB_GRUPOS];
    uint32_t w_mbs, h_mbs, tam_y, tam_nv12, tam_mv, tam_slot;
    VspSlotDir surf[VSP_DXVA_MAX_SURF];
    uint8_t *cpu[VSP_DXVA_MAX_SURF];
    uint32_t fake_iova;
} vsp_be;

static int g_vsp_fake = -1;

static int vspb_es_fake(void)
{
    if (g_vsp_fake < 0) {
        const char *f = getenv("D3D10UMD_VSP_FAKE");
        g_vsp_fake = f && f[0] == '1';
    }
    return g_vsp_fake;
}

/* Existe el VSP? (sin dejarlo abierto: el driver lo enciende al abrir y lo apaga al cerrar) */
static int vspb_existe(void)
{
    if (vspb_es_fake())
        return 1;
#ifdef _WIN32
    {
        HANDLE h = CreateFileW(L"\\\\.\\WinsocVsp", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE)
            return 0;
        CloseHandle(h);
        return 1;
    }
#else
    return 0;
#endif
}

static void vspb_cache_op(vsp_be *b, uint32_t iova, uint32_t largo, uint32_t op)
{
#ifdef _WIN32
    if (!vspb_es_fake()) {
        vspb_cache c;
        DWORD r;
        c.iova = iova; c.largo = largo; c.op = op;          /* 1: limpiar (CPU -> VSP), 2: invalidar (VSP -> CPU) */
        DeviceIoControl(b->dev, VSPB_CTL(5), &c, sizeof(c), NULL, 0, &r, NULL);
    }
#endif
    (void)b; (void)iova; (void)largo; (void)op;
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
        DWORD got = 0;
        r->cpu = (uint8_t *)VirtualAlloc(NULL, tam, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);  /* con cache */
        if (!r->cpu)
            return -1;
        m.va = (unsigned long long)(uintptr_t)r->cpu; m.largo = tam; m.iova = 0;
        if (!DeviceIoControl(b->dev, VSPB_CTL(1), &m, sizeof(m), &m, sizeof(m), &got, NULL) || !m.iova) {
            VirtualFree(r->cpu, 0, MEM_RELEASE);
            r->cpu = NULL;
            return -1;
        }
        r->iova = (uint32_t)m.iova;
        r->tam = tam;
        return 0;
    }
#else
    return -1;
#endif
}

/* El driver no desmapea por partes: todo se libera al cerrar \\.\WinsocVsp. Por eso se cierra primero. */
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
#ifdef _WIN32
    if (b->dev && b->dev != INVALID_HANDLE_VALUE)
        CloseHandle(b->dev);                             /* desmapea todo y apaga el VSP */
    b->dev = NULL;
#endif
    for (i = 0; i < VSPB_GRUPOS; i++)
        vspb_soltar(&b->grupo[i]);
    vspb_soltar(&b->strm);
    b->fake_iova = 0;
}

static void vspb_destruir(vsp_be *b)
{
    if (!b)
        return;
    vspb_cerrar(b);
    free(b);
}

static int vspb_abrir(vsp_be *b, char *err, size_t errlen)
{
#ifdef _WIN32
    if (!vspb_es_fake()) {
        /* exclusivo: el driver tiene un solo juego de mapeos */
        b->dev = CreateFileW(L"\\\\.\\WinsocVsp", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (b->dev == INVALID_HANDLE_VALUE) {
            set_err(err, errlen, "\\\\.\\WinsocVsp did not open (%u; another decoder has it?)", (unsigned)GetLastError(), 0);
            b->dev = NULL;
            return -1;
        }
    }
#endif
    if (vspb_mapear(b, VSPB_STREAM, &b->strm)) {
        set_err(err, errlen, "VSP bitstream buffer not mapped", 0, 0);
        vspb_cerrar(b);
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
    b = (vsp_be *)calloc(1, sizeof(*b));
    if (!b)
        return NULL;
    vsp_dxva_init(&b->x);
    if (vspb_abrir(b, err, errlen)) {
        free(b);
        return NULL;
    }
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
    uint32_t k;
    if (vspb_es_fake())
        return 0;
#ifdef _WIN32
    {
        DWORD got = 0;
        uint32_t raw;
        b->trab.n = b->esc.n;
        b->trab.banderas = 0;
        for (k = 0; k < b->esc.n; k++) {
            b->trab.off[k] = b->esc.off[k];
            b->trab.val[k] = b->esc.val[k];
        }
        if (!DeviceIoControl(b->dev, VSPB_CTL(3), &b->trab, sizeof(b->trab), &b->trab, sizeof(b->trab), &got, NULL)) {
            set_err(err, errlen, "IOCTL_VSP_EJECUTAR failed (%u)", (unsigned)GetLastError(), 0);
            return -1;
        }
        raw = *(uint32_t *)&b->trab;                     /* INT_RAW del VSP */
        if ((raw & 0x80000034u) != 4u) {
            set_err(err, errlen, "VSP INT_RAW 0x%08x", raw, 0);
            return -1;
        }
        return 0;
    }
#else
    (void)b; (void)k; (void)err; (void)errlen;
    return -1;
#endif
}

/* Un cuadro H.264 completo (todos sus slices en bitstream, con start codes). */
static int vspb_h264(vsp_be *b, const V383_DXVA_PicParams_H264 *pp, const V383_DXVA_Qmatrix_H264 *qm,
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
