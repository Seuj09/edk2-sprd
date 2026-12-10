/*
 * sprdbl.c - Windows brightness slider for Infinix Smart 8 (X6525 / UMS9230).
 * Ported from Kyros70/edk2_m5a (Windows/SprdBacklight/sprdbl.c), adapted from
 * AON PWM ch2 to X6525's MIPI DSI panel backlight (31100000.dsi, TD4160,
 * 12-bit DCS 0x51, max_brightness = 4095).
 *
 * Registers WMI WmiMonitorBrightness / WmiMonitorBrightnessMethods,
 * GUID_DEVINTERFACE_BRIGHTNESS, and \\.\LCD IOCTLs on ACPI\SPRD0A02 (BKLT).
 */
#include <ntddk.h>
#include <wmilib.h>
#include <wmistr.h>

/* Unisoc UMS9230 MIPI DSI host (drivers/gpu/drm/sprd/sprd_dsi.c) */
#define DSI_PA                  0x31100000ULL
#define DSI_MAP_SIZE            0x1000
#define DSI_GEN_HDR             0x6C
#define DSI_GEN_PLD_DATA        0x70
#define DSI_CMD_MODE_STATUS     0x98
#define DSI_WDATA_FIFO_EMPTY    (1UL << 3)
#define DSI_CMD_FIFO_EMPTY      (1UL << 5)

#define BL_MAX_LEVEL            4095UL
#define BL_MIN_LEVEL            40UL    /* ~1% floor so slider 0% stays visible */
#define LEVEL_COUNT             101

/* {d43412ac-67f9-4fbb-a081-1752a2c33e84} WmiMonitorBrightness */
static const GUID g_GuidBrightness = { 0xd43412ac, 0x67f9, 0x4fbb, { 0xa0, 0x81, 0x17, 0x52, 0xa2, 0xc3, 0x3e, 0x84 } };
/* {479b20b4-5559-46fe-be97-7d222154421f} WmiMonitorBrightnessMethods */
static const GUID g_GuidMethods = { 0x479b20b4, 0x5559, 0x46fe, { 0xbe, 0x97, 0x7d, 0x22, 0x21, 0x54, 0x42, 0x1f } };

#define FILE_DEVICE_VIDEO_BL     0x00000023
#define IOCTL_BL_QUERY_SUPPORTED CTL_CODE(FILE_DEVICE_VIDEO_BL, 0x125, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BL_QUERY_DISPLAY   CTL_CODE(FILE_DEVICE_VIDEO_BL, 0x126, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BL_SET_DISPLAY     CTL_CODE(FILE_DEVICE_VIDEO_BL, 0x127, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* {FDE5BBA4-B3F9-46FB-BDAA-0728CE3100B4} GUID_DEVINTERFACE_BRIGHTNESS */
static const GUID g_GuidBrightnessIf = { 0xfde5bba4, 0xb3f9, 0x46fb, { 0xbd, 0xaa, 0x07, 0x28, 0xce, 0x31, 0x00, 0xb4 } };

typedef struct _BL_EXT {
    UNICODE_STRING IfLink;
    BOOLEAN        IfOn;
    PDEVICE_OBJECT Fdo;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT Next;
    PUCHAR         Dsi;
    ULONG          Percent;
    ULONG          LastLevel;
    WMILIB_CONTEXT Wmi;
} BL_EXT, *PBL_EXT;

#define LOG_KEY L"\\Registry\\Machine\\SOFTWARE\\SprdBl"
static ULONG g_QueryCalls, g_MethodCalls, g_IoctlCalls;
static PVOID g_ExtGlobal;
static PDEVICE_OBJECT g_CtlDev;
static UNICODE_STRING g_RegPath;
static WCHAR g_RegBuf[260];

static WMIGUIDREGINFO g_GuidList[2] = {
    { &g_GuidBrightness, 1, WMIREG_FLAG_INSTANCE_PDO },
    { &g_GuidMethods,    1, WMIREG_FLAG_INSTANCE_PDO },
};

static VOID LogVal(PCWSTR Name, ULONG V)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Name, REG_DWORD, &V, sizeof(V));
}

static ULONG QueryDsiFormat(VOID)
{
    ULONG Fmt = 0;
    RTL_QUERY_REGISTRY_TABLE Q[2];
    RtlZeroMemory(Q, sizeof(Q));
    Q[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Q[0].Name = L"DsiFormat";
    Q[0].EntryContext = &Fmt;
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Q, NULL, NULL);
    return Fmt;
}

static BOOLEAN DsiWaitFifo(PUCHAR Dsi)
{
    ULONG I;
    for (I = 0; I < 2000; I++) {
        ULONG St = READ_REGISTER_ULONG((PULONG)(Dsi + DSI_CMD_MODE_STATUS));
        if ((St & (DSI_WDATA_FIFO_EMPTY | DSI_CMD_FIFO_EMPTY)) ==
            (DSI_WDATA_FIFO_EMPTY | DSI_CMD_FIFO_EMPTY)) {
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

/*
 * Send MIPI DCS 0x51 (Set Display Brightness) over Unisoc UMS9230 DSI host.
 * DsiFormat (HKLM\SOFTWARE\SprdBl\DsiFormat):
 *   0 (default): 12-bit MSB/LSB [0x51, (lvl >> 8) & 0x0F, lvl & 0xFF] (DCS Long Write 0x39)
 *   1:           12-bit hi8/lo4 [0x51, (lvl >> 4) & 0xFF, lvl & 0x0F] (DCS Long Write 0x39)
 *   2:           8-bit short    [0x51, (lvl >> 4) & 0xFF]             (DCS Short Write 0x15)
 */
static VOID DsiSetLevel(PBL_EXT E, ULONG Level)
{
    ULONG Fmt, Payload, Hdr;
    if (E->Dsi == NULL) return;
    if (Level > BL_MAX_LEVEL) Level = BL_MAX_LEVEL;
    if (!DsiWaitFifo(E->Dsi)) {
        LogVal(L"DsiTimeout", 1);
        return;
    }
    Fmt = QueryDsiFormat();
    if (Fmt == 2) {
        Hdr = 0x15UL | (0x51UL << 8) | (((Level >> 4) & 0xFFUL) << 16);
        WRITE_REGISTER_ULONG((PULONG)(E->Dsi + DSI_GEN_HDR), Hdr);
    } else if (Fmt == 1) {
        Payload = 0x51UL | (((Level >> 4) & 0xFFUL) << 8) | ((Level & 0x0FUL) << 16);
        WRITE_REGISTER_ULONG((PULONG)(E->Dsi + DSI_GEN_PLD_DATA), Payload);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((PULONG)(E->Dsi + DSI_GEN_HDR), 0x00000339UL);
    } else {
        Payload = 0x51UL | (((Level >> 8) & 0x0FUL) << 8) | ((Level & 0xFFUL) << 16);
        WRITE_REGISTER_ULONG((PULONG)(E->Dsi + DSI_GEN_PLD_DATA), Payload);
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((PULONG)(E->Dsi + DSI_GEN_HDR), 0x00000339UL);
    }
    KeMemoryBarrier();
    E->LastLevel = Level;
    LogVal(L"LastLevel", Level);
}

static ULONG PercentToLevel(ULONG Pct)
{
    if (Pct > 100) Pct = 100;
    return BL_MIN_LEVEL + (Pct * (BL_MAX_LEVEL - BL_MIN_LEVEL)) / 100;
}

static VOID SetPercent(PBL_EXT E, ULONG Pct)
{
    if (Pct > 100) Pct = 100;
    E->Percent = Pct;
    DsiSetLevel(E, PercentToLevel(Pct));
}

/* ---------- WMI ---------- */

static NTSTATUS BlQueryRegInfo(PDEVICE_OBJECT Dev, PULONG RegFlags, PUNICODE_STRING InstanceName,
                               PUNICODE_STRING *RegistryPath, PUNICODE_STRING MofResourceName,
                               PDEVICE_OBJECT *Pdo)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    UNREFERENCED_PARAMETER(InstanceName);
    UNREFERENCED_PARAMETER(MofResourceName);
    *RegFlags = WMIREG_FLAG_INSTANCE_PDO;
    *RegistryPath = &g_RegPath;
    *Pdo = E->Pdo;
    return STATUS_SUCCESS;
}

/* WmiMonitorBrightness: UINT8 CurrentBrightness @0, UINT32 Levels @4, UINT8 Level[Levels] @8 */
#define BRIGHT_BLOCK_SIZE (8 + LEVEL_COUNT)

static NTSTATUS BlQueryDataBlock(PDEVICE_OBJECT Dev, PIRP Irp, ULONG GuidIndex, ULONG InstanceIndex,
                                 ULONG InstanceCount, PULONG InstanceLengthArray, ULONG BufferAvail,
                                 PUCHAR Buffer)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    ULONG Size, I;
    NTSTATUS S = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(InstanceIndex);

    LogVal(L"QueryCalls", ++g_QueryCalls);
    LogVal(L"LastQueryGuid", GuidIndex);
    if (InstanceLengthArray == NULL) {
        return WmiCompleteRequest(Dev, Irp, STATUS_BUFFER_TOO_SMALL, 0, IO_NO_INCREMENT);
    }
    if (InstanceCount != 1) {
        return WmiCompleteRequest(Dev, Irp, STATUS_WMI_INSTANCE_NOT_FOUND, 0, IO_NO_INCREMENT);
    }
    if (GuidIndex == 0) {
        Size = BRIGHT_BLOCK_SIZE;
        if (BufferAvail < Size) {
            return WmiCompleteRequest(Dev, Irp, STATUS_BUFFER_TOO_SMALL, Size, IO_NO_INCREMENT);
        }
        RtlZeroMemory(Buffer, Size);
        Buffer[0] = (UCHAR)E->Percent;
        *(PULONG)(Buffer + 4) = LEVEL_COUNT;
        for (I = 0; I < LEVEL_COUNT; I++) Buffer[8 + I] = (UCHAR)I;
        InstanceLengthArray[0] = Size;
    } else if (GuidIndex == 1) {
        Size = 0;
        InstanceLengthArray[0] = 0;
    } else {
        S = STATUS_WMI_GUID_NOT_FOUND;
        Size = 0;
    }
    return WmiCompleteRequest(Dev, Irp, S, Size, IO_NO_INCREMENT);
}

#pragma pack(push, 1)
typedef struct _SET_BRIGHT_IN { ULONG Timeout; UCHAR Brightness; } SET_BRIGHT_IN;
#pragma pack(pop)

static NTSTATUS BlExecuteMethod(PDEVICE_OBJECT Dev, PIRP Irp, ULONG GuidIndex, ULONG InstanceIndex,
                                ULONG MethodId, ULONG InBufferSize, ULONG OutBufferSize, PUCHAR Buffer)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    NTSTATUS S = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(InstanceIndex);
    UNREFERENCED_PARAMETER(OutBufferSize);

    LogVal(L"MethodCalls", ++g_MethodCalls);
    LogVal(L"LastMethodId", MethodId);
    if (GuidIndex != 1) {
        return WmiCompleteRequest(Dev, Irp, STATUS_WMI_GUID_NOT_FOUND, 0, IO_NO_INCREMENT);
    }
    if (InBufferSize >= sizeof(SET_BRIGHT_IN)) {
        SET_BRIGHT_IN *In = (SET_BRIGHT_IN *)Buffer;
        LogVal(L"LastSetPercent", In->Brightness);
        SetPercent(E, In->Brightness);
    } else if (MethodId > 8) {
        S = STATUS_WMI_ITEMID_NOT_FOUND;
    }
    return WmiCompleteRequest(Dev, Irp, S, 0, IO_NO_INCREMENT);
}

/* ---------- backlight control IOCTLs (brightness interface and \\.\LCD) ---------- */

static NTSTATUS BlCreateClose(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS BlIoctl(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)g_ExtGlobal;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG Code = Sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG InLen = Sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutLen = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    PUCHAR Buf = (PUCHAR)Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS S = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR Info = 0;
    UNREFERENCED_PARAMETER(Dev);

    LogVal(L"IoctlCalls", ++g_IoctlCalls);
    LogVal(L"LastIoctl", Code);
    if (E == NULL || E->Dsi == NULL) {
        S = STATUS_DEVICE_NOT_READY;
    } else if (Code == IOCTL_BL_QUERY_SUPPORTED) {
        ULONG I;
        if (OutLen < LEVEL_COUNT || Buf == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
            Info = LEVEL_COUNT;
        } else {
            for (I = 0; I < LEVEL_COUNT; I++) Buf[I] = (UCHAR)I;
            Info = LEVEL_COUNT;
            S = STATUS_SUCCESS;
        }
    } else if (Code == IOCTL_BL_QUERY_DISPLAY) {
        if (OutLen < 3 || Buf == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
            Info = 3;
        } else {
            Buf[0] = 3;                 /* DISPLAYPOLICY_BOTH */
            Buf[1] = (UCHAR)E->Percent;
            Buf[2] = (UCHAR)E->Percent;
            Info = 3;
            S = STATUS_SUCCESS;
        }
    } else if (Code == IOCTL_BL_SET_DISPLAY) {
        if (InLen < 3 || Buf == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            UCHAR Policy = Buf[0];
            UCHAR Val = (Policy & 1) ? Buf[1] : Buf[2];
            LogVal(L"IoctlSetPercent", Val);
            SetPercent(E, Val);
            S = STATUS_SUCCESS;
        }
    }
    Irp->IoStatus.Status = S;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return S;
}

static VOID BlUnload(PDRIVER_OBJECT Drv)
{
    UNICODE_STRING Link;
    UNREFERENCED_PARAMETER(Drv);
    if (g_CtlDev != NULL) {
        RtlInitUnicodeString(&Link, L"\\DosDevices\\LCD");
        IoDeleteSymbolicLink(&Link);
        IoDeleteDevice(g_CtlDev);
        g_CtlDev = NULL;
    }
}

/* ---------- PnP / power / system control ---------- */

static NTSTATUS BlCompletionSignal(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS BlPnp(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS S;

    switch (Sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        KEVENT Ev;
        PHYSICAL_ADDRESS P;
        KeInitializeEvent(&Ev, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, BlCompletionSignal, &Ev, TRUE, TRUE, TRUE);
        S = IoCallDriver(E->Next, Irp);
        if (S == STATUS_PENDING) {
            KeWaitForSingleObject(&Ev, Executive, KernelMode, FALSE, NULL);
            S = Irp->IoStatus.Status;
        }
        if (NT_SUCCESS(S)) {
            P.QuadPart = (LONGLONG)DSI_PA;
            E->Dsi = (PUCHAR)MmMapIoSpaceEx(P, DSI_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
            if (E->Dsi != NULL) {
                E->Percent = 60;
                E->LastLevel = PercentToLevel(E->Percent);
                LogVal(L"DsiStatus", READ_REGISTER_ULONG((PULONG)(E->Dsi + DSI_CMD_MODE_STATUS)));
                IoWMIRegistrationControl(Dev, WMIREG_ACTION_REGISTER);
                if (E->IfLink.Buffer != NULL && !E->IfOn) {
                    if (NT_SUCCESS(IoSetDeviceInterfaceState(&E->IfLink, TRUE))) E->IfOn = TRUE;
                    LogVal(L"IfOn", E->IfOn ? 1 : 0);
                }
            } else {
                S = STATUS_INSUFFICIENT_RESOURCES;
            }
        }
        Irp->IoStatus.Status = S;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    }
    case IRP_MN_REMOVE_DEVICE:
        IoWMIRegistrationControl(Dev, WMIREG_ACTION_DEREGISTER);
        if (E->IfOn) {
            IoSetDeviceInterfaceState(&E->IfLink, FALSE);
            E->IfOn = FALSE;
        }
        if (E->IfLink.Buffer != NULL) {
            RtlFreeUnicodeString(&E->IfLink);
            E->IfLink.Buffer = NULL;
        }
        if (g_ExtGlobal == E) g_ExtGlobal = NULL;
        if (E->Dsi != NULL) {
            MmUnmapIoSpace(E->Dsi, DSI_MAP_SIZE);
            E->Dsi = NULL;
        }
        IoSkipCurrentIrpStackLocation(Irp);
        S = IoCallDriver(E->Next, Irp);
        IoDetachDevice(E->Next);
        IoDeleteDevice(Dev);
        return S;
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        if (E->Dsi != NULL) {
            MmUnmapIoSpace(E->Dsi, DSI_MAP_SIZE);
            E->Dsi = NULL;
        }
        break;
    default:
        break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(E->Next, Irp);
}

static NTSTATUS BlPower(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(E->Next, Irp);
}

static NTSTATUS BlSysCtl(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    SYSCTL_IRP_DISPOSITION Disp;
    NTSTATUS S = WmiSystemControl(&E->Wmi, Dev, Irp, &Disp);

    switch (Disp) {
    case IrpProcessed:
        return S;
    case IrpNotCompleted:
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(E->Next, Irp);
    }
}

static NTSTATUS BlDefault(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS BlAddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT Fdo = NULL;
    PBL_EXT E;
    NTSTATUS S = IoCreateDevice(Drv, sizeof(BL_EXT), NULL, FILE_DEVICE_UNKNOWN,
                                FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(S)) return S;
    E = (PBL_EXT)Fdo->DeviceExtension;
    RtlZeroMemory(E, sizeof(*E));
    E->Fdo = Fdo;
    E->Pdo = Pdo;
    E->Next = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (E->Next == NULL) {
        IoDeleteDevice(Fdo);
        return STATUS_DEVICE_REMOVED;
    }
    g_ExtGlobal = E;
    {
        NTSTATUS Si = IoRegisterDeviceInterface(Pdo, &g_GuidBrightnessIf, NULL, &E->IfLink);
        LogVal(L"IfRegStatus", (ULONG)Si);
        if (!NT_SUCCESS(Si)) E->IfLink.Buffer = NULL;
    }
    E->Wmi.GuidCount = 2;
    E->Wmi.GuidList = g_GuidList;
    E->Wmi.QueryWmiRegInfo = BlQueryRegInfo;
    E->Wmi.QueryWmiDataBlock = BlQueryDataBlock;
    E->Wmi.SetWmiDataBlock = NULL;
    E->Wmi.SetWmiDataItem = NULL;
    E->Wmi.ExecuteWmiMethod = BlExecuteMethod;
    E->Wmi.WmiFunctionControl = NULL;
    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    ULONG I;
    ULONG Len = Reg->Length;
    if (Len > sizeof(g_RegBuf) - sizeof(WCHAR)) Len = sizeof(g_RegBuf) - sizeof(WCHAR);
    RtlCopyMemory(g_RegBuf, Reg->Buffer, Len);
    g_RegBuf[Len / sizeof(WCHAR)] = 0;
    g_RegPath.Buffer = g_RegBuf;
    g_RegPath.Length = (USHORT)Len;
    g_RegPath.MaximumLength = sizeof(g_RegBuf);

    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, LOG_KEY);
    LogVal(L"DriverLoaded", 1);
    for (I = 0; I <= IRP_MJ_MAXIMUM_FUNCTION; I++) DrvObj->MajorFunction[I] = BlDefault;
    DrvObj->MajorFunction[IRP_MJ_CREATE] = BlCreateClose;
    DrvObj->MajorFunction[IRP_MJ_CLOSE] = BlCreateClose;
    DrvObj->MajorFunction[IRP_MJ_CLEANUP] = BlCreateClose;
    DrvObj->MajorFunction[IRP_MJ_DEVICE_CONTROL] = BlIoctl;
    DrvObj->DriverUnload = BlUnload;
    {
        UNICODE_STRING Nm, Lk;
        NTSTATUS Sc;
        RtlInitUnicodeString(&Nm, L"\\Device\\SprdLcd");
        RtlInitUnicodeString(&Lk, L"\\DosDevices\\LCD");
        Sc = IoCreateDevice(DrvObj, 0, &Nm, FILE_DEVICE_VIDEO_BL, 0, FALSE, &g_CtlDev);
        if (NT_SUCCESS(Sc)) {
            Sc = IoCreateSymbolicLink(&Lk, &Nm);
            if (!NT_SUCCESS(Sc)) {
                IoDeleteDevice(g_CtlDev);
                g_CtlDev = NULL;
            } else {
                g_CtlDev->Flags &= ~DO_DEVICE_INITIALIZING;
            }
        } else {
            g_CtlDev = NULL;
        }
        LogVal(L"LcdLinkStatus", (ULONG)Sc);
    }
    DrvObj->MajorFunction[IRP_MJ_PNP] = BlPnp;
    DrvObj->MajorFunction[IRP_MJ_POWER] = BlPower;
    DrvObj->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = BlSysCtl;
    DrvObj->DriverExtension->AddDevice = BlAddDevice;
    return STATUS_SUCCESS;
}
