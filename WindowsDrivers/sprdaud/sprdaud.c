/*
 * sprdaud.c - audio DSP (AGDSP) link probe for UMS9230, ACPI\SPRD0A03.
 * Ported from Kyros70/edk2_m5a (Windows/SprdAudio/sprdaud.c).
 * Maps the AP/AGDSP shared message area (0x94380000), samples the SIPC rings
 * and DSP power status (0x64020544) once a second for 20 s, and logs under
 * HKLM\SOFTWARE\SprdAud.
 */
#include <ntddk.h>

#define SMSG_PA        0x94380000ULL
#define SMSG_MAP_SIZE  0x1000
#define RING_HDR_OFF   0xE00
#define RING_RX_OFF    0x900
#define PMU_STATUS_PA  0x64020544ULL
#define SAMPLES        20
#define LOG_KEY        L"\\Registry\\Machine\\SOFTWARE\\SprdAud"

typedef struct _AUD_EXT {
    PDEVICE_OBJECT Next;
    PUCHAR         Smsg;
    PUCHAR         Pmu;
    PKTHREAD       Thread;
    KEVENT         Stop;
    BOOLEAN        Running;
} AUD_EXT, *PAUD_EXT;

/* Static buffer avoids a 4 KB kernel stack frame (and __chkstk under /NODEFAULTLIB) */
static UCHAR g_SmsgCopy[SMSG_MAP_SIZE];

static VOID LogVal(PCWSTR Name, ULONG V)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Name, REG_DWORD, &V, sizeof(V));
}

static VOID LogBin(PCWSTR Name, PVOID P, ULONG Len)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Name, REG_BINARY, P, Len);
}

static ULONG Rd(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(Base + Off));
}

static VOID Sample(PAUD_EXT E, ULONG N)
{
    ULONG I;

    if (E->Pmu != NULL) LogVal(L"DspStatus", Rd(E->Pmu, 0));
    if (E->Smsg == NULL) return;
    LogVal(L"TxRd", Rd(E->Smsg, RING_HDR_OFF + 0));
    LogVal(L"TxWr", Rd(E->Smsg, RING_HDR_OFF + 4));
    LogVal(L"RxRd", Rd(E->Smsg, RING_HDR_OFF + 8));
    LogVal(L"RxWr", Rd(E->Smsg, RING_HDR_OFF + 12));
    for (I = 0; I < 4; I++) {
        static PCWSTR RxNames[4] = { L"Rx0", L"Rx1", L"Rx2", L"Rx3" };
        LogBin(RxNames[I], E->Smsg + RING_RX_OFF + I * 16, 16);
    }
    LogVal(L"Sample", N);
    if (N == 0 || N == SAMPLES - 1) {
        for (I = 0; I < SMSG_MAP_SIZE; I += 4) {
            *(PULONG)(g_SmsgCopy + I) = Rd(E->Smsg, I);
        }
        LogBin(N == 0 ? L"SmsgFirst" : L"SmsgLast", g_SmsgCopy, SMSG_MAP_SIZE);
    }
}

static VOID Worker(PVOID Ctx)
{
    PAUD_EXT E = (PAUD_EXT)Ctx;
    LARGE_INTEGER T;
    ULONG N;

    T.QuadPart = -(LONGLONG)10000000;
    for (N = 0; N < SAMPLES; N++) {
        Sample(E, N);
        if (KeWaitForSingleObject(&E->Stop, Executive, KernelMode, FALSE, &T) == STATUS_SUCCESS) break;
    }
    LogVal(L"Done", 1);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID StopWorker(PAUD_EXT E)
{
    if (E->Thread != NULL) {
        KeSetEvent(&E->Stop, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(E->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(E->Thread);
        E->Thread = NULL;
    }
    if (E->Smsg != NULL) { MmUnmapIoSpace(E->Smsg, SMSG_MAP_SIZE); E->Smsg = NULL; }
    if (E->Pmu != NULL)  { MmUnmapIoSpace(E->Pmu, 0x10);           E->Pmu = NULL; }
}

static NTSTATUS SyncDone(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS AudPnp(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PAUD_EXT E = (PAUD_EXT)Dev->DeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS S;

    switch (Sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        KEVENT Evt;
        PHYSICAL_ADDRESS P;
        HANDLE Th = NULL;
        KeInitializeEvent(&Evt, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, SyncDone, &Evt, TRUE, TRUE, TRUE);
        S = IoCallDriver(E->Next, Irp);
        if (S == STATUS_PENDING) {
            KeWaitForSingleObject(&Evt, Executive, KernelMode, FALSE, NULL);
            S = Irp->IoStatus.Status;
        }
        if (NT_SUCCESS(S)) {
            LogVal(L"Started", 1);
            P.QuadPart = (LONGLONG)SMSG_PA;
            E->Smsg = (PUCHAR)MmMapIoSpaceEx(P, SMSG_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
            P.QuadPart = (LONGLONG)PMU_STATUS_PA;
            E->Pmu = (PUCHAR)MmMapIoSpaceEx(P, 0x10, PAGE_READWRITE | PAGE_NOCACHE);
            LogVal(L"SmsgMapped", E->Smsg != NULL);
            LogVal(L"PmuMapped", E->Pmu != NULL);
            KeInitializeEvent(&E->Stop, NotificationEvent, FALSE);
            if (NT_SUCCESS(PsCreateSystemThread(&Th, THREAD_ALL_ACCESS, NULL, NULL, NULL, Worker, E))) {
                ObReferenceObjectByHandle(Th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&E->Thread, NULL);
                ZwClose(Th);
            }
        }
        Irp->IoStatus.Status = S;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    }
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        StopWorker(E);
        break;
    case IRP_MN_REMOVE_DEVICE:
        StopWorker(E);
        IoSkipCurrentIrpStackLocation(Irp);
        S = IoCallDriver(E->Next, Irp);
        IoDetachDevice(E->Next);
        IoDeleteDevice(Dev);
        return S;
    default:
        break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(E->Next, Irp);
}

static NTSTATUS AudPower(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PAUD_EXT E = (PAUD_EXT)Dev->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(E->Next, Irp);
}

static NTSTATUS AudPass(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PAUD_EXT E = (PAUD_EXT)Dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(E->Next, Irp);
}

static NTSTATUS AudAddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT Fdo = NULL;
    PAUD_EXT E;
    NTSTATUS S = IoCreateDevice(Drv, sizeof(AUD_EXT), NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(S)) return S;
    E = (PAUD_EXT)Fdo->DeviceExtension;
    RtlZeroMemory(E, sizeof(*E));
    E->Next = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (E->Next == NULL) {
        IoDeleteDevice(Fdo);
        return STATUS_DEVICE_REMOVED;
    }
    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    ULONG I;
    UNREFERENCED_PARAMETER(Reg);
    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, LOG_KEY);
    LogVal(L"DriverLoaded", 1);
    for (I = 0; I <= IRP_MJ_MAXIMUM_FUNCTION; I++) DrvObj->MajorFunction[I] = AudPass;
    DrvObj->MajorFunction[IRP_MJ_PNP] = AudPnp;
    DrvObj->MajorFunction[IRP_MJ_POWER] = AudPower;
    DrvObj->DriverExtension->AddDevice = AudAddDevice;
    return STATUS_SUCCESS;
}
