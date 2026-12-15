/*
 * WinsocVspT - driver de PRUEBA del VSP (Unisoc T618), proyecto WINSOC. Servicio de kernel simple (sc create), sin ACPI.
 * Diferencias con winsocvsp.c: direcciones fijas, sin interrupcion (espera leyendo INT_RAW), tabla del IOMMU no cacheada,
 * espera al lector de bits (BSM) antes de cada comando, e ignora escrituras de la lista al IOMMU (<0x100).
 * SEGURIDAD: no toca voltajes ni frecuencias. Enciende el VSP solo al abrir \\.\WinsocVsp y lo apaga al cerrar.
 */
#include <ntifs.h>
#include "winsocvsp.h"

#define PA_PMU   0x327E0000ULL
#define PA_AHB   0x20100000ULL
#define PA_VSP   0x20500000ULL
#define TAM_VSP  0x14000     /* registros mapeados (como la libreria: mmap 0x14000; contadores de VP9 en 0x10000) */
#define TAM_ESCR 0xC000      /* las escrituras de las listas: solo por debajo de esto */

#define PMU_PD_VSP 0x18
#define PMU_ESTADO 0xBC
#define AHB_EB     0x00
#define AHB_RST    0x04

#define VAU_EN 0x04
#define VAU_UPDATE 0x08
#define VAU_FIRST_PPN 0x10
#define VAU_DEF_PPN 0x14
#define VAU_FIRST_VPN 0x1C
#define VAU_VPN_RANGE 0x20
#define VAU_ARQOS 0x34
#define VAU_INT_EN 0xA0
#define VAU_INT_CLR 0xA4

#define GLB_INT_MASK 0x1004
#define GLB_INT_CLR 0x1008
#define GLB_INT_RAW 0x100C
#define GLB_START 0x1028
#define GLB_GO 0x1030
#define GLB_QOS 0x1194

#define IOVA_BASE 0x20000000UL
#define IOVA_PAGINAS 0x10000UL     /* ventana de nuestros mapeos (256 MB desde IOVA_BASE) */
#define TABLA_COMPLETA 0x100000UL
#define SONDA_TAM 0x40000UL  /* 4 GB: TODA direccion que genere el VSP pasa por la tabla; lo ajeno va a la pagina vacia */

typedef struct {
    volatile UCHAR *vsp, *pmu, *ahb;
    ULONG encendido, abiertos, trabajos, timeouts, ultimo_raw;
    FAST_MUTEX lock;
    PULONG tabla; PHYSICAL_ADDRESS tabla_pa;
    PVOID vacia; PHYSICAL_ADDRESS vacia_pa;
    PUCHAR sonda; PHYSICAL_ADDRESS sonda_pa;   /* 256 KB nuestros FUERA de la ventana, para medir si el VAU deja pasar accesos fuera de rango */
    PMDL mdl[16]; ULONG mdl_pag[16], mdl_n[16]; PUCHAR mdl_va[16]; ULONG mdl_off[16];
    ULONG sig;
    PFILE_OBJECT duenio;
    ULONG ultimo_codec;
    ULONG t_pags, t_base, vau_completo;
    ULONG acum_n; USHORT acum_off[VSP_MAX_ESCR_G]; ULONG acum_val[VSP_MAX_ESCR_G];   /* VSP_B_ACUMULAR */   /* tabla del IOMMU: paginas que cubre y primera VPN; completa = 4 GB (0x100000 paginas, base 0) */     /* codec del ultimo trabajo (los tiles 2..n de VP9 no traen 0x1020) */    /* el handle que mapeo memoria: solo el usa el VSP y solo su cierre desmapea */
    ULONG sombra[0x4000 / 4]; UCHAR sombra_ok[0x4000 / 4];   /* ultimo valor escrito por registro (se invalida al encender) */
} DEV;
static DEV G;
static PDEVICE_OBJECT Gdev;

static ULONG R(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static void Wr(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static volatile UCHAR *Map(ULONG64 pa, SIZE_T n) { PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa; return (volatile UCHAR *)MmMapIoSpaceEx(p, n, PAGE_READWRITE | PAGE_NOCACHE); }

static void Iommu(void)
{
    ULONG base = G.t_base, pags = G.t_pags, ppn = (ULONG)(G.tabla_pa.QuadPart >> 12);
    if (pags == TABLA_COMPLETA) {               /* comprobar que el registro de rango guarda 20 bits */
        Wr(G.vsp, VAU_VPN_RANGE, TABLA_COMPLETA - 1);
        if (R(G.vsp, VAU_VPN_RANGE) != TABLA_COMPLETA - 1) {   /* no: la ventana de 256 MB, con su parte de la tabla */
            base = IOVA_BASE >> 12; pags = IOVA_PAGINAS; ppn += (IOVA_BASE >> 12) * 4 / PAGE_SIZE;
        }
    }
    G.vau_completo = pags == TABLA_COMPLETA;
    Wr(G.vsp, VAU_FIRST_VPN, base);
    Wr(G.vsp, VAU_FIRST_PPN, ppn);
    Wr(G.vsp, VAU_DEF_PPN, (ULONG)(G.vacia_pa.QuadPart >> 12));
    Wr(G.vsp, VAU_ARQOS, 7);
    Wr(G.vsp, VAU_INT_EN, 0xFF);
    Wr(G.vsp, VAU_VPN_RANGE, pags - 1);                      /* el IOMMU nunca lee mas alla de nuestra tabla */
    /* 0x03 = traducir sin "bypass": un acceso fuera de rango va a la pagina vacia, nunca a una direccion fisica real.
       (Samsung usa 0x13, con bypass; en las pruebas preferimos lo seguro.) */
    Wr(G.vsp, VAU_EN, (R(G.vsp, VAU_EN) & ~0x10u) | 0x03);
    Wr(G.vsp, VAU_UPDATE, 0xFFFFFFFF);
}
static NTSTATUS Encender(void)
{
    ULONG n, e = 1;
    if (G.encendido) return STATUS_SUCCESS;
    Wr(G.pmu, PMU_PD_VSP, R(G.pmu, PMU_PD_VSP) & ~(1u << 24));
    Wr(G.pmu, PMU_PD_VSP, R(G.pmu, PMU_PD_VSP) & ~(1u << 25));
    for (n = 0; n < 100 && e; n++) { KeStallExecutionProcessor(300); e = (R(G.pmu, PMU_ESTADO) >> 8) & 0xFF; }
    if (e) return STATUS_DEVICE_NOT_READY;
    Wr(G.ahb, AHB_EB, R(G.ahb, AHB_EB) | (1u << 2));
    G.encendido = 1;
    RtlZeroMemory(G.sombra_ok, sizeof G.sombra_ok);           /* SRAM perdida: hay que reescribir todo */
    return STATUS_SUCCESS;
}
static void Resetear(void)
{
    Wr(G.ahb, AHB_RST, R(G.ahb, AHB_RST) | 0x2800);
    KeStallExecutionProcessor(10);
    Wr(G.ahb, AHB_RST, R(G.ahb, AHB_RST) & ~0x2800u);
    KeStallExecutionProcessor(10);
    Iommu();
    Wr(G.vsp, GLB_QOS, (1u << 29) | (1u << 23));
}
static void Apagar(void)
{
    if (!G.encendido) return;
    Wr(G.vsp, GLB_INT_MASK, 0); Wr(G.vsp, GLB_INT_CLR, 0x1FFF);
    Wr(G.ahb, AHB_EB, R(G.ahb, AHB_EB) & ~(1u << 2));
    Wr(G.pmu, PMU_PD_VSP, R(G.pmu, PMU_PD_VSP) | (1u << 25));
    G.encendido = 0;
}
static int Esperar(ULONG off, ULONG mask, ULONG val, ULONG us)
{
    ULONG i;
    for (i = 0; i < us / 5; i++) { if ((R(G.vsp, off) & mask) == val) return 1; KeStallExecutionProcessor(5); }
    return 0;
}


/* Mantenimiento de cache por direccion virtual (a nivel EL1). Linea de 64 bytes (Cortex-A55/A75). */
static void CacheRango(PUCHAR va, ULONG n, ULONG op)
{
    ULONG_PTR p = (ULONG_PTR)va & ~(ULONG_PTR)63, fin = (ULONG_PTR)va + n;
    __asm__ volatile("dsb sy" ::: "memory");
    if (op == 1) for (; p < fin; p += 64) __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    else         for (; p < fin; p += 64) __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
static NTSTATUS Cache(VSP_CACHE_OP *c)
{
    ULONG r;
    if (c->op != 1 && c->op != 2) return STATUS_INVALID_PARAMETER;
    for (r = 0; r < 16; r++) if (G.mdl[r] && G.mdl_va[r]) {
        ULONG ini = IOVA_BASE + (G.mdl_pag[r] << 12) + G.mdl_off[r], tam = MmGetMdlByteCount(G.mdl[r]);
        if (c->iova >= ini && c->iova - ini <= tam && c->largo <= tam - (c->iova - ini)) {
            CacheRango(G.mdl_va[r] + (c->iova - ini), c->largo, c->op); return STATUS_SUCCESS;
        }
    }
    return STATUS_INVALID_PARAMETER;
}
static NTSTATUS Mapear(VSP_MAPEO *m)
{
    ULONG r, pags, i; PMDL mdl; PPFN_NUMBER pfn;
    for (r = 0; r < 16 && G.mdl[r]; r++);
    if (r == 16 || !m->largo || m->largo > 128u * 1024 * 1024) return STATUS_INSUFFICIENT_RESOURCES;
    mdl = IoAllocateMdl((PVOID)(ULONG_PTR)m->va, m->largo, FALSE, FALSE, NULL);
    if (!mdl) return STATUS_INSUFFICIENT_RESOURCES;
    __try { MmProbeAndLockPages(mdl, UserMode, IoModifyAccess); }
    __except (EXCEPTION_EXECUTE_HANDLER) { IoFreeMdl(mdl); return STATUS_ACCESS_VIOLATION; }
    pags = ADDRESS_AND_SIZE_TO_SPAN_PAGES(m->va, m->largo);
    if (G.sig + pags > IOVA_PAGINAS) { MmUnlockPages(mdl); IoFreeMdl(mdl); return STATUS_INSUFFICIENT_RESOURCES; }
    pfn = MmGetMdlPfnArray(mdl);
    for (i = 0; i < pags; i++) G.tabla[(IOVA_BASE >> 12) - G.t_base + G.sig + i] = (ULONG)pfn[i];
    KeMemoryBarrier();
    G.mdl[r] = mdl; G.mdl_pag[r] = G.sig; G.mdl_n[r] = pags;
    G.mdl_va[r] = (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
    G.mdl_off[r] = (ULONG)(m->va & 0xFFF);
    if (G.mdl_va[r]) CacheRango(G.mdl_va[r], m->largo, 2);      /* nada sucio en cache antes del primer DMA */
    m->iova = IOVA_BASE + (G.sig << 12) + (ULONG)(m->va & 0xFFF);
    G.sig += pags;
    if (G.encendido) Wr(G.vsp, VAU_UPDATE, 0xFFFFFFFF);
    return STATUS_SUCCESS;
}
static void DesmapearTodo(void)
{
    ULONG r, i;
    for (r = 0; r < 16; r++) if (G.mdl[r]) {
        for (i = 0; i < G.mdl_n[r]; i++) G.tabla[(IOVA_BASE >> 12) - G.t_base + G.mdl_pag[r] + i] = (ULONG)(G.vacia_pa.QuadPart >> 12);
        MmUnlockPages(G.mdl[r]); IoFreeMdl(G.mdl[r]); G.mdl[r] = NULL; G.mdl_va[r] = NULL;
    }
    G.sig = 0;
    if (G.encendido) Wr(G.vsp, VAU_UPDATE, 0xFFFFFFFF);
}

/* Ejecuta la lista tal cual (en orden), con esperas al BSM, y luego el arranque. Devuelve INT_RAW (bit31 = timeout). */
static NTSTATUS Ejecutar(ULONG tn, ULONG tz, const USHORT *toff, const ULONG *tval, ULONG *raw)
{
    ULONG i, ms; LARGE_INTEGER fq, t0, t1, t2, ta, tb; ULONG nesc = 0; LONGLONG tbsm = 0; t0 = KeQueryPerformanceCounter(&fq);
    if (tn > VSP_MAX_ESCR_G) return STATUS_INVALID_PARAMETER;
    for (i = 0; i < tn; i++) if (toff[i] >= TAM_ESCR || (toff[i] & 3)) return STATUS_INVALID_PARAMETER;
    ULONG codec_job = 0;
    {   /* first_mb del trabajo: 0 = empieza un cuadro nuevo */
        ULONG primero = 1, codec = 0;
        for (i = 0; i < tn; i++) {
            if (toff[i] == 0x1044) primero = ((tval[i] >> 16) & 0x1FFF) == 0;
            if (toff[i] == 0x1020) codec = tval[i] & 0xF;          /* 4 H.264, 6 VP9, 7 HEVC */
        }
        if (!codec && !primero) codec = G.ultimo_codec;           /* tiles siguientes: la lista no trae 0x1020 */
        G.ultimo_codec = codec; codec_job = codec;
        /* Slices de continuacion: el VSP guarda en una SRAM interna la fila de arriba y el reset del AHB no la borra;
         * con ella el slice nuevo cree que sus vecinos de arriba son del mismo slice y se descuadra la lectura.
         * Apagar/encender el dominio (compuerta del PMU, la misma de cargar/descargar; NO toca reguladores) la limpia.
         * Pendiente: el filtro del borde entre slices queda imperfecto (la ultima fila de cada slice). */
        if (!primero && codec == 4) { Apagar(); KeStallExecutionProcessor(100); if (!NT_SUCCESS(Encender())) return STATUS_DEVICE_NOT_READY; }
        /* VP9: los tiles 2..n de un cuadro siguen sin reset (como la libreria: un arranque por cuadro, un GO por tile).
         * Apagar o resetear a mitad de cuadro dejo la tablet congelada (15-dic). */
        if (primero || codec != 6) { Resetear(); Wr(G.vsp, 0x1010, 0xD0); }   /* 0x1010 solo tras un reset (como la libreria) */
        else {                                  /* tile siguiente de VP9: limpiar TODAS las interrupciones del tile anterior */
            Wr(G.vsp, VAU_INT_EN, 0); Wr(G.vsp, GLB_INT_MASK, 0); Wr(G.vsp, GLB_INT_CLR, 0x1FFF); Wr(G.vsp, VAU_INT_CLR, 0xFF);
            Wr(G.vsp, GLB_START, 0);            /* como la libreria: start en 0 mientras se programa el tile */
        }
    }
    ta = KeQueryPerformanceCounter(0);
    for (i = 0; i < tn; i++) {
        ULONG o = toff[i];
        if (o < 0x100 || o == GLB_GO || o == GLB_START || o == GLB_INT_MASK || o == GLB_INT_CLR) continue;
        if (o >= 0x8000) {                                               /* operaciones del BSM: medidas aparte */
            LARGE_INTEGER b0 = KeQueryPerformanceCounter(0), b1;
            /* esperar "BSM listo" solo antes de consumir bits; antes del comando de limpiar (8008=6) el BSM aun no esta
             * configurado, nunca se pone listo y la espera se agotaba (5 ms por cuadro perdidos) */
            if ((o == 0x8008 && tval[i] != 6) || o == 0x8024) Esperar(0x8020, 1, 1, 5000);
            Wr(G.vsp, o, tval[i]); nesc++;
            if (o == 0x8000) KeStallExecutionProcessor(20);
            b1 = KeQueryPerformanceCounter(0); tbsm += b1.QuadPart - b0.QuadPart;
            continue;
        }
        {   /* tz se usa como banderas de prueba (NUNCA frecuencias): bit0 tablas CAVLC/CABAC, bit1 0x2000-0x27FF, bit2 0x1200-0x14FF */
            ULONG z = tz, k = o >> 2;
            int sram;
            if (o >= 0x4000 || k >= sizeof G.sombra / sizeof G.sombra[0]) goto escribir;   /* fuera de la sombra (BSM 0x8000..): escribir directo */
            sram = ((z & 1) && ((o >= 0x1800 && o < 0x2000) || (o >= 0x3000 && o < 0x3200))) ||
                       ((z & 2) && o >= 0x2000 && o < 0x2800) || ((z & 4) && o >= 0x1200 && o < 0x1500);
            if (sram && G.sombra_ok[k] && G.sombra[k] == tval[i]) continue;
            G.sombra[k] = tval[i]; G.sombra_ok[k] = 1;
        }
    escribir:
        Wr(G.vsp, o, tval[i]); nesc++;
        if (o == 0x8000) KeStallExecutionProcessor(20);
    }
    tb = KeQueryPerformanceCounter(0);
    Esperar(0x8020, 1, 1, 5000);                                         /* BSM listo */
    Esperar(0x8018, 1u << 27, 0, 5000);                                  /* BSM sin transferencia pendiente */
    Wr(G.vsp, GLB_INT_CLR, 0x7FF);
    Wr(G.vsp, GLB_INT_MASK, 0x1035);
    Wr(G.vsp, VAU_INT_EN, 0xFF);
    if (codec_job != 6) Wr(G.vsp, 0x1038, 0xFFFFF);      /* VP9: la libreria nunca lo escribe */
    Wr(G.vsp, GLB_START, 1);
    t1 = KeQueryPerformanceCounter(0);
    Wr(G.vsp, GLB_GO, 0xA);
    *raw = 0;
    /* Espera SIN ocupar la CPU: 300 us de sondeo fino (cuadros chicos), despues el hilo duerme de a 1 ms
     * (resolucion del reloj pedida al abrir el dispositivo). Maximo 300 ms. */
    for (ms = 0; ms < 15; ms++) {
        ULONG v = R(G.vsp, GLB_INT_RAW);
        if (v & 0x1035) { *raw = v; break; }
        KeStallExecutionProcessor(20);
    }
    for (ms = 0; !*raw && ms < 300; ms++) {
        LARGE_INTEGER uno; ULONG v;
        uno.QuadPart = -5000;                     /* 0.5 ms pedido; con resolucion de 1 ms despierta cada ~1 ms */
        KeDelayExecutionThread(KernelMode, FALSE, &uno);
        v = R(G.vsp, GLB_INT_RAW);
        if (v & 0x1035) { *raw = v; break; }
    }
    t2 = KeQueryPerformanceCounter(0);
    if (!*raw) { *raw = 0x80000000u | R(G.vsp, GLB_INT_RAW); G.timeouts++; }
    G.ultimo_raw = *raw;
    /* diagnostico: guardado en raw[1..23] (el buffer de salida es el mismo VSP_TRABAJO) */
    raw[1] = R(G.vsp, 0x1120); raw[2] = R(G.vsp, 0x8018); raw[3] = R(G.vsp, 0x8014); raw[4] = R(G.vsp, 0x801C);
    { ULONG k; for (k = 0; k < 12; k++) raw[5 + k] = R(G.vsp, 0x40 + 4 * k); }     /* VAU 0x40..0x6C: direcciones de fallo */
    raw[17] = (ULONG)((ta.QuadPart - t0.QuadPart) * 1000000 / fq.QuadPart);   /* us reset (+ciclo energia) */
    raw[18] = (ULONG)((tb.QuadPart - ta.QuadPart) * 1000000 / fq.QuadPart);   /* us escrituras */
    raw[19] = nesc;
    raw[20] = (ULONG)(tbsm * 1000000 / fq.QuadPart);                          /* us en operaciones del BSM (dentro de escrituras) */
    raw[21] = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / fq.QuadPart);   /* us de preparacion (reset + registros) */
    raw[22] = (ULONG)((t2.QuadPart - t1.QuadPart) * 1000000 / fq.QuadPart);   /* us del VSP solo (GO -> fin) */
    raw[23] = R(G.vsp, 0x1124);
    Wr(G.vsp, GLB_INT_MASK, 0); Wr(G.vsp, GLB_INT_CLR, 0x1FFF); Wr(G.vsp, VAU_INT_CLR, 0xFF);
    Wr(G.vsp, GLB_START, 0);
    G.trabajos++;
    return STATUS_SUCCESS;
}

static NTSTATUS Fin(PIRP irp, NTSTATUS st, ULONG_PTR info) { irp->IoStatus.Status = st; irp->IoStatus.Information = info; IoCompleteRequest(irp, IO_NO_INCREMENT); return st; }
static NTSTATUS AbrirCerrar(PDEVICE_OBJECT o, PIRP irp)
{
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp); NTSTATUS st = STATUS_SUCCESS; UNREFERENCED_PARAMETER(o);
    ExAcquireFastMutex(&G.lock);
    if (s->MajorFunction == IRP_MJ_CREATE) { if (G.abiertos++ == 0) { st = Encender(); if (NT_SUCCESS(st)) { Resetear(); ExSetTimerResolution(10000, TRUE); } else G.abiertos--; } }
    else if (s->MajorFunction == IRP_MJ_CLEANUP) { if (s->FileObject == G.duenio) { DesmapearTodo(); G.duenio = NULL; G.acum_n = 0; } }
    else if (s->MajorFunction == IRP_MJ_CLOSE) { if (G.abiertos && --G.abiertos == 0) { Apagar(); ExSetTimerResolution(0, FALSE); } }
    ExReleaseFastMutex(&G.lock);
    return Fin(irp, st, 0);
}
static NTSTATUS Control(PDEVICE_OBJECT o, PIRP irp)
{
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp); PVOID b = irp->AssociatedIrp.SystemBuffer;
    ULONG in = s->Parameters.DeviceIoControl.InputBufferLength, out = s->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST; ULONG_PTR info = 0; UNREFERENCED_PARAMETER(o);
    ExAcquireFastMutex(&G.lock);
    if (G.duenio && G.duenio != s->FileObject && s->Parameters.DeviceIoControl.IoControlCode != IOCTL_VSP_INFO) {
        ExReleaseFastMutex(&G.lock);                 /* otro handle esta usando el VSP */
        return Fin(irp, STATUS_DEVICE_BUSY, 0);
    }
    switch (s->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_VSP_MAPEAR:
        if (in < sizeof(VSP_MAPEO) || out < sizeof(VSP_MAPEO)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = Mapear((VSP_MAPEO *)b); info = sizeof(VSP_MAPEO); if (NT_SUCCESS(st)) G.duenio = s->FileObject; break;
    case IOCTL_VSP_EJECUTAR:
        if (in < sizeof(VSP_TRABAJO) || out < 4 || !G.encendido) { st = STATUS_INVALID_PARAMETER; break; }
        { VSP_TRABAJO *t = (VSP_TRABAJO *)b; ULONG raw[24] = { 0 }, fl = t->frecuencia, i;
          if (fl & VSP_B_CONTADORES) {          /* trozo de los contadores de VP9 (sin ejecutar nada) */
              ULONG k = (fl >> 10) & 1, *o = (ULONG *)b;
              if (out < VSP_NCONT_TROZO * 4) { st = STATUS_INVALID_PARAMETER; break; }
              for (i = 0; i < VSP_NCONT_TROZO; i++) { ULONG j = k * VSP_NCONT_TROZO + i; o[i] = j < VSP_NCONT ? R(G.vsp, 0x10000 + 4 * j) : 0; }
              info = VSP_NCONT_TROZO * 4; st = STATUS_SUCCESS; break;
          }
          if (t->n > VSP_MAX_ESCR || G.acum_n + t->n > VSP_MAX_ESCR_G) { G.acum_n = 0; st = STATUS_INVALID_PARAMETER; break; }
          for (i = 0; G.acum_n && i < t->n; i++) { G.acum_off[G.acum_n] = t->off[i]; G.acum_val[G.acum_n] = t->val[i]; G.acum_n++; }
          if (fl & VSP_B_ACUMULAR) {            /* primera parte de un trabajo grande: guardar */
              for (i = 0; !G.acum_n && i < t->n; i++) { G.acum_off[i] = t->off[i]; G.acum_val[i] = t->val[i]; }
              if (!G.acum_n) G.acum_n = t->n;
              *(ULONG *)b = 0; info = 4; st = STATUS_SUCCESS; break;
          }
          if (G.acum_n) { st = Ejecutar(G.acum_n, fl & 7, G.acum_off, G.acum_val, raw); G.acum_n = 0; }
          else st = Ejecutar(t->n, fl & 7, t->off, t->val, raw);
          RtlCopyMemory(b, raw, sizeof raw); info = sizeof raw; } break;
    case IOCTL_VSP_EJECUTAR_G:
        if (in < sizeof(VSP_TRABAJO_G) || out < 24 * 4 || !G.encendido) { st = STATUS_INVALID_PARAMETER; break; }
        { VSP_TRABAJO_G *t = (VSP_TRABAJO_G *)b; ULONG raw[24] = { 0 };
          st = Ejecutar(t->n, t->frecuencia, t->off, t->val, raw); RtlCopyMemory(b, raw, sizeof raw); info = sizeof raw; } break;
    case IOCTL_VSP_SONDA:   /* entrada ULONG op (1 = poner en cero sonda y pagina vacia); salida: pa_lo, pa_hi, bytes!=0 en sonda, bytes!=0 en vacia */
        if (out < 16 || in < 4 || !G.sonda) { st = STATUS_INVALID_PARAMETER; break; }
        { ULONG op = *(ULONG *)b, k, ns = 0, nv = 0, *o = (ULONG *)b;
          if (op == 1) { RtlZeroMemory(G.sonda, SONDA_TAM); RtlZeroMemory(G.vacia, PAGE_SIZE); }
          for (k = 0; k < SONDA_TAM; k++) ns += G.sonda[k] != 0;
          for (k = 0; k < PAGE_SIZE; k++) nv += ((PUCHAR)G.vacia)[k] != 0;
          o[0] = G.sonda_pa.LowPart; o[1] = (ULONG)G.sonda_pa.HighPart; o[2] = ns; o[3] = nv; info = 16; st = STATUS_SUCCESS; } break;
    case IOCTL_VSP_CONTADORES:
        if (out < VSP_NCONT * 4 || !G.encendido) { st = STATUS_INVALID_PARAMETER; break; }
        { ULONG k, *o = (ULONG *)b; for (k = 0; k < VSP_NCONT; k++) o[k] = R(G.vsp, 0x10000 + 4 * k); info = VSP_NCONT * 4; st = STATUS_SUCCESS; } break;
    case IOCTL_VSP_CACHE:
        if (in < sizeof(VSP_CACHE_OP)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        st = Cache((VSP_CACHE_OP *)b); break;
    case IOCTL_VSP_INFO:
        if (out < sizeof(VSP_INFO)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        { VSP_INFO *v = (VSP_INFO *)b; v->version = 0x10F | (G.t_pags == TABLA_COMPLETA ? 0x10000 : 0) | (G.vau_completo ? 0x20000 : 0);   /* bit16: tabla de 4 GB; bit17: el IOMMU la usa entera */ v->encendido = G.encendido; v->tabla_ppn = (ULONG)(G.tabla_pa.QuadPart >> 12); v->pwr_estado = (R(G.pmu, PMU_ESTADO) >> 8) & 0xFF;
          v->irqs = G.trabajos; v->timeouts = G.timeouts; st = STATUS_SUCCESS; info = sizeof(VSP_INFO); } break;
    }
    ExReleaseFastMutex(&G.lock);
    return Fin(irp, st, info);
}

/* Permisos del dispositivo: SYSTEM y Administradores todo; Todos y "ALL APPLICATION PACKAGES" (apps como
 * Peliculas y TV) solo leer/escribir, para que el decodificador de Media Foundation lo pueda abrir. */
static void PonerPermisos(PDEVICE_OBJECT dev)
{
    static SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY, mundo = SECURITY_WORLD_SID_AUTHORITY, app = { 0, 0, 0, 0, 0, 15 };
    UCHAR sys[16], adm[16], todos[16], apps[16], acl_buf[256]; SECURITY_DESCRIPTOR sd; PACL acl = (PACL)acl_buf; HANDLE h; NTSTATUS st;
    RtlInitializeSid((PSID)sys, &nt, 1); *RtlSubAuthoritySid((PSID)sys, 0) = SECURITY_LOCAL_SYSTEM_RID;
    RtlInitializeSid((PSID)adm, &nt, 2); *RtlSubAuthoritySid((PSID)adm, 0) = SECURITY_BUILTIN_DOMAIN_RID; *RtlSubAuthoritySid((PSID)adm, 1) = DOMAIN_ALIAS_RID_ADMINS;
    RtlInitializeSid((PSID)todos, &mundo, 1); *RtlSubAuthoritySid((PSID)todos, 0) = SECURITY_WORLD_RID;
    RtlInitializeSid((PSID)apps, &app, 2); *RtlSubAuthoritySid((PSID)apps, 0) = 2; *RtlSubAuthoritySid((PSID)apps, 1) = 1;   /* S-1-15-2-1 */
    if (!NT_SUCCESS(RtlCreateAcl(acl, sizeof acl_buf, ACL_REVISION))) return;
    RtlAddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, (PSID)sys);
    RtlAddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, (PSID)adm);
    RtlAddAccessAllowedAce(acl, ACL_REVISION, GENERIC_READ | GENERIC_WRITE, (PSID)todos);
    RtlAddAccessAllowedAce(acl, ACL_REVISION, GENERIC_READ | GENERIC_WRITE, (PSID)apps);
    RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    RtlSetDaclSecurityDescriptor(&sd, TRUE, acl, FALSE);
    st = ObOpenObjectByPointer(dev, OBJ_KERNEL_HANDLE, NULL, WRITE_DAC, NULL, KernelMode, &h);
    if (NT_SUCCESS(st)) { ZwSetSecurityObject(h, DACL_SECURITY_INFORMATION, &sd); ZwClose(h); }
}
static void Descargar(PDRIVER_OBJECT d)
{
    UNICODE_STRING l; UNREFERENCED_PARAMETER(d);
    Apagar();
    RtlInitUnicodeString(&l, L"\\DosDevices\\WinsocVsp"); IoDeleteSymbolicLink(&l);
    if (Gdev) IoDeleteDevice(Gdev);
    if (G.vsp) MmUnmapIoSpace((PVOID)G.vsp, TAM_VSP);
    if (G.pmu) MmUnmapIoSpace((PVOID)G.pmu, 0x1000);
    if (G.ahb) MmUnmapIoSpace((PVOID)G.ahb, 0x1000);
    if (G.tabla) MmFreeContiguousMemorySpecifyCache(G.tabla, G.t_pags * 4, MmNonCached);
    if (G.vacia) MmFreeContiguousMemorySpecifyCache(G.vacia, PAGE_SIZE, MmNonCached);
    if (G.sonda) MmFreeContiguousMemorySpecifyCache(G.sonda, SONDA_TAM, MmNonCached);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING reg)
{
    UNICODE_STRING n, l; PHYSICAL_ADDRESS lo, hi, cero; ULONG i; NTSTATUS st;
    UNREFERENCED_PARAMETER(reg);
    RtlZeroMemory(&G, sizeof G); ExInitializeFastMutex(&G.lock);
    G.vsp = Map(PA_VSP, TAM_VSP); G.pmu = Map(PA_PMU, 0x1000); G.ahb = Map(PA_AHB, 0x1000);
    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFFLL; cero.QuadPart = 0;
    /* Ventana de 256 MB: el VAU de este chip no maneja mas de 0x10000 paginas (con tabla de 4 GB, v5b/v5c, todo iba a la pagina vacia). */
    G.t_pags = IOVA_PAGINAS; G.t_base = IOVA_BASE >> 12;
    G.tabla = (PULONG)MmAllocateContiguousMemorySpecifyCache(IOVA_PAGINAS * 4, lo, hi, cero, MmNonCached);
    G.sonda = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(SONDA_TAM, lo, hi, cero, MmNonCached);
    if (G.sonda) { RtlZeroMemory(G.sonda, SONDA_TAM); G.sonda_pa = MmGetPhysicalAddress(G.sonda); }
    G.vacia = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lo, hi, cero, MmNonCached);
    if (!G.vsp || !G.pmu || !G.ahb || !G.tabla || !G.vacia) { Descargar(d); return STATUS_INSUFFICIENT_RESOURCES; }
    RtlZeroMemory(G.vacia, PAGE_SIZE);
    G.tabla_pa = MmGetPhysicalAddress(G.tabla); G.vacia_pa = MmGetPhysicalAddress(G.vacia);
    for (i = 0; i < G.t_pags; i++) G.tabla[i] = (ULONG)(G.vacia_pa.QuadPart >> 12);
    RtlInitUnicodeString(&n, L"\\Device\\WinsocVsp"); RtlInitUnicodeString(&l, L"\\DosDevices\\WinsocVsp");
    st = IoCreateDevice(d, 0, &n, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, TRUE, &Gdev);
    if (!NT_SUCCESS(st)) { Gdev = NULL; Descargar(d); return st; }
    IoCreateSymbolicLink(&l, &n);
    PonerPermisos(Gdev);
    Gdev->Flags |= DO_BUFFERED_IO; Gdev->Flags &= ~DO_DEVICE_INITIALIZING;
    d->MajorFunction[IRP_MJ_CREATE] = d->MajorFunction[IRP_MJ_CLOSE] = d->MajorFunction[IRP_MJ_CLEANUP] = AbrirCerrar;
    d->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Control;
    d->DriverUnload = Descargar;
    return STATUS_SUCCESS;     /* no toca el hardware hasta que alguien abra \\.\WinsocVsp */
}
