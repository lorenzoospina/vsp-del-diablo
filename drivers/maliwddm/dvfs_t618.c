/* v636: el bloque DVFS acepta DVFS_INDEX_CFG pero no lo aplica (su CGM sigue en 384 MHz con la
 * GPU ocupada), asi que el reloj se cambia como Linux (sharkl5pro-clk.c gpu_core_clk/gpu_mem_clk):
 * GPU_APB +4 (core) y +8 (mem), selector en bits 6:4 = 1 twpll-384m, 2 twpll-512m, 3 lpll-614m4,
 * 4 twpll-768m, 5 gpll (850, solo si el GPLL esta enganchado: GC PLL 0x323E0048 bit 18).
 * Sys sigue = mem / 4 (+C). Escalon segun trabajo (trabajos terminados por medio segundo)
 * y limitado por la temperatura.
 *
 * T618: velocidad de la Mali por el bloque DVFS de Unisoc y guardia termica con el sensor de la GPU.
 *
 * Bloque DVFS (0x60110000, sonda 2026-12-10): 8 escalones CORE_INDEXn_MAP ya cargados por el
 * firmware: 0 = 384 MHz, 1 = 512, 2 = 614.4, 3 = 768, 4..7 = 850 (tabla de Samsung,
 * sharkl5Pro.dtsi sprd,dvfs-lists). DVFS_INDEX_CFG (0x8C) elige el escalon; con la GPU ociosa
 * el hardware baja a DVFS_INDEX_IDLE_CFG (0x90). Voltaje: DCDC_GPU del PMIC ya esta en 800 mV
 * (0x1854 = 0x100), el de Samsung para 768 y 850 MHz; aqui no se toca.
 *
 * Sensor: AP_THM1 (0x32210000) sensor 0 = "gpu-sensor" (drivers/thermal/sprd_thermal.c):
 * mC = k * raw - b, con ideal_k 262 / ideal_b 66400 de sharkl5 y la calibracion de fabrica del
 * efuse (copia en 0x800, palabra 15 = offset 0x3c: bit 0 signo, bits 1-7 ratio, bits 8-15 delta
 * del sensor 0), como sprd_thm_sensor_calibration. En esta tablet: k 256, b 55650.
 * Guardia: >= 80 C baja un escalon, <= 72 C sube uno (hasta GpuMaxIdx), >= 90 C al minimo.
 * Sin lectura valida, 384 MHz. */

#define DVFS_PA         0x60110000u
#define DVFS_INDEX_CFG  0x08Cu
#define DVFS_IDLE_CFG   0x090u
#define DVFS_CGM_DBG    0x034u
#define THM_PA          0x32210000u
#define THM_CTL         0x000u
#define THM_INT_CLR     0x014u
#define THM_DET_PERIOD  0x010u
#define THM_MON_PERIOD  0x04Cu
#define THM_MON_CTL     0x050u
#define THM_STS1        0x054u
#define THM_SEN0_TEMP   0x05Cu
#define T618_DVFS_MS    500
#define GPUAPB_PA       0x60100000u
#define GCPLL_PA        0x323E0000u

static const ULONG T618Mhz[8] = { 384, 512, 614, 768, 850, 850, 850, 850 };

static __inline void RW(PUCHAR B, ULONG O, ULONG V) { WRITE_REGISTER_ULONG((volatile ULONG *)(B + O), V); }
static __inline ULONG RR(PUCHAR B, ULONG O) { return READ_REGISTER_ULONG((volatile ULONG *)(B + O)); }

static LONG T618TempMc(MW_ADAPTER *A)
{
    ULONG raw;
    if (A->T618ThmVa == NULL)
        return MAXLONG;
    raw = RR(A->T618ThmVa, THM_SEN0_TEMP) & 0x3FF;
    A->T618ThmRaw = raw;
    if (raw == 0 || raw >= 1000)
        return MAXLONG;
    return A->T618ThmK * (LONG)raw - A->T618ThmB;
}

static void T618SetIdx(MW_ADAPTER *A, ULONG Idx)
{
    ULONG sel, v;
    if (A->T618ApbVa == NULL || !A->GpuUp)
        return;
    if (Idx > A->T618HwMax)
        Idx = A->T618HwMax;
    sel = Idx + 1;                      /* 0 -> 384 (sel 1) ... 4 -> gpll (sel 5) */
    v = RR(A->T618ApbVa, 0x4);
    RW(A->T618ApbVa, 0x4, (v & ~0x770u) | (sel << 4));        /* core, divisor 1 */
    v = RR(A->T618ApbVa, 0x8);
    RW(A->T618ApbVa, 0x8, (v & ~0x770u) | (sel << 4));        /* mem */
    A->T618Idx = Idx;
    A->T618Cgm = RR(A->T618ApbVa, 0x4) | (RR(A->T618ApbVa, 0x8) << 16);
}

/* ---- Freno del procesador (v637) ----
 * La UEFI (DvfsRapido, v09u) deja el DVFS de CPU por hardware de Linux prendido, con las tablas y
 * voltajes de Linux, en la fila 10 de los chiquitos (0x322A8000+0x214, 2002 MHz) y la 6 de los
 * grandes (+0x224, 2002 MHz). El hardware sube/baja voltaje y reloj solo al cambiar de fila; las
 * filas 3..10 y 1..6 las probo la UEFI una por una (ANALISIS_VELOCIDAD.txt). Aqui solo se elige
 * fila segun la temperatura, de a un nivel por paso, y SOLO si el arranque dejo 10/6. */
#define CPUDVFS_PA 0x322A8000u
static const UCHAR T618CpuRows[6][2] = { {10, 6}, {9, 5}, {8, 4}, {7, 3}, {5, 1}, {4, 1} };
static const USHORT T618CpuMhz[6] = { 2002, 1820, 1716, 1536, 1229, 1144 };

static void T618CpuSet(MW_ADAPTER *A, ULONG L)
{
    if (A->T618CpuVa == NULL)
        return;
    RW(A->T618CpuVa, 0x214, T618CpuRows[L][0]);
    RW(A->T618CpuVa, 0x224, T618CpuRows[L][1]);
    A->T618CpuLevel = L;
}

static void T618CpuTick(MW_ADAPTER *A, LONG Mc)
{
    ULONG l = A->T618CpuLevel;
    if (A->T618CpuVa == NULL)
        return;
    A->T618CpuTicks++;
    if (Mc == MAXLONG || Mc >= 82000) {
        if (l < 5)
            l++, A->T618CpuBrakes++;            /* cada medio segundo un nivel mas */
    } else if (Mc <= 72000 && l > 0 && (A->T618CpuTicks % 6) == 0) {
        l--;                                    /* cada 3 s uno menos */
    }
    if (l != A->T618CpuLevel)
        T618CpuSet(A, l);
    A->T618CpuSt = (RR(A->T618CpuVa, 0x214) & 0xF) | ((RR(A->T618CpuVa, 0x224) & 0xF) << 4) |
                   ((RR(A->T618CpuVa, 0x38) & 0x1F) << 8) | (((RR(A->T618CpuVa, 0x40) >> 10) & 0x1F) << 16);
}

static void T618CpuStart(MW_ADAPTER *A)
{
    /* v638: el freno de CPU (v637) esta BORRADO. Regla del proyecto: nada de reguladores, voltajes ni
     * frecuencias de CPU. No se mapea ni se escribe nada de la CPU. */
    A->T618CpuVa = NULL;
    A->T618CpuLevel = 0;
}

static void T618CpuStop(MW_ADAPTER *A)
{
    if (A->T618CpuVa == NULL)
        return;
    while (A->T618CpuLevel > 0) {               /* de vuelta como lo dejo la UEFI, fila por fila */
        T618CpuSet(A, A->T618CpuLevel - 1);
        KeStallExecutionProcessor(20000);
    }
    MmUnmapIoSpace(A->T618CpuVa, PAGE_SIZE);
    A->T618CpuVa = NULL;
}

static VOID T618DvfsDpc(PKDPC Dpc, PVOID Ctx, PVOID A1, PVOID A2)
{
    MW_ADAPTER *A = (MW_ADAPTER *)Ctx;
    LONG mc = T618TempMc(A);
    ULONG cap, want = A->T618Idx, jobs = A->JobsDone - A->T618LastJobs;
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(A1); UNREFERENCED_PARAMETER(A2);

    A->T618LastJobs = A->JobsDone;
    A->T618TempMc = mc;
    T618CpuTick(A, mc);
    /* reloj medido: ciclos de la GPU (CYCLE_COUNT 0x90) contra el contador del sistema */
    if (A->GpuUp && A->Gpu.Regs != NULL) {
        LARGE_INTEGER f, t = KeQueryPerformanceCounter(&f);
        ULONG64 cy = MK_RD(&A->Gpu, 0x90) | ((ULONG64)MK_RD(&A->Gpu, 0x94) << 32);
        if (!A->T618CycOn) {
            MK_WR(&A->Gpu, GPU_CMD, 0x05);          /* CYCLE_COUNT_START */
            A->T618CycOn = TRUE;
        } else if (t.QuadPart > A->T618LastT && cy > A->T618LastCy) {
            A->T618MeasMhz = (ULONG)(((cy - A->T618LastCy) * (ULONG64)f.QuadPart / (ULONG64)(t.QuadPart - A->T618LastT)) / 1000000u);
            if (A->T618MeasMhz > A->T618MeasMaxMhz && A->T618MeasMhz < 2000)
                A->T618MeasMaxMhz = A->T618MeasMhz;
        }
        A->T618LastCy = cy;
        A->T618LastT = t.QuadPart;
    }
    /* tope termico: baja a >= 85 C, sube a <= 78 C, todo abajo a >= 95 C (Samsung apaga a 110) */
    cap = A->T618Cap;
    if (mc == MAXLONG || mc >= 95000)
        cap = 0;
    else if (mc >= 85000 && cap > 0)
        cap--, A->T618Throttles++;
    else if (mc <= 78000 && cap < A->T618MaxIdx)
        cap++;
    A->T618Cap = cap;
    if (mc != MAXLONG && mc > A->T618TempMaxMc)
        A->T618TempMaxMc = mc;
    /* trabajo: ocupada -> al tope, quieta un segundo -> un escalon abajo */
    if (jobs >= 8) {
        want = cap;
        A->T618Quiet = 0;
    } else if (++A->T618Quiet >= 2 && want > 0) {
        want--;
        A->T618Quiet = 0;
    }
    if (want > cap)
        want = cap;
    if (want != A->T618Idx)
        T618SetIdx(A, want), A->T618Changes++;
}

static void T618DvfsStart(MW_ADAPTER *A)
{
    PHYSICAL_ADDRESS pa;
    LARGE_INTEGER due;
    ULONG i;

    A->T618MaxIdx = MwSetting(A, L"GpuMaxIdx", 4);
    A->T618IdleIdx = MwSetting(A, L"GpuIdleIdx", 0);
    if (A->T618MaxIdx > 4)
        A->T618MaxIdx = 4;              /* 850 MHz: lo maximo de Samsung */
    A->T618Idx = 0;
    A->T618TempMaxMc = MINLONG;
    {   /* calibracion de fabrica (sprd_thermal.c): sin efuse, la de fabrica por defecto */
        LONG ratio = 1000, delta = 64;
        PUCHAR ef;
        pa.QuadPart = 0;
        ef = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (ef != NULL) {
            ULONG w = RR(ef, 0x804 + 15 * 4);
            A->T618Efuse = w;
            if (w != 0) {
                ratio = (w & 1) ? 1000 - (LONG)((w >> 1) & 0x7F) : 1000 + (LONG)((w >> 1) & 0x7F);
                delta = (LONG)((w >> 8) & 0xFF);
            }
            MmUnmapIoSpace(ef, PAGE_SIZE);
        }
        A->T618ThmK = 262 * ratio / 1000;
        A->T618ThmB = 66400 + (delta - 128) * 250;
    }
    pa.QuadPart = THM_PA;
    A->T618ThmVa = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = GPUAPB_PA;
    A->T618ApbVa = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    A->T618HwMax = 3;                   /* 768 MHz del TWPLL, siempre prendido */
    pa.QuadPart = GCPLL_PA;
    {
        PUCHAR g = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (g != NULL) {
            if ((RR(g, 0x18) & (1u << 18)) == 0)
                A->T618HwMax = 1;       /* sin LPLL no hay 614: solo 384/512 seguros en orden */
            if ((RR(g, 0x48) & (1u << 18)) != 0 && A->T618HwMax == 3)
                A->T618HwMax = 4;       /* GPLL enganchado: 850 */
            A->T618Pll = RR(g, 0x18) | (RR(g, 0x48) << 16);
            MmUnmapIoSpace(g, PAGE_SIZE);
        }
    }
    if (A->T618MaxIdx > A->T618HwMax)
        A->T618MaxIdx = A->T618HwMax;
    A->T618Cap = 0;
    if (A->T618ThmVa != NULL) {
        PUCHAR t = A->T618ThmVa;
        /* sprd_thm_para_config + sen_init (sensor 0) + set_ready, sin interrupciones */
        RW(t, THM_DET_PERIOD, (RR(t, THM_DET_PERIOD) & ~0xFFFFFu) | 0x800);
        RW(t, THM_MON_CTL, (RR(t, THM_MON_CTL) & ~0xFu) | 0x7);
        RW(t, THM_MON_PERIOD, (RR(t, THM_MON_PERIOD) & ~0xFFFFu) | 0x10);
        RW(t, THM_CTL, RR(t, THM_CTL) | (1u << 2));
        for (i = 0; i < 1000 && (RR(t, THM_CTL) & (1u << 13)); i++)
            KeStallExecutionProcessor(10);
        RW(t, THM_CTL, RR(t, THM_CTL) | (1u << 1));
        RW(t, THM_CTL, RR(t, THM_CTL) | (1u << 12));
        RW(t, THM_INT_CLR, 0x1FFFFFF);
        RW(t, THM_CTL, RR(t, THM_CTL) | 1u);
        for (i = 0; i < 1000 && !(RR(t, THM_STS1) & 1u); i++)
            KeStallExecutionProcessor(100);
        A->T618ThmCtl = RR(t, THM_CTL);
    }
    MwLog(A, L"T618GpuMaxIdx", A->T618MaxIdx);
    T618CpuStart(A);
    KeInitializeTimer(&A->T618DvfsTimer);
    KeInitializeDpc(&A->T618DvfsDpcObj, T618DvfsDpc, A);
    due.QuadPart = -10000LL * 1000;     /* primer paso al segundo */
    KeSetTimerEx(&A->T618DvfsTimer, due, T618_DVFS_MS, &A->T618DvfsDpcObj);
    A->T618DvfsOn = TRUE;
}

static void T618DvfsStop(MW_ADAPTER *A)
{
    if (!A->T618DvfsOn)
        return;
    KeCancelTimer(&A->T618DvfsTimer);
    KeFlushQueuedDpcs();
    T618CpuStop(A);
    T618SetIdx(A, 0);                   /* de vuelta a 384 MHz */
    if (A->T618ApbVa) { MmUnmapIoSpace(A->T618ApbVa, PAGE_SIZE); A->T618ApbVa = NULL; }
    if (A->T618ThmVa) { MmUnmapIoSpace(A->T618ThmVa, PAGE_SIZE); A->T618ThmVa = NULL; }
    A->T618DvfsOn = FALSE;
}
