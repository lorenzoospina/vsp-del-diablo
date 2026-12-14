// SPDX-License-Identifier: GPL-2.0
/*
 * vspproxy.c - Las llamadas del VSP de la Unisoc T618 a traves de maliwddm (video/vsp_kmd.h). Proyecto WINSOC.
 *
 * El UMD (video/vdec_vsp.c) corre dentro del proceso de GPU de Chrome/Edge, que no puede abrir \\.\WinsocVsp.
 * Manda cada llamada en el escape privado MW_ESCAPE_VSP_CALL sobre un dispositivo D3D suyo; aqui se revisa
 * (solo mapear, ejecutar, cache e informacion, con tamanos exactos) y se hace de kernel a kernel en una sesion
 * de WinsocVsp.sys abierta para ese dispositivo, en el hilo del que llama (MAPEAR bloquea paginas del proceso
 * que llama). WinsocVsp.sys valida cada escritura de registro (nunca el IOMMU) y el VSP solo alcanza las paginas
 * que mapeo su dueno.
 *
 * WinsocVsp es exclusivo: hay UNA sesion a la vez. Se abre con la primera llamada de un dispositivo y se cierra
 * con VSP_KMD_CLOSE (el UMD al destruir el decodificador), al destruirse el dispositivo (tambien al salir el
 * proceso) o al parar el adaptador. Mientras otro dispositivo la tenga, las llamadas reciben DEVICE_BUSY y el UMD
 * decodifica por software.
 *
 * No toca reguladores, voltajes ni frecuencias.
 */

#include "maliwddm.h"
#include "../../video/vsp_kmd.h"

typedef struct _MW_VSP_SESSION {
    MW_DEVICE *Device;
    HANDLE Pid;
    HANDLE File;                        /* handle de kernel de \Device\WinsocVsp */
    PFILE_OBJECT Fo;
    PDEVICE_OBJECT Dev;
} MW_VSP_SESSION;

static void Gate(MW_ADAPTER *A) { (void)KeWaitForSingleObject(&A->VspGate, Executive, KernelMode, FALSE, NULL); }
static void Ungate(MW_ADAPTER *A) { KeSetEvent(&A->VspGate, IO_NO_INCREMENT, FALSE); }

void MwVspKmdInit(MW_ADAPTER *A)
{
    KeInitializeEvent(&A->VspGate, SynchronizationEvent, TRUE);
    A->VspSesion = NULL;
    A->VspKmdOn = FALSE;
}

void MwVspKmdStart(MW_ADAPTER *A)
{
    A->VspKmdOn = MW_T618 && MwSetting(A, L"UmdVsp", 1) != 0;
    MwLog(A, L"VspKmd", A->VspKmdOn);
}

/* Bajo VspGate. */
static void SessionClose(MW_ADAPTER *A)
{
    MW_VSP_SESSION *s = A->VspSesion;

    if (s == NULL)
        return;
    A->VspSesion = NULL;
    if (s->Device != NULL)
        s->Device->Vsp = NULL;
    /* el cierre (IRP_MJ_CLEANUP/CLOSE de WinsocVsp) desmapea, suelta las paginas y apaga el VSP */
    ObDereferenceObject(s->Fo);
    ZwClose(s->File);
    ExFreePoolWithTag(s, MW_TAG);
}

void MwVspKmdDeviceGone(MW_DEVICE *Dev)
{
    MW_ADAPTER *a;

    if (Dev == NULL || Dev->Vsp == NULL)
        return;
    a = Dev->Adapter;
    Gate(a);
    if (a->VspSesion != NULL && a->VspSesion->Device == Dev)
        SessionClose(a);
    Dev->Vsp = NULL;
    Ungate(a);
}

void MwVspKmdStop(MW_ADAPTER *A)
{
    if (A->VspKmdOn || A->VspSesionesHechas != 0) {
        MwLog(A, L"VspSesionesHechas", A->VspSesionesHechas);
        MwLog(A, L"VspLlamadas", A->VspLlamadas);
        MwLog(A, L"VspTrabajos", A->VspTrabajos);
        MwLog(A, L"VspRechazos", A->VspRechazos);
    }
    Gate(A);
    A->VspKmdOn = FALSE;
    SessionClose(A);
    Ungate(A);
}

/* Bajo VspGate: la sesion de este dispositivo, abierta si hace falta. */
static NTSTATUS SessionGet(MW_ADAPTER *A, MW_DEVICE *Dev, MW_VSP_SESSION **Out)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\WinsocVsp");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE pid = PsGetCurrentProcessId(), h = NULL;
    MW_VSP_SESSION *s = A->VspSesion;
    PFILE_OBJECT fo = NULL;
    NTSTATUS st;

    *Out = NULL;
    if (s != NULL) {
        if (s->Device != Dev)
            return STATUS_DEVICE_BUSY;          /* otro decodificador tiene el VSP */
        if (s->Pid != pid)
            return STATUS_ACCESS_DENIED;        /* un dispositivo es de su proceso */
        *Out = s;
        return STATUS_SUCCESS;
    }
    s = (MW_VSP_SESSION *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*s), MW_TAG);
    if (s == NULL)
        return STATUS_NO_MEMORY;
    /* desde el kernel (Zw): el descriptor de seguridad de WinsocVsp no se compara con el que llama; handle de
     * kernel, que el proceso no puede ver ni usar */
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | GENERIC_WRITE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL, 0, FILE_OPEN,
                      FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (NT_SUCCESS(st))
        st = ObReferenceObjectByHandle(h, 0, *IoFileObjectType, KernelMode, (PVOID *)&fo, NULL);
    if (!NT_SUCCESS(st)) {
        if (h != NULL)
            ZwClose(h);
        ExFreePoolWithTag(s, MW_TAG);
        return st;
    }
    s->Device = Dev;
    s->Pid = pid;
    s->File = h;
    s->Fo = fo;
    s->Dev = IoGetRelatedDeviceObject(fo);
    A->VspSesion = s;
    Dev->Vsp = s;
    if (++A->VspSesionesHechas <= 4)
        MwLog(A, L"VspSesionPid", (ULONG)(ULONG_PTR)pid);
    *Out = s;
    return STATUS_SUCCESS;
}

static IO_COMPLETION_ROUTINE CallDone;

static NTSTATUS CallDone(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Una llamada en la sesion, en el hilo del que llama; el IRP es nuestro (sin APC: un escape puede no recibirlas). */
static void SessionCall(MW_VSP_SESSION *S, VSP_KMD_CALL *C)
{
    KEVENT ev;
    PIRP irp;
    PIO_STACK_LOCATION sl;

    C->Returned = 0;
    irp = IoAllocateIrp(S->Dev->StackSize, FALSE);
    if (irp == NULL) {
        C->Status = STATUS_INSUFFICIENT_RESOURCES;
        return;
    }
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    irp->AssociatedIrp.SystemBuffer = C->Data;
    irp->RequestorMode = KernelMode;
    irp->Tail.Overlay.Thread = PsGetCurrentThread();
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    irp->IoStatus.Information = 0;
    sl = IoGetNextIrpStackLocation(irp);
    sl->MajorFunction = IRP_MJ_DEVICE_CONTROL;
    sl->FileObject = S->Fo;
    sl->Parameters.DeviceIoControl.IoControlCode = C->Ioctl;
    sl->Parameters.DeviceIoControl.InputBufferLength = C->InSize;
    sl->Parameters.DeviceIoControl.OutputBufferLength = C->OutSize;
    IoSetCompletionRoutine(irp, CallDone, &ev, TRUE, TRUE, TRUE);
    (void)IoCallDriver(S->Dev, irp);
    (void)KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
    C->Status = irp->IoStatus.Status;
    if (NT_SUCCESS(C->Status) && irp->IoStatus.Information <= C->OutSize)
        C->Returned = (ULONG)irp->IoStatus.Information;
    IoFreeIrp(irp);
}

/* MW_ESCAPE_VSP_CALL, en el contexto del que llama, PASSIVE_LEVEL. */
NTSTATUS MwEscapeVspCall(MW_ADAPTER *A, const DXGKARG_ESCAPE *Esc)
{
    VSP_KMD_CALL *c, *out = (VSP_KMD_CALL *)Esc->pPrivateDriverData;
    MW_VSP_SESSION *s = NULL;
    NTSTATUS st = STATUS_SUCCESS;
    int why;

    if (!MW_T618 || Esc->PrivateDriverDataSize < sizeof(VSP_KMD_CALL))
        return STATUS_INVALID_PARAMETER;
    /* copia propia: lo que se revisa es lo que se usa */
    c = (VSP_KMD_CALL *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), MW_TAG);
    if (c == NULL)
        return STATUS_NO_MEMORY;
    RtlCopyMemory(c, Esc->pPrivateDriverData, sizeof(*c));
    why = vsp_kmd_check(c, Esc->PrivateDriverDataSize, Esc->hDevice != NULL);

    if (why == 0 && c->Ioctl == VSP_KMD_PROBE) {
        VSP_KMD_INFO k;

        RtlZeroMemory(&k, sizeof(k));
        k.On = A->VspKmdOn;
        k.Sesion = A->VspSesion != NULL;
        k.SesionesHechas = A->VspSesionesHechas;
        k.Llamadas = A->VspLlamadas;
        k.Trabajos = A->VspTrabajos;
        k.Rechazos = A->VspRechazos;
        k.UltimoStatus = (int)A->VspUltimoStatus;
        k.UltimoPid = A->VspUltimoPid;
        out->Status = STATUS_SUCCESS;
        out->Returned = sizeof(k);
        out->Magic = VSP_KMD_MAGIC;
        RtlCopyMemory(out->Data, &k, sizeof(k));
        ExFreePoolWithTag(c, MW_TAG);
        return STATUS_SUCCESS;
    }
    if (!A->VspKmdOn)
        st = STATUS_NOT_SUPPORTED;
    else if (why != 0)
        st = STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(st)) {
        A->VspRechazos++;
        A->VspUltimoStatus = (ULONG)st;
        ExFreePoolWithTag(c, MW_TAG);
        return st;
    }

    Gate(A);
    if (c->Ioctl == VSP_KMD_CLOSE) {
        MW_DEVICE *dev = (MW_DEVICE *)Esc->hDevice;
        if (A->VspSesion != NULL && A->VspSesion->Device == dev && A->VspSesion->Pid == PsGetCurrentProcessId())
            SessionClose(A);
        Ungate(A);
        out->Status = STATUS_SUCCESS;
        out->Returned = 0;
        out->Magic = VSP_KMD_MAGIC;
        ExFreePoolWithTag(c, MW_TAG);
        return STATUS_SUCCESS;
    }
    st = SessionGet(A, (MW_DEVICE *)Esc->hDevice, &s);
    if (NT_SUCCESS(st)) {
        SessionCall(s, c);                              /* bajo VspGate: las llamadas al VSP van una por una */
        A->VspLlamadas++;
        if (c->Ioctl == VSP_KMD_EJECUTAR && NT_SUCCESS(c->Status))
            A->VspTrabajos++;
        A->VspUltimoPid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    }
    Ungate(A);
    if (!NT_SUCCESS(st)) {
        /* DEVICE_BUSY (otro lo tiene) vuelve como resultado de la llamada, no como fallo del escape */
        A->VspRechazos++;
        A->VspUltimoStatus = (ULONG)st;
        c->Status = st;
        c->Returned = 0;
    }
    out->Status = c->Status;
    out->Returned = c->Returned;
    out->Magic = VSP_KMD_MAGIC;
    if (c->Returned)
        RtlCopyMemory(out->Data, c->Data, c->Returned);
    ExFreePoolWithTag(c, MW_TAG);
    return STATUS_SUCCESS;
}
