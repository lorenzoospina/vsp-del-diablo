/* T618 (Galaxy Tab A8): scan-out por el DPU r4p0 de Unisoc, en lugar del VOP2.
 *
 * Lo que dejo el bootloader (sonda WinsocDpuProbe, 2026-12-10): DPU en
 * 0x20300000 en modo DPI (dpi_ctrl bit 16), capa 0 = 0x9E000000, ctrl 0x35
 * (ARGB8888, alfa de capa), 1200x1920, pitch 1200 px; IOMMU del DPU
 * (0x20300800, "iommuvau-dispc") apagado.
 *
 * Aqui: el IOMMU traduce una ventana de IOVA (0x30000000, como Android) con
 * una tabla plana (una entrada de 32 bits = PFN por pagina) y "VA out of
 * range bypass": lo que este fuera de la ventana (0x9E000000) sigue yendo a
 * la direccion fisica. Cada primaria entra en una ranura de la ventana, y un
 * flip es escribir la direccion de la capa 0 (+ rotacion por hardware) y el
 * bit "update" (dpu_ctrl bit 2), que el DPU toma en el siguiente vsync.
 * Registros y secuencia: kernel de Samsung, drivers/gpu/drm/sprd/dpu/dpu_r4p0.c
 * y drivers/soc/sprd/iommu/drv (sprd_iommuvau). */

#include "dvfs_t618.c"

#define DPU_PA          0x20300000u
#define DPU_SIZE        0x1000u
#define DPU_CTRL        0x004u
#define DPU_L0_ADDR     0x030u
#define DPU_L0_CTRL     0x040u
#define DPU_L0_SIZE     0x044u
#define DPU_L0_PITCH    0x048u
#define DPU_L0_POS      0x04Cu
#define DPU_L0_CROP     0x05Cu
#define DPU_INT_RAW     0x1ECu
#define MMU_BASE        0x800u
#define MMU_EN          (MMU_BASE + 0x04)
#define MMU_UPDATE      (MMU_BASE + 0x08)
#define MMU_FIRST_PPN   (MMU_BASE + 0x10)
#define MMU_DEFAULT_PPN (MMU_BASE + 0x14)
#define MMU_FIRST_VPN   (MMU_BASE + 0x1C)
#define MMU_VPN_RANGE   (MMU_BASE + 0x20)
#define MMU_ARQOS       (MMU_BASE + 0x34)
#define MMU_INT_EN      (MMU_BASE + 0xA0)
#define T618_IOVA       0x30000000u
#define L0_CTRL_BASE    0x35u           /* lo del bootloader: activa, alfa de capa, ARGB8888 */

static __inline void DW(MW_ADAPTER *A, ULONG Off, ULONG V) { WRITE_REGISTER_ULONG((volatile ULONG *)(A->VopVa + Off), V); }
static __inline ULONG DR(MW_ADAPTER *A, ULONG Off) { return READ_REGISTER_ULONG((volatile ULONG *)(A->VopVa + Off)); }

static ULONG T618Rot(MW_ADAPTER *A, UINT Deg)
{
    /* Windows cuenta en sentido antihorario, igual que DRM_MODE_ROTATE_*.
     * Si en la tablet sale al reves: reg add ... /v DpuRotSwap /d 1 */
    if (Deg == 90)  return A->T618RotSwap ? 3u : 1u;
    if (Deg == 270) return A->T618RotSwap ? 1u : 3u;
    if (Deg == 180) return 2u;
    return 0u;
}

static void T618Show(MW_ADAPTER *A, ULONG Addr, ULONG W, ULONG H, ULONG PitchPx, ULONG Rot)
{
    DW(A, DPU_L0_ADDR, Addr);
    DW(A, DPU_L0_SIZE, (W & 0xFFFF) | (H << 16));
    DW(A, DPU_L0_PITCH, PitchPx);
    DW(A, DPU_L0_POS, 0);
    DW(A, DPU_L0_CROP, 0);
    DW(A, DPU_L0_CTRL, L0_CTRL_BASE | ((Rot & 7) << 20));
    DW(A, DPU_CTRL, 1u << 2);           /* update: se toma en el siguiente vsync */
}

static BOOLEAN T618Fits(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    ULONG pitch = P->Pitch ? P->Pitch : P->Width * 4;
    if (pitch != P->Width * 4 || (pitch & 15))
        return FALSE;
    return (P->Width == A->Fb.Width && P->Height == A->Fb.Height) ||
           (P->Width == A->Fb.Height && P->Height == A->Fb.Width);
}

void MwScanStart(MW_ADAPTER *A)
{
    PHYSICAL_ADDRESS lo = {0}, hi, pa;
    SIZE_T n;
    ULONG entries;

    A->ScanReady = FALSE;
    A->ScanSlotCount = MW_SCAN_SLOTS;
    if (!A->T618DvfsOn)
        T618DvfsStart(A);
    A->T618RotSwap = MwSetting(A, L"DpuRotSwap", 0) != 0;
    if (A->FbVa == NULL || A->FbSize == 0)
        return;
    A->ScanSlotBytes = (ULONG)((A->FbSize + 0xFFFFF) & ~(SIZE_T)0xFFFFF);
    entries = A->ScanSlotCount * (A->ScanSlotBytes >> PAGE_SHIFT);
    /* la tabla y, detras, una pagina en cero para lo que no este entrado */
    n = ((SIZE_T)entries * 4 + PAGE_SIZE - 1 & ~(SIZE_T)(PAGE_SIZE - 1)) + PAGE_SIZE;
    hi.QuadPart = 0xFFFFFFFFll;
    A->ScanTables = MmAllocateContiguousMemorySpecifyCache(n, lo, hi, lo, MmNonCached);
    if (A->ScanTables == NULL)
        return;
    RtlZeroMemory(A->ScanTables, n);
    A->ScanTablesPa = MmGetPhysicalAddress(A->ScanTables);
    A->ScanTablesTotal = (ULONG)n;
    A->T618ZeroPa = (ULONG)(A->ScanTablesPa.QuadPart + n - PAGE_SIZE);
    for (ULONG i = 0; i < entries; i++)
        ((PULONG)A->ScanTables)[i] = A->T618ZeroPa >> PAGE_SHIFT;
    pa.QuadPart = DPU_PA;
    A->VopVa = (PUCHAR)MmMapIoSpaceEx(pa, DPU_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (A->VopVa == NULL) {
        MmFreeContiguousMemory(A->ScanTables);
        A->ScanTables = NULL;
        return;
    }
    A->T618Entries = entries;
    A->T618MmuEnBefore = DR(A, MMU_EN);
    A->T618L0Before = DR(A, DPU_L0_ADDR);
    for (int i = 0; i < MW_SCAN_SLOTS_MAX; i++)
        A->ScanSlot[i] = NULL;
    A->ScanReady = TRUE;
    A->ScanSetting = MwSetting(A, L"ScanOut", 0) != 0;     /* T618: apagado salvo que se pida */
    MwLog(A, L"ScanOutSetting", A->ScanSetting);
    if (A->ScanSetting) {
        MW_ESCAPE_SCANOUT_DATA d = {0};
        d.Mode = 1;
        MwScanSet(A, &d);
        MwLog(A, L"ScanOutAtStart", d.Status);
    }
}

/* La capa 0 de vuelta al framebuffer del firmware. Cualquier IRQL. */
void MwScanToFb(MW_ADAPTER *A)
{
    if (!A->ScanReady || !A->ScanShowing)
        return;
    T618Show(A, A->Fb.PhysicAddress.LowPart, A->Fb.Width, A->Fb.Height, A->Fb.Pitch / 4, 0);
    A->ScanShowing = FALSE;
    A->ScanToFbs++;
}

static ULONG T618Why(MW_ADAPTER *A, MW_ALLOCATION *P);
ULONG MwScanWhy(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    ULONG w = T618Why(A, P);
    A->T618LastWhy = w | (P ? ((P->Mapped ? 0x10u : 0) | (P->ScanIova ? 0x20u : 0) | ((P->Flags & MW_ALLOC_PRIMARY) ? 0x40u : 0)) : 0x80u);
    return w;
}
static ULONG T618Why(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    if (!A->ScanOn || !A->ScanPaging)
        return MW_SCAN_WHY_OFF;
    if (P == NULL || P->ScanIova == 0 || !P->Mapped)
        return MW_SCAN_WHY_NOT_MAPPED;
    /* Del tamano del panel: Windows ya la giro (DWM), se muestra tal cual.
     * Del tamano cruzado: la gira el DPU (MwFlipDegrees dice cuanto). */
    if (P->Width == A->Fb.Width && P->Height == A->Fb.Height)
        return 0;
    if (MwFlipDegrees(A, P) != 0)
        return 0;
    return MW_SCAN_WHY_SIZE;
}

BOOLEAN MwScanUsable(MW_ADAPTER *A, MW_ALLOCATION *P) { return MwScanWhy(A, P) == 0; }

void MwScanCheck(MW_ADAPTER *A) { UNREFERENCED_PARAMETER(A); }

ULONG MwScanMmuStatus(MW_ADAPTER *A, ULONG Which, ULONG *FaultAddr)
{
    UNREFERENCED_PARAMETER(Which);
    *FaultAddr = 0;
    return (A->ScanReady && A->VopVa != NULL) ? DR(A, MMU_EN) : 0xFFFFFFFFu;
}

void MwScanPower(MW_ADAPTER *A, BOOLEAN On)
{
    MW_ESCAPE_SCANOUT_DATA d = {0};
    if (!A->ScanReady)
        return;
    if (!On) {
        if (A->ScanOn || A->ScanPaging) {
            A->ScanResume = A->ScanOn != 0;
            d.Mode = 2;
            MwScanSet(A, &d);
        }
    } else if (A->ScanResume) {
        A->ScanResume = FALSE;
        d.Mode = 1;
        MwScanSet(A, &d);
    }
}

BOOLEAN MwScanFlip(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    if (!MwScanUsable(A, P))
        return FALSE;
    T618Show(A, P->ScanIova, P->Width, P->Height, P->Width, T618Rot(A, MwFlipDegrees(A, P)));
    A->ScanShowing = TRUE;
    A->ScanFlips++;
    return TRUE;
}

ULONG MwScan2Why(MW_ADAPTER *A, MW_ALLOCATION *P) { UNREFERENCED_PARAMETER(A); UNREFERENCED_PARAMETER(P); return MW_SCAN_WHY_OFF; }
BOOLEAN MwScan2Flip(MW_ADAPTER *A, MW_ALLOCATION *P) { UNREFERENCED_PARAMETER(A); UNREFERENCED_PARAMETER(P); return FALSE; }
void MwScan2ToFb(MW_ADAPTER *A) { UNREFERENCED_PARAMETER(A); }
void MwScanWinToFb(MW_ADAPTER *A, ULONG Mst, ULONG Cfg, ULONG Pa)
{ UNREFERENCED_PARAMETER(A); UNREFERENCED_PARAMETER(Mst); UNREFERENCED_PARAMETER(Cfg); UNREFERENCED_PARAMETER(Pa); }
BOOLEAN MwScanScale(MW_ADAPTER *A, UINT Width, UINT Height, UINT How)
{ UNREFERENCED_PARAMETER(How); return Width == A->Fb.Width && Height == A->Fb.Height; }   /* sin escalado: solo el modo nativo */
void MwScanNativeWindow(MW_ADAPTER *A) { UNREFERENCED_PARAMETER(A); }

/* Una primaria recibe paginas: entra en una ranura. Bajo MmuLock. */
void MwScanMap(MW_ADAPTER *A, MW_ALLOCATION *P, PPFN_NUMBER Pfn, ULONG Pages)
{
    int s;
    ULONG first;
    PULONG pt = (PULONG)A->ScanTables;

    if (!A->ScanReady || !(P->Flags & MW_ALLOC_PRIMARY))
        return;
    if (!T618Fits(A, P) || Pages > (A->ScanSlotBytes >> PAGE_SHIFT)) {
        A->ScanMismatch++;
        A->ScanLastW = P->Width;
        A->ScanLastH = P->Height;
        A->ScanLastPitch = P->Pitch;
        return;
    }
    for (s = 0; s < (int)A->ScanSlotCount; s++)
        if (A->ScanSlot[s] == P || A->ScanSlot[s] == NULL)
            break;
    if (s == (int)A->ScanSlotCount) {
        A->ScanNoSlot++;
        return;
    }
    first = (ULONG)s * (A->ScanSlotBytes >> PAGE_SHIFT);
    for (ULONG i = 0; i < Pages; i++)
        pt[first + i] = (ULONG)Pfn[i];
    KeMemoryBarrier();
    if (A->ScanPaging)
        DW(A, MMU_UPDATE, 0xFFFFFFFFu);
    A->ScanSlot[s] = P;
    P->ScanIova = T618_IOVA + (ULONG)s * A->ScanSlotBytes;
    A->ScanMaps++;
}

/* La primaria pierde sus paginas. Bajo MmuLock. Las entradas se quedan
 * (como en el VOP2): el DPU puede leer un cuadro mas de ellas. */
void MwScanUnmap(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    if (!A->ScanReady || P->ScanIova == 0)
        return;
    P->ScanIova = 0;
    if (A->ScanShowing && A->ScanAlloc == P)
        MwScanToFb(A);
    for (int s = 0; s < (int)A->ScanSlotCount; s++)
        if (A->ScanSlot[s] == P)
            A->ScanSlot[s] = NULL;
}

/* MW_ESCAPE_SCANOUT. PASSIVE_LEVEL. 1 encender, 0 copiar otra vez, 2 y ademas
 * IOMMU apagado, 5/4 lo mismo y guardado para el arranque. */
NTSTATUS MwScanSet(MW_ADAPTER *A, MW_ESCAPE_SCANOUT_DATA *D)
{
    if (!A->ScanReady) {
        D->Status = 0xFFFFFFFFu;
        return STATUS_SUCCESS;
    }
    if (D->Mode == 4 || D->Mode == 5) {
        MwSetSetting(A, L"ScanOut", D->Mode == 5);
        A->ScanSetting = D->Mode == 5;
        D->Mode = D->Mode == 5 ? 1 : 0;
    }
    ExAcquireFastMutex(&A->MmuLock);
    if (D->Mode == 1) {
        if (!A->ScanPaging) {
            DW(A, MMU_FIRST_VPN, T618_IOVA >> PAGE_SHIFT);
            DW(A, MMU_FIRST_PPN, (ULONG)(A->ScanTablesPa.QuadPart >> PAGE_SHIFT));
            DW(A, MMU_DEFAULT_PPN, A->T618ZeroPa >> PAGE_SHIFT);
            DW(A, MMU_VPN_RANGE, A->T618Entries - 1);
            DW(A, MMU_ARQOS, 7);
            DW(A, MMU_INT_EN, 0);                       /* nadie atiende esa interrupcion */
            DW(A, MMU_EN, DR(A, MMU_EN) | 0x13);        /* activo + bypass fuera de la ventana */
            DW(A, MMU_UPDATE, 0xFFFFFFFFu);
            A->ScanPaging = (DR(A, MMU_EN) & 0x13) == 0x13;
        }
        InterlockedExchange(&A->ScanOn, A->ScanPaging ? 1 : 0);
    } else if (D->Mode == 0 || D->Mode == 2) {
        InterlockedExchange(&A->ScanOn, 0);
        MwScanToFb(A);
        if (D->Mode == 2 && A->ScanPaging) {
            LARGE_INTEGER t;
            t.QuadPart = -500000;                       /* 50 ms: la capa ya se movio */
            KeDelayExecutionThread(KernelMode, FALSE, &t);
            DW(A, MMU_EN, A->T618MmuEnBefore);
            DW(A, MMU_UPDATE, 0xFFFFFFFFu);
            A->ScanPaging = FALSE;
        }
    }
    D->Status = (A->ScanOn ? 1u : 0) | (A->ScanPaging ? 2u : 0) | (A->ScanShowing ? 4u : 0);
    D->Mmu0Status = DR(A, MMU_EN);
    D->Mmu1Status = DR(A, DPU_L0_ADDR);
    D->Faults = A->ScanFaults;
    D->FaultAddr = DR(A, DPU_INT_RAW);
    D->Flips = A->ScanFlips;
    D->Maps = A->ScanMaps;
    D->ToFbs = A->ScanToFbs;
    D->Mismatch = A->ScanMismatch;
    D->NoSlot = A->ScanNoSlot;
    D->FbPa = A->Fb.PhysicAddress.LowPart;
    ExReleaseFastMutex(&A->MmuLock);
    return STATUS_SUCCESS;
}

void MwScanStop(MW_ADAPTER *A)
{
    MW_ESCAPE_SCANOUT_DATA d = {0};

    T618DvfsStop(A);

    if (!A->ScanReady)
        return;
    A->ScanShowing = TRUE;      /* que MwScanToFb escriba si o si */
    d.Mode = 2;
    MwScanSet(A, &d);
    A->ScanReady = FALSE;
    if (A->VopVa != NULL) {
        MmUnmapIoSpace(A->VopVa, DPU_SIZE);
        A->VopVa = NULL;
    }
    /* La tabla se suelta despues de 50 ms con el IOMMU apagado (MwScanSet). */
    if (A->ScanTables != NULL && !A->ScanPaging) {
        MmFreeContiguousMemory(A->ScanTables);
        A->ScanTables = NULL;
    }
}
