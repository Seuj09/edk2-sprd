/*
 * sprdpwrkey.c - Power button for Infinix Smart 8 (X6525 / UMS9230).
 * Ported from Kyros70/edk2_m5a (Windows/SprdPwrKey/sprdpwrkey.c):
 * - WDM HID minidriver on ACPI\SPRD0A01 (PWRK in DSDT)
 * - Polls SC2730 PMIC EIC line 1 over ADI (physical slave 0x64220000 + 0x280)
 * - Toggles X6525 TD4160 MIPI DSI backlight (0x31100000, DCS 0x51) on press
 * - Polls HKLM\SOFTWARE\SprdPwrKey\Brightness (0..255 -> 0..4095)
 */
#include <ntddk.h>
#include <hidport.h>

#define ADI_PA                  0x64200000ULL
#define ADI_SLAVE_PHYS          0x64220000UL
#define ADI_MAP_SIZE            0x1000
#define REG_ADI_RD_CMD          0x28
#define REG_ADI_RD_DATA         0x2C
#define BIT_RD_BUSY             0x80000000UL
#define PMIC_EIC_DATA           0x280UL
#define PWR_EIC_BIT             1
#define LOG_KEY                 L"\\Registry\\Machine\\SOFTWARE\\SprdPwrKey"

/* X6525 MIPI DSI backlight (31100000.dsi, TD4160 12-bit DCS 0x51) */
#define DSI_PA                  0x31100000ULL
#define DSI_MAP_SIZE            0x1000
#define DSI_GEN_HDR             0x6C
#define DSI_GEN_PLD_DATA        0x70
#define DSI_CMD_MODE_STATUS     0x98
#define DSI_WDATA_FIFO_EMPTY    (1UL << 3)
#define DSI_CMD_FIFO_EMPTY      (1UL << 5)
#define BL_MAX_LEVEL            4095UL
#define BL_DEFAULT_LEVEL        0x0A5AUL  /* X6525 DTB default-brightness */
#define PRESS_LOCKOUT           (500LL * 10000LL)   /* 500 ms debounce lockout */

static const UCHAR g_ReportDesc[] = {
    0x05, 0x01, 0x09, 0x80, 0xA1, 0x01, 0x85, 0x01,
    0x09, 0x81, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x06,
    0x75, 0x07, 0x95, 0x01, 0x81, 0x03,
    0xC0
};

static const HID_DESCRIPTOR g_HidDesc = {
    0x09, 0x21, 0x0100, 0x00, 0x01,
    { { 0x22, (USHORT)sizeof(g_ReportDesc) } }
};

#pragma pack(push, 1)
typedef struct _KEY_REPORT {
    UCHAR ReportId;
    UCHAR Bits;
} KEY_REPORT;
#pragma pack(pop)

typedef struct _DEV_CTX {
    PDEVICE_OBJECT Next;
    PUCHAR     Adi;
    PUCHAR     Dsi;
    ULONG      SavedLevel;
    ULONG      Brightness;
    BOOLEAN    BlOff;
    IO_CSQ     Csq;
    LIST_ENTRY IrpList;
    KSPIN_LOCK IrpLock;
    KSPIN_LOCK StateLock;
    PETHREAD   Thread;
    KEVENT     Stop;
    BOOLEAN    HavePending;
    UCHAR      PendingBits;
    LONG       Presses;
    LONG       ReadFails;
} DEV_CTX, *PDEV_CTX;

static VOID LogVal(PCWSTR Name, ULONG V)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Name, REG_DWORD, &V, sizeof(V));
}

static BOOLEAN AdiRead(PDEV_CTX C, ULONG Reg, PULONG Out)
{
    ULONG I, V;
    WRITE_REGISTER_ULONG((PULONG)(C->Adi + REG_ADI_RD_CMD), ADI_SLAVE_PHYS + Reg);
    KeMemoryBarrier();
    for (I = 0; I < 2000; I++) {
        V = READ_REGISTER_ULONG((PULONG)(C->Adi + REG_ADI_RD_DATA));
        if ((V & BIT_RD_BUSY) == 0) {
            *Out = V & 0xFFFF;
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static ULONG QueryRegDword(PCWSTR Name, ULONG DefaultVal)
{
    ULONG Val = DefaultVal;
    RTL_QUERY_REGISTRY_TABLE Q[2];
    RtlZeroMemory(Q, sizeof(Q));
    Q[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Q[0].Name = (PWSTR)Name;
    Q[0].EntryContext = &Val;
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Q, NULL, NULL);
    return Val;
}

static VOID DsiSetLevel(PDEV_CTX C, ULONG Level)
{
    ULONG I, Fmt, Payload, Hdr;
    if (C->Dsi == NULL) return;
    if (Level > BL_MAX_LEVEL) Level = BL_MAX_LEVEL;
    for (I = 0; I < 2000; I++) {
        ULONG St = READ_REGISTER_ULONG((PULONG)(C->Dsi + DSI_CMD_MODE_STATUS));
        if ((St & (DSI_WDATA_FIFO_EMPTY | DSI_CMD_FIFO_EMPTY)) ==
            (DSI_WDATA_FIFO_EMPTY | DSI_CMD_FIFO_EMPTY)) {
            break;
        }
        KeStallExecutionProcessor(1);
    }
    if (I >= 2000) {
        LogVal(L"DsiTimeout", 1);
        return;
    }
    Fmt = QueryRegDword(L"DsiFormat", 0);
    if (Fmt == 2) {
        Hdr = 0x15UL | (0x51UL << 8) | (((Level >> 4) & 0xFFUL) << 16);
        WRITE_REGISTER_ULONG((PULONG)(C->Dsi + DSI_GEN_HDR), Hdr);
    } else if (Fmt == 1) {
        Payload = 0x51UL | (((Level >> 4) & 0xFFUL) << 8) | ((Level & 0x0FUL) << 16);
        WRITE_REGISTER_ULONG((PULONG)(C->Dsi + DSI_GEN_PLD_DATA), Payload);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((PULONG)(C->Dsi + DSI_GEN_HDR), 0x00000339UL);
    } else {
        Payload = 0x51UL | (((Level >> 8) & 0x0FUL) << 8) | ((Level & 0xFFUL) << 16);
        WRITE_REGISTER_ULONG((PULONG)(C->Dsi + DSI_GEN_PLD_DATA), Payload);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((PULONG)(C->Dsi + DSI_GEN_HDR), 0x00000339UL);
    }
    KeMemoryBarrier();
    LogVal(L"LastLevel", Level);
}

/* ---------- cancel-safe read queue ---------- */

static VOID CsqInsert(PIO_CSQ Csq, PIRP Irp)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    InsertTailList(&C->IrpList, &Irp->Tail.Overlay.ListEntry);
}
static VOID CsqRemove(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
}
static PIRP CsqPeek(PIO_CSQ Csq, PIRP Irp, PVOID Ctx)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    PLIST_ENTRY E = (Irp == NULL) ? C->IrpList.Flink : Irp->Tail.Overlay.ListEntry.Flink;
    UNREFERENCED_PARAMETER(Ctx);
    if (E == &C->IrpList) return NULL;
    return CONTAINING_RECORD(E, IRP, Tail.Overlay.ListEntry);
}
static VOID CsqLock(PIO_CSQ Csq, PKIRQL Irql)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    KeAcquireSpinLock(&C->IrpLock, Irql);
}
static VOID CsqUnlock(PIO_CSQ Csq, KIRQL Irql)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    KeReleaseSpinLock(&C->IrpLock, Irql);
}
static VOID CsqCancelled(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    Irp->IoStatus.Status = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static VOID CompleteRead(PIRP Irp, UCHAR Bits)
{
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG Len = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    if (Irp->UserBuffer == NULL || Len < sizeof(KEY_REPORT)) {
        Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
        Irp->IoStatus.Information = 0;
    } else {
        KEY_REPORT *R = (KEY_REPORT *)Irp->UserBuffer;
        R->ReportId = 1;
        R->Bits = Bits;
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = sizeof(KEY_REPORT);
    }
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static VOID Deliver(PDEV_CTX C, UCHAR Bits)
{
    PIRP Irp = IoCsqRemoveNextIrp(&C->Csq, NULL);
    KIRQL Old;
    if (Irp == NULL) {
        KeAcquireSpinLock(&C->StateLock, &Old);
        C->PendingBits = Bits;
        C->HavePending = TRUE;
        KeReleaseSpinLock(&C->StateLock, Old);
        return;
    }
    CompleteRead(Irp, Bits);
}

/* ---------- backlight ---------- */

static VOID BacklightToggle(PDEV_CTX C)
{
    if (C->Dsi == NULL) return;
    if (!C->BlOff) {
        DsiSetLevel(C, 0);
        C->BlOff = TRUE;
    } else {
        DsiSetLevel(C, C->SavedLevel != 0 ? C->SavedLevel : BL_DEFAULT_LEVEL);
        C->BlOff = FALSE;
    }
    LogVal(L"BacklightOff", C->BlOff ? 1 : 0);
}

/* Brightness 0..255 from HKLM\SOFTWARE\SprdPwrKey\Brightness (REG_DWORD), polled. */
static VOID BrightnessPoll(PDEV_CTX C)
{
    ULONG B = 0xFFFFFFFF;
    RTL_QUERY_REGISTRY_TABLE Q[2];
    if (C->Dsi == NULL) return;
    RtlZeroMemory(Q, sizeof(Q));
    Q[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Q[0].Name = L"Brightness";
    Q[0].EntryContext = &B;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Q, NULL, NULL))) return;
    if (B > 255 || B == C->Brightness) return;
    C->Brightness = B;
    C->SavedLevel = (B * BL_MAX_LEVEL) / 255;
    if (!C->BlOff) DsiSetLevel(C, C->SavedLevel);
}

/* ---------- poll thread ---------- */

static VOID WorkerThread(PVOID Ctx)
{
    PDEV_CTX C = (PDEV_CTX)Ctx;
    LARGE_INTEGER T;
    BOOLEAN Last = FALSE, Cand = FALSE, Ignore = FALSE;
    ULONG Tick = 0, V = 0;
    ULONGLONG LastAccept = 0;

    T.QuadPart = -(LONGLONG)20 * 10000;
    LogVal(L"Stage", 4);
    while (KeWaitForSingleObject(&C->Stop, Executive, KernelMode, FALSE, &T) == STATUS_TIMEOUT) {
        BOOLEAN Now;
        if (!AdiRead(C, PMIC_EIC_DATA, &V)) {
            C->ReadFails++;
            continue;
        }
        Now = (BOOLEAN)(((V >> PWR_EIC_BIT) & 1) == 0);
        if ((++Tick % 50) == 0) {
            LogVal(L"EicData", V);
            LogVal(L"Presses", (ULONG)C->Presses);
            LogVal(L"ReadFails", (ULONG)C->ReadFails);
        }
        if ((Tick % 25) == 0) BrightnessPoll(C);
        if (Now == Cand && Now != Last) {
            Last = Now;
            if (Now) {
                ULONGLONG Nt = KeQueryInterruptTime();
                if (LastAccept != 0 && (Nt - LastAccept) < (ULONGLONG)PRESS_LOCKOUT) {
                    Ignore = TRUE;
                } else {
                    Ignore = FALSE;
                    LastAccept = Nt;
                    C->Presses++;
                    BacklightToggle(C);
                }
            }
            /*
             * Do NOT send HID System Power Down (0x81) by default: with
             * BasicDisplay.sys and no ACPI S3/S0ix resume firmware, Windows's
             * default Sleep action leaves the screen permanently black.
             * Opt in via HKLM\SOFTWARE\SprdPwrKey\SendHidPower = 1 if desired.
             */
            if (!Ignore && QueryRegDword(L"SendHidPower", 0) != 0) {
                Deliver(C, Now ? 1 : 0);
            }
        }
        Cand = Now;
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID StopWorker(PDEV_CTX C)
{
    PIRP Irp;
    if (C->Thread != NULL) {
        KeSetEvent(&C->Stop, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(C->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(C->Thread);
        C->Thread = NULL;
    }
    while ((Irp = IoCsqRemoveNextIrp(&C->Csq, NULL)) != NULL) {
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
}

/* ---------- PnP / power / IOCTL ---------- */

static NTSTATUS SyncCompletion(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS KeyPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PDEV_CTX C = (PDEV_CTX)HidExt->MiniDeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS S;

    switch (Sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        KEVENT Evt;
        HANDLE Th = NULL;
        PHYSICAL_ADDRESS P;
        KeInitializeEvent(&Evt, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, SyncCompletion, &Evt, TRUE, TRUE, TRUE);
        S = IoCallDriver(C->Next, Irp);
        if (S == STATUS_PENDING) {
            KeWaitForSingleObject(&Evt, Executive, KernelMode, FALSE, NULL);
            S = Irp->IoStatus.Status;
        }
        LogVal(L"Stage", 2);
        if (NT_SUCCESS(S)) {
            P.QuadPart = (LONGLONG)ADI_PA;
            C->Adi = (PUCHAR)MmMapIoSpaceEx(P, ADI_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
            if (C->Adi == NULL) {
                S = STATUS_INSUFFICIENT_RESOURCES;
            } else {
                LogVal(L"Stage", 3);
                P.QuadPart = (LONGLONG)DSI_PA;
                C->Dsi = (PUCHAR)MmMapIoSpaceEx(P, DSI_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
                C->Brightness = 0xFFFFFFFF;
                C->SavedLevel = BL_DEFAULT_LEVEL;
                KeResetEvent(&C->Stop);
                S = PsCreateSystemThread(&Th, THREAD_ALL_ACCESS, NULL, NULL, NULL, WorkerThread, C);
                if (NT_SUCCESS(S)) {
                    ObReferenceObjectByHandle(Th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                              (PVOID *)&C->Thread, NULL);
                    ZwClose(Th);
                } else {
                    MmUnmapIoSpace(C->Adi, ADI_MAP_SIZE);
                    C->Adi = NULL;
                    if (C->Dsi != NULL) { MmUnmapIoSpace(C->Dsi, DSI_MAP_SIZE); C->Dsi = NULL; }
                }
            }
        }
        LogVal(L"StartStatus", (ULONG)S);
        Irp->IoStatus.Status = S;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    }
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
    case IRP_MN_REMOVE_DEVICE:
        StopWorker(C);
        if (C->Dsi != NULL) {
            if (C->BlOff) DsiSetLevel(C, C->SavedLevel != 0 ? C->SavedLevel : BL_DEFAULT_LEVEL);
            MmUnmapIoSpace(C->Dsi, DSI_MAP_SIZE);
            C->Dsi = NULL;
        }
        if (C->Adi != NULL) {
            MmUnmapIoSpace(C->Adi, ADI_MAP_SIZE);
            C->Adi = NULL;
        }
        break;
    default:
        break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(C->Next, Irp);
}

static NTSTATUS KeyPower(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(HidExt->NextDeviceObject, Irp);
}

static NTSTATUS KeySysCtl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(HidExt->NextDeviceObject, Irp);
}

static NTSTATUS KeyIoctl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PDEV_CTX C = (PDEV_CTX)HidExt->MiniDeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG OutLen = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS S = STATUS_NOT_SUPPORTED;
    ULONG_PTR Info = 0;

    switch (Sp->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        if (OutLen < sizeof(g_HidDesc) || Irp->UserBuffer == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            RtlCopyMemory(Irp->UserBuffer, &g_HidDesc, sizeof(g_HidDesc));
            Info = sizeof(g_HidDesc);
            S = STATUS_SUCCESS;
        }
        break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        if (OutLen < sizeof(g_ReportDesc) || Irp->UserBuffer == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            RtlCopyMemory(Irp->UserBuffer, g_ReportDesc, sizeof(g_ReportDesc));
            Info = sizeof(g_ReportDesc);
            S = STATUS_SUCCESS;
        }
        break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        if (OutLen < sizeof(HID_DEVICE_ATTRIBUTES) || Irp->UserBuffer == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            PHID_DEVICE_ATTRIBUTES A = (PHID_DEVICE_ATTRIBUTES)Irp->UserBuffer;
            RtlZeroMemory(A, sizeof(*A));
            A->Size = sizeof(*A);
            A->VendorID = 0x5350;
            A->ProductID = 0x0A01;
            A->VersionNumber = 0x0100;
            Info = sizeof(*A);
            S = STATUS_SUCCESS;
        }
        break;
    case IOCTL_HID_READ_REPORT: {
        KIRQL Old;
        UCHAR Bits = 0;
        BOOLEAN Have = FALSE;
        KeAcquireSpinLock(&C->StateLock, &Old);
        if (C->HavePending) {
            Bits = C->PendingBits;
            C->HavePending = FALSE;
            Have = TRUE;
        }
        KeReleaseSpinLock(&C->StateLock, Old);
        if (Have) {
            CompleteRead(Irp, Bits);
            return STATUS_SUCCESS;
        }
        IoMarkIrpPending(Irp);
        IoCsqInsertIrp(&C->Csq, Irp, NULL);
        return STATUS_PENDING;
    }
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        S = STATUS_SUCCESS;
        break;
    default:
        S = STATUS_NOT_SUPPORTED;
        break;
    }
    Irp->IoStatus.Status = S;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return S;
}

static NTSTATUS KeyAddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Fdo)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)Fdo->DeviceExtension;
    PDEV_CTX C = (PDEV_CTX)HidExt->MiniDeviceExtension;
    UNREFERENCED_PARAMETER(Drv);

    RtlZeroMemory(C, sizeof(*C));
    C->Next = HidExt->NextDeviceObject;
    InitializeListHead(&C->IrpList);
    KeInitializeSpinLock(&C->IrpLock);
    KeInitializeSpinLock(&C->StateLock);
    KeInitializeEvent(&C->Stop, NotificationEvent, FALSE);
    IoCsqInitialize(&C->Csq, CsqInsert, CsqRemove, CsqPeek, CsqLock, CsqUnlock, CsqCancelled);
    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, LOG_KEY);
    LogVal(L"Stage", 1);
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    HID_MINIDRIVER_REGISTRATION R;

    DrvObj->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = KeyIoctl;
    DrvObj->MajorFunction[IRP_MJ_PNP] = KeyPnp;
    DrvObj->MajorFunction[IRP_MJ_POWER] = KeyPower;
    DrvObj->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = KeySysCtl;
    DrvObj->DriverExtension->AddDevice = KeyAddDevice;

    RtlZeroMemory(&R, sizeof(R));
    R.Revision = HID_REVISION;
    R.DriverObject = DrvObj;
    R.RegistryPath = Reg;
    R.DeviceExtensionSize = sizeof(DEV_CTX);
    R.DevicesArePolled = FALSE;
    return HidRegisterMinidriver(&R);
}
