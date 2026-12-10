/*
 * sprdbatt.c - Pure WDM Battery Miniclass Driver for SC2730 PMIC / FGU
 * Target: Infinix Smart 8 (X6525 / UMS9230) - Windows 11 ARM64
 * Hardware ID: ACPI\SPRD2730
 */

#include "sprdbatt.h"

/* Exact 21-point OCV-to-capacity curve from X6525 /proc/device-tree/battery */
typedef struct _OCV_POINT {
    ULONG Mv;
    ULONG Pct;
} OCV_POINT;

static const OCV_POINT gX6525OcvTable[] = {
    { 4380, 100 }, { 4312,  95 }, { 4248,  90 }, { 4191,  85 },
    { 4135,  80 }, { 4081,  75 }, { 4029,  70 }, { 3977,  65 },
    { 3937,  60 }, { 3875,  55 }, { 3839,  50 }, { 3813,  45 },
    { 3795,  40 }, { 3780,  35 }, { 3772,  30 }, { 3762,  25 },
    { 3746,  20 }, { 3722,  15 }, { 3683,  10 }, { 3623,   5 },
    { 3400,   0 }
};

#define X6525_OCV_COUNT (sizeof(gX6525OcvTable) / sizeof(gX6525OcvTable[0]))

/* Driver registry path copy (wmilib requires *RegistryPath from QueryWmiRegInfo) */
static WCHAR           gRegPathBuf[260];
static UNICODE_STRING  gRegPath;
static WCHAR           gParamsPathBuf[300];
static UNICODE_STRING  gParamsPath;
static volatile LONG   gDevCtlDepth = 0;
static volatile LONG   gSysCtlDepth = 0;
static volatile LONG   gCbTraceCnt  = 0;

/* Forward declarations */
DRIVER_INITIALIZE DriverEntry;
DRIVER_ADD_DEVICE SprdBattAddDevice;
DRIVER_UNLOAD     SprdBattUnload;

static DRIVER_DISPATCH SprdBattCreateClose;
static DRIVER_DISPATCH SprdBattDeviceControl;
static DRIVER_DISPATCH SprdBattPnp;
static DRIVER_DISPATCH SprdBattPower;
static DRIVER_DISPATCH SprdBattSystemControl;

static BCLASS_QUERY_TAG_CALLBACK            SprdBattQueryTag;
static BCLASS_QUERY_INFORMATION_CALLBACK    SprdBattQueryInformation;
static BCLASS_SET_INFORMATION_CALLBACK      SprdBattSetInformation;
static BCLASS_QUERY_STATUS_CALLBACK         SprdBattQueryStatus;
static BCLASS_SET_STATUS_NOTIFY_CALLBACK    SprdBattSetStatusNotify;
static BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK SprdBattDisableStatusNotify;

static KDEFERRED_ROUTINE  SprdBattPollDpc;
static IO_WORKITEM_ROUTINE SprdBattPollWorker;
static WMI_QUERY_REGINFO_CALLBACK   SprdBattQueryWmiRegInfo;
static WMI_QUERY_DATABLOCK_CALLBACK SprdBattQueryWmiDataBlock;
static VOID SprdMark(_In_ ULONG Step);
static VOID SprdMarkVal(_In_ ULONG Step, _In_ PCWSTR Name, _In_ ULONG Val);

/* --------------------------------------------------------------------------
 * Write-through file logger -> C:\X6525_Drivers\batt_trace.txt
 * -------------------------------------------------------------------------- */

static VOID
SprdBattTrace(
    _In_ PCSTR Msg
    )
{
#ifndef SPRD_FILE_TRACE
    UNREFERENCED_PARAMETER(Msg);
    return;
#else
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    ULONG len = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    while (Msg[len] != '\0' && len < 240) {
        len++;
    }
    if (len == 0) {
        return;
    }

    RtlInitUnicodeString(&path, L"\\??\\C:\\X6525_Drivers\\batt_trace.txt");
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    if (NT_SUCCESS(ZwCreateFile(
            &hFile,
            FILE_APPEND_DATA | SYNCHRONIZE,
            &oa,
            &iosb,
            NULL,
            FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            FILE_OPEN_IF,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH,
            NULL,
            0))) {
        (VOID)ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, (PVOID)Msg, len, NULL, NULL);
        ZwClose(hFile);
    }
#endif
}

static VOID
SprdBattTraceU32(
    _In_ PCSTR Prefix,
    _In_ ULONG Val
    )
{
    CHAR buf[128];
    ULONG p = 0;
    static const CHAR hex[] = "0123456789ABCDEF";
    LONG shift;

    while (Prefix[p] != '\0' && p < 96) {
        buf[p] = Prefix[p];
        p++;
    }
    buf[p++] = '0';
    buf[p++] = 'x';
    for (shift = 28; shift >= 0; shift -= 4) {
        buf[p++] = hex[(Val >> shift) & 0xFU];
    }
    buf[p++] = '\r';
    buf[p++] = '\n';
    buf[p]   = '\0';
    SprdBattTrace(buf);
}

/* --------------------------------------------------------------------------
 * Low-level ADI (SPI4) MMIO access to SC2730 PMIC
 * -------------------------------------------------------------------------- */

static VOID
SprdBattDiagWrite(
    _In_ PCWSTR Name,
    _In_ ULONG Value
    )
{
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\sprdbatt\\Diag");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) {
        RtlInitUnicodeString(&valName, Name);
        (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(hKey);
    }
}

static BOOLEAN
SprdAdiRead16Locked(
    _In_  PSPRD_BATT_EXT DevExt,
    _In_  USHORT Reg,
    _Out_ PUSHORT Value
    )
{
    ULONG i;
    ULONG data;
    volatile ULONG *rdCmd  = (volatile ULONG *)(DevExt->AdiBase + REG_ADI_RD_CMD);
    volatile ULONG *rdData = (volatile ULONG *)(DevExt->AdiBase + REG_ADI_RD_DATA);

    if (DevExt->AdiBase == NULL) {
        return FALSE;
    }

    WRITE_REGISTER_ULONG((PULONG)rdCmd, SPRD_ADI_SLAVE_PHYS_BASE + (ULONG)Reg);
    KeMemoryBarrier();
    KeStallExecutionProcessor(1);

    for (i = 0; i < ADI_READ_TIMEOUT_US; i++) {
        data = READ_REGISTER_ULONG((PULONG)rdData);
        if ((data & BIT_ADI_RD_BUSY) == 0) {
            *Value = (USHORT)(data & 0xFFFFU);
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }

    return FALSE;
}

static BOOLEAN
SprdAdiRead16(
    _In_  PSPRD_BATT_EXT DevExt,
    _In_  USHORT Reg,
    _Out_ PUSHORT Value
    )
{
    BOOLEAN ok;
    ExAcquireFastMutex(&DevExt->AdiLock);
    ok = SprdAdiRead16Locked(DevExt, Reg, Value);
    ExReleaseFastMutex(&DevExt->AdiLock);
    return ok;
}

/* --------------------------------------------------------------------------
 * OCV interpolation & SC2730 FGU telemetry sampling
 * -------------------------------------------------------------------------- */

static ULONG
SprdOcvToPercent(
    _In_ ULONG OcvMv
    )
{
    ULONG i;

    if (OcvMv >= gX6525OcvTable[0].Mv) {
        return 100;
    }
    if (OcvMv <= gX6525OcvTable[X6525_OCV_COUNT - 1].Mv) {
        return 0;
    }

    for (i = 0; i + 1 < X6525_OCV_COUNT; i++) {
        ULONG hiMv  = gX6525OcvTable[i].Mv;
        ULONG loMv  = gX6525OcvTable[i + 1].Mv;
        ULONG hiPct = gX6525OcvTable[i].Pct;
        ULONG loPct = gX6525OcvTable[i + 1].Pct;

        if (OcvMv <= hiMv && OcvMv >= loMv) {
            if (hiMv == loMv) {
                return hiPct;
            }
            return loPct + ((OcvMv - loMv) * (hiPct - loPct) + (hiMv - loMv) / 2U) / (hiMv - loMv);
        }
    }

    return 0;
}

static BOOLEAN
SprdBattSampleHardware(
    _In_  PSPRD_BATT_EXT DevExt,
    _Out_ PSPRD_BATT_SAMPLE OutSample
    )
{
    ULONG voltSum = 0;
    ULONG voltCnt = 0;
    LONG  curSum  = 0;
    ULONG curCnt  = 0;
    USHORT rawV = 0;
    USHORT rawI = 0;
    USHORT chgStat = 0;
    ULONG i;
    ULONG avgVoltRaw;
    LONG  avgCurRaw;
    ULONG voltMv;
    LONG  curMa;
    LONG  ocvSigned;
    ULONG ocvMv;
    ULONG rawPct;
    ULONG finalPct;
    ULONG state;
    LONG  rateMw;
    BOOLEAN vbus = FALSE;

    RtlZeroMemory(OutSample, sizeof(*OutSample));

    /* Take 4 samples ~100us apart to smooth transient ADC noise */
    for (i = 0; i < 4; i++) {
        if (SprdAdiRead16(DevExt, SC2730_FGU_VOLTAGE, &rawV) &&
            rawV != 0 && rawV != 0xFFFFU) {
            voltSum += (ULONG)rawV;
            voltCnt++;
        }
        if (SprdAdiRead16(DevExt, SC2730_FGU_CURRENT, &rawI) &&
            rawI != 0xFFFFU) {
            curSum += ((LONG)rawI - SC2730_FGU_CUR_BASE_ADC);
            curCnt++;
        }
        if (i < 3) {
            KeStallExecutionProcessor(100);
        }
    }

    if (voltCnt == 0) {
        return FALSE;
    }

    avgVoltRaw = (voltSum + voltCnt / 2U) / voltCnt;
    voltMv = (avgVoltRaw * 1000U + SC2730_FGU_VOLT_1000MV_ADC / 2U) / SC2730_FGU_VOLT_1000MV_ADC;
    if (voltMv < 2500U || voltMv > 5000U) {
        return FALSE;
    }

    if (curCnt > 0) {
        avgCurRaw = curSum / (LONG)curCnt;
        curMa = (avgCurRaw * 1000) / SC2730_FGU_CUR_1000MA_ADC;
    } else {
        curMa = 0;
    }

    if (SprdAdiRead16(DevExt, SC2730_CHARGER_STATUS, &chgStat) && chgStat != 0xFFFFU) {
        vbus = ((chgStat & SC2730_CHARGER_VBUS_MASK) != 0);
    }

    /* IR-compensated Open Circuit Voltage */
    ocvSigned = (LONG)voltMv - (curMa * X6525_INTERNAL_RESISTANCE_MOHM) / 1000;
    if (ocvSigned < 3000) {
        ocvMv = 3000;
    } else if (ocvSigned > 4500) {
        ocvMv = 4500;
    } else {
        ocvMv = (ULONG)ocvSigned;
    }

    rawPct = SprdOcvToPercent(ocvMv);

    /* Gently slew-rate limit percentage changes (+/-2% per poll) to avoid UI jitter */
    ExAcquireFastMutex(&DevExt->StateLock);
    if (!DevExt->HasSmoothPct) {
        DevExt->SmoothPct = rawPct;
        DevExt->HasSmoothPct = TRUE;
    } else if (rawPct > DevExt->SmoothPct) {
        ULONG diff = rawPct - DevExt->SmoothPct;
        DevExt->SmoothPct += (diff > 2U) ? 2U : diff;
    } else if (rawPct < DevExt->SmoothPct) {
        ULONG diff = DevExt->SmoothPct - rawPct;
        DevExt->SmoothPct -= (diff > 2U) ? 2U : diff;
    }
    finalPct = DevExt->SmoothPct;

    /* Determine Windows BATTERY_STATUS PowerState & signed Rate (mW) */
    rateMw = (LONG)(((LONGLONG)curMa * (LONGLONG)voltMv) / 1000LL);

    if (vbus || curMa > 25) {
        state = BATTERY_POWER_ON_LINE;
        if (curMa > 15) {
            state |= BATTERY_CHARGING;
            if (rateMw < 0) rateMw = -rateMw;
        } else if (curMa < -25) {
            state |= BATTERY_DISCHARGING;
            if (rateMw > 0) rateMw = -rateMw;
        } else if (finalPct < 99U) {
            state |= BATTERY_CHARGING;
            if (rateMw < 0) rateMw = 0;
        } else {
            rateMw = 0;
        }
    } else {
        state = BATTERY_DISCHARGING;
        if (rateMw > 0) {
            rateMw = -rateMw;
        }
        if (voltMv < X6525_CRITICAL_VOLTAGE_MV) {
            state |= BATTERY_CRITICAL;
        }
    }

    OutSample->VoltageMv    = voltMv;
    OutSample->CurrentMa    = curMa;
    OutSample->OcvMv        = ocvMv;
    OutSample->Percent      = finalPct;
    OutSample->RemainingMwh = (finalPct * X6525_FULL_CAPACITY_MWH + 50U) / 100U;
    OutSample->RateMw       = rateMw;
    OutSample->PowerState   = state;
    OutSample->VbusPresent  = vbus;
    OutSample->Valid        = TRUE;

    DevExt->LastSample = *OutSample;
    ExReleaseFastMutex(&DevExt->StateLock);

    return TRUE;
}

/* --------------------------------------------------------------------------
 * Periodic polling timer -> DPC -> passive-level work item
 * -------------------------------------------------------------------------- */

static VOID
SprdBattPollWorker(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_opt_ PVOID Context
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;
    SPRD_BATT_SAMPLE sample;
    BOOLEAN notify = FALSE;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (InterlockedCompareExchange(&devExt->Stopping, 0, 0) == 0) {
        if (SprdBattSampleHardware(devExt, &sample)) {
            ExAcquireFastMutex(&devExt->StateLock);
            if (devExt->NotifyEnabled) {
                if (sample.PowerState != devExt->NotifySpec.PowerState ||
                    sample.RemainingMwh < devExt->NotifySpec.LowCapacity ||
                    sample.RemainingMwh > devExt->NotifySpec.HighCapacity) {
                    notify = TRUE;
                }
            }
            ExReleaseFastMutex(&devExt->StateLock);

            if (notify && devExt->ClassHandle != NULL) {
                BatteryClassStatusNotify(devExt->ClassHandle);
            }
        }
    }

    InterlockedExchange(&devExt->WorkItemQueued, 0);
    KeSetEvent(&devExt->WorkItemIdleEvent, IO_NO_INCREMENT, FALSE);
}

static VOID
SprdBattPollDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (devExt == NULL || InterlockedCompareExchange(&devExt->Stopping, 0, 0) != 0) {
        return;
    }

    if (devExt->PollWorkItem != NULL &&
        InterlockedCompareExchange(&devExt->WorkItemQueued, 1, 0) == 0) {
        KeClearEvent(&devExt->WorkItemIdleEvent);
        IoQueueWorkItem(devExt->PollWorkItem, SprdBattPollWorker, DelayedWorkQueue, devExt);
    }
}

/* --------------------------------------------------------------------------
 * Battery Class Miniclass Callbacks (battc.sys)
 * -------------------------------------------------------------------------- */

static NTSTATUS
SprdBattQueryTag(
    _In_  PVOID Context,
    _Out_ PULONG BatteryTag
    )
{
    UNREFERENCED_PARAMETER(Context);
    if (InterlockedIncrement(&gCbTraceCnt) <= 120) SprdMark(130);
    *BatteryTag = SPRD_BATT_TAG;
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattCopyWideString(
    _In_ PCWSTR Src,
    _Out_writes_bytes_to_(BufferLength, *ReturnedLength) PVOID Buffer,
    _In_ ULONG BufferLength,
    _Out_ PULONG ReturnedLength
    )
{
    ULONG len = 0;
    ULONG bytes;

    while (Src[len] != L'\0') {
        len++;
    }
    bytes = (len + 1) * sizeof(WCHAR);
    *ReturnedLength = bytes;
    if (Buffer == NULL || BufferLength < bytes) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    RtlCopyMemory(Buffer, Src, bytes);
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattQueryInformation(
    _In_  PVOID Context,
    _In_  ULONG BatteryTag,
    _In_  BATTERY_QUERY_INFORMATION_LEVEL Level,
    _In_  LONG AtRate,
    _Out_writes_bytes_to_(BufferLength, *ReturnedLength) PVOID Buffer,
    _In_  ULONG BufferLength,
    _Out_ PULONG ReturnedLength
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;

    UNREFERENCED_PARAMETER(AtRate);

    if (InterlockedIncrement(&gCbTraceCnt) <= 120) SprdMarkVal(140, L"LastInfoLevel", (ULONG)Level);
    *ReturnedLength = 0;
    static ULONG qsCnt = 0;
    if (qsCnt < 4) {
        qsCnt++;
        SprdBattTrace("CB: QueryStatus\r\n");
    }
    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    switch (Level) {
    case BatteryInformation: {
        BATTERY_INFORMATION info;
        if (BufferLength < sizeof(info)) {
            *ReturnedLength = sizeof(info);
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(&info, sizeof(info));
        info.Capabilities        = BATTERY_SYSTEM_BATTERY;
        info.Technology          = 1; /* Secondary (rechargeable) */
        info.Chemistry[0]        = 'L';
        info.Chemistry[1]        = 'I';
        info.Chemistry[2]        = 'O';
        info.Chemistry[3]        = 'N';
        info.DesignedCapacity    = X6525_DESIGN_CAPACITY_MWH;
        info.FullChargedCapacity = X6525_FULL_CAPACITY_MWH;
        info.DefaultAlert1       = X6525_ALERT1_MWH;
        info.DefaultAlert2       = X6525_ALERT2_MWH;
        info.CriticalBias        = 0;
        info.CycleCount          = 0;
        RtlCopyMemory(Buffer, &info, sizeof(info));
        *ReturnedLength = sizeof(info);
        return STATUS_SUCCESS;
    }

    case BatteryGranularityInformation: {
        BATTERY_REPORTING_SCALE scale;
        if (BufferLength < sizeof(scale)) {
            *ReturnedLength = sizeof(scale);
            return STATUS_BUFFER_TOO_SMALL;
        }
        scale.Granularity = X6525_GRANULARITY_MWH;
        scale.Capacity    = X6525_FULL_CAPACITY_MWH;
        RtlCopyMemory(Buffer, &scale, sizeof(scale));
        *ReturnedLength = sizeof(scale);
        return STATUS_SUCCESS;
    }

    case BatteryEstimatedTime: {
        ULONG estSec = BATTERY_UNKNOWN_TIME;
        SPRD_BATT_SAMPLE sample;

        if (BufferLength < sizeof(ULONG)) {
            *ReturnedLength = sizeof(ULONG);
            return STATUS_BUFFER_TOO_SMALL;
        }

        ExAcquireFastMutex(&devExt->StateLock);
        sample = devExt->LastSample;
        ExReleaseFastMutex(&devExt->StateLock);

        if (sample.Valid && (sample.PowerState & BATTERY_DISCHARGING) != 0) {
            LONG rate = (AtRate < 0) ? -AtRate : ((sample.RateMw < 0) ? -sample.RateMw : 0);
            if (rate > 50) {
                ULONGLONG sec = ((ULONGLONG)sample.RemainingMwh * 3600ULL) / (ULONGLONG)rate;
                estSec = (sec > 0x00FFFFFFULL) ? 0x00FFFFFFU : (ULONG)sec;
            }
        }

        *(PULONG)Buffer = estSec;
        *ReturnedLength = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    case BatteryDeviceName:
        return SprdBattCopyWideString(L"X6525-LI-ION", Buffer, BufferLength, ReturnedLength);

    case BatteryManufactureName:
        return SprdBattCopyWideString(L"Infinix", Buffer, BufferLength, ReturnedLength);

    case BatteryUniqueID:
        return SprdBattCopyWideString(L"X6525-SC2730-FGU-0", Buffer, BufferLength, ReturnedLength);

    case BatterySerialNumber:
        return SprdBattCopyWideString(L"00000001", Buffer, BufferLength, ReturnedLength);

    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS
SprdBattSetInformation(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _In_ BATTERY_SET_INFORMATION_LEVEL Level,
    _In_opt_ PVOID Buffer
    )
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Buffer);

    if (InterlockedIncrement(&gCbTraceCnt) <= 120) SprdMarkVal(170, L"LastSetInfoLevel", (ULONG)Level);
    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    if (Level == BatteryCriticalBias) {
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS
SprdBattQueryStatus(
    _In_  PVOID Context,
    _In_  ULONG BatteryTag,
    _Out_ PBATTERY_STATUS BatteryStatus
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;
    SPRD_BATT_SAMPLE sample;

    if (InterlockedIncrement(&gCbTraceCnt) <= 120) SprdMark(150);
    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    if (!SprdBattSampleHardware(devExt, &sample)) {
        ExAcquireFastMutex(&devExt->StateLock);
        sample = devExt->LastSample;
        ExReleaseFastMutex(&devExt->StateLock);
    }

    if (sample.Valid) {
        BatteryStatus->PowerState = sample.PowerState;
        BatteryStatus->Capacity   = sample.RemainingMwh;
        BatteryStatus->Voltage    = sample.VoltageMv;
        BatteryStatus->Rate       = sample.RateMw;
    } else {
        BatteryStatus->PowerState = BATTERY_DISCHARGING;
        BatteryStatus->Capacity   = BATTERY_UNKNOWN_CAPACITY;
        BatteryStatus->Voltage    = BATTERY_UNKNOWN_VOLTAGE;
        BatteryStatus->Rate       = (LONG)BATTERY_UNKNOWN_RATE;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattSetStatusNotify(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _In_ PBATTERY_NOTIFY BatteryNotify
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;

    if (InterlockedIncrement(&gCbTraceCnt) <= 120) SprdMark(160);
    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    ExAcquireFastMutex(&devExt->StateLock);
    devExt->NotifySpec    = *BatteryNotify;
    devExt->NotifyEnabled = TRUE;
    ExReleaseFastMutex(&devExt->StateLock);

    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattDisableStatusNotify(
    _In_ PVOID Context
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;

    ExAcquireFastMutex(&devExt->StateLock);
    devExt->NotifyEnabled = FALSE;
    ExReleaseFastMutex(&devExt->StateLock);

    return STATUS_SUCCESS;
}


/* --------------------------------------------------------------------------
 * Persistent breadcrumbs: HKLM\...\Services\sprdbatt\Parameters
 *   TestStage  (one-shot, cleared to 0 before use so a crash can't boot-loop)
 *   LastStage / Progress (flushed to disk -> survive PANIC_STACK_SWITCH)
 *   PrevStage / PrevProgress (values from the previous, crashed session)
 * -------------------------------------------------------------------------- */

static HANDLE
SprdOpenParams(VOID)
{
    OBJECT_ATTRIBUTES oa;
    HANDLE h = NULL;
    ULONG disp = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || gParamsPath.Length == 0) {
        return NULL;
    }
    InitializeObjectAttributes(&oa, &gParamsPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&h, KEY_READ | KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp))) {
        return NULL;
    }
    return h;
}

static ULONG
SprdQueryDword(_In_ HANDLE h, _In_ PCWSTR Name, _In_ ULONG Default)
{
    UCHAR info[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION p = (PKEY_VALUE_PARTIAL_INFORMATION)info;
    UNICODE_STRING val;
    ULONG len = 0;

    RtlInitUnicodeString(&val, Name);
    if (NT_SUCCESS(ZwQueryValueKey(h, &val, KeyValuePartialInformation, info, sizeof(info), &len)) &&
        p->Type == REG_DWORD && p->DataLength == sizeof(ULONG)) {
        return *(PULONG)p->Data;
    }
    return Default;
}

static VOID
SprdSetDword(_In_ HANDLE h, _In_ PCWSTR Name, _In_ ULONG Value)
{
    UNICODE_STRING val;
    RtlInitUnicodeString(&val, Name);
    (VOID)ZwSetValueKey(h, &val, 0, REG_DWORD, &Value, sizeof(Value));
}

static VOID
SprdMark(_In_ ULONG Step)
{
    HANDLE h = SprdOpenParams();
    if (h != NULL) {
        SprdSetDword(h, L"Progress", Step);
        (VOID)ZwFlushKey(h);
        ZwClose(h);
    }
}

static VOID
SprdMarkVal(_In_ ULONG Step, _In_ PCWSTR Name, _In_ ULONG Val)
{
    HANDLE h = SprdOpenParams();
    if (h != NULL) {
        SprdSetDword(h, L"Progress", Step);
        SprdSetDword(h, Name, Val);
        (VOID)ZwFlushKey(h);
        ZwClose(h);
    }
}

static VOID
SprdSavePrevSession(VOID)
{
    HANDLE h = SprdOpenParams();
    if (h != NULL) {
        SprdSetDword(h, L"PrevStage",    SprdQueryDword(h, L"LastStage", 0xFFFFFFFFU));
        SprdSetDword(h, L"PrevProgress", SprdQueryDword(h, L"Progress",  0xFFFFFFFFU));
        (VOID)ZwFlushKey(h);
        ZwClose(h);
    }
}

static ULONG
SprdBeginSession(VOID)
{
    ULONG stage = 0;
    HANDLE h = SprdOpenParams();
    if (h != NULL) {
        stage = SprdQueryDword(h, L"TestStage", 0);
        InterlockedExchange(&gCbTraceCnt, 0);
        SprdSetDword(h, L"TestStage", 0);   /* one-shot */
        SprdSetDword(h, L"LastStage", stage);
        SprdSetDword(h, L"Progress", 10);
        (VOID)ZwFlushKey(h);
        ZwClose(h);
    }
    return stage;
}

/* --------------------------------------------------------------------------
 * Hardware Start / Stop helpers
 * -------------------------------------------------------------------------- */

static NTSTATUS
SprdBattStartDevice(
    _In_ PSPRD_BATT_EXT DevExt
    )
{
    PHYSICAL_ADDRESS pa;
    BATTERY_MINIPORT_INFO_V1_1 miniInfo;
    LARGE_INTEGER dueTime;
    SPRD_BATT_SAMPLE initSample;
    NTSTATUS status;
    ULONG stage;

    /*
     * TestStage (one-shot): 0 = do nothing, 1 = +map ADI, 2 = +ADI sample,
     * 3 = +BatteryClassInitializeDevice, 4 = +WMI register, 5 = full (+poll timer)
     */
    stage = SprdBeginSession();
    if (stage == 0) { SprdMark(11); return STATUS_SUCCESS; }

    SprdMark(20);
    pa.QuadPart = SPRD_ADI_PHYS_BASE;
    DevExt->AdiBase = (PUCHAR)MmMapIoSpaceEx(pa, SPRD_ADI_MMIO_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (DevExt->AdiBase == NULL) {
        SprdMark(29);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    SprdMark(21);
    if (stage == 1) return STATUS_SUCCESS;

    SprdMark(30);
    RtlZeroMemory(&initSample, sizeof(initSample));
    (VOID)SprdBattSampleHardware(DevExt, &initSample);
    {
        HANDLE h = SprdOpenParams();
        if (h != NULL) {
            SprdSetDword(h, L"SampleValid", initSample.Valid ? 1U : 0U);
            SprdSetDword(h, L"VoltMv", initSample.VoltageMv);
            SprdSetDword(h, L"CurMa", (ULONG)initSample.CurrentMa);
            SprdSetDword(h, L"Percent", initSample.Percent);
            SprdSetDword(h, L"Vbus", initSample.VbusPresent ? 1U : 0U);
            ZwClose(h);
        }
    }
    SprdMark(31);
    if (stage == 2) return STATUS_SUCCESS;

    RtlZeroMemory(&miniInfo, sizeof(miniInfo));
    miniInfo.MajorVersion        = BATTERY_CLASS_MAJOR_VERSION;
    miniInfo.MinorVersion        = BATTERY_CLASS_MINOR_VERSION_1;
    miniInfo.Context             = DevExt;
    miniInfo.QueryTag            = SprdBattQueryTag;
    miniInfo.QueryInformation    = SprdBattQueryInformation;
    miniInfo.SetInformation      = SprdBattSetInformation;
    miniInfo.QueryStatus         = SprdBattQueryStatus;
    miniInfo.SetStatusNotify     = SprdBattSetStatusNotify;
    miniInfo.DisableStatusNotify = SprdBattDisableStatusNotify;
    miniInfo.Pdo                 = DevExt->Pdo;
    miniInfo.DeviceName          = NULL;
    miniInfo.Fdo                 = DevExt->Fdo;

    SprdMark(40);
    KeWaitForSingleObject(&DevExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    status = BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&miniInfo, &DevExt->ClassHandle);
    KeReleaseMutex(&DevExt->ClassInitLock, FALSE);
    {
        HANDLE h = SprdOpenParams();
        if (h != NULL) { SprdSetDword(h, L"ClassInitStatus", (ULONG)status); ZwClose(h); }
    }
    if (!NT_SUCCESS(status)) {
        SprdMark(49);
        MmUnmapIoSpace(DevExt->AdiBase, SPRD_ADI_MMIO_SIZE);
        DevExt->AdiBase = NULL;
        return status;
    }
    SprdMark(41);
    if (stage == 3) return STATUS_SUCCESS;

    RtlZeroMemory(&DevExt->WmiLibContext, sizeof(DevExt->WmiLibContext));
    DevExt->WmiLibContext.GuidCount         = 0;
    DevExt->WmiLibContext.GuidList          = NULL;
    DevExt->WmiLibContext.QueryWmiRegInfo   = SprdBattQueryWmiRegInfo;
    DevExt->WmiLibContext.QueryWmiDataBlock = SprdBattQueryWmiDataBlock;
    SprdMark(50);
    if (NT_SUCCESS(IoWMIRegistrationControl(DevExt->Fdo, WMIREG_ACTION_REGISTER))) {
        DevExt->WmiRegistered = TRUE;
    }
    SprdMark(51);
    if (stage == 4) return STATUS_SUCCESS;

    SprdMark(60);
    InterlockedExchange(&DevExt->Stopping, 0);
    DevExt->PollWorkItem = IoAllocateWorkItem(DevExt->Fdo);
    if (DevExt->PollWorkItem != NULL) {
        dueTime.QuadPart = -(SPRD_BATT_POLL_INTERVAL_MS * 10000LL);
        KeSetTimerEx(&DevExt->PollTimer, dueTime, (LONG)SPRD_BATT_POLL_INTERVAL_MS, &DevExt->PollDpc);
    }
    SprdMark(61);
    return STATUS_SUCCESS;
}

static VOID
SprdBattStopDevice(
    _In_ PSPRD_BATT_EXT DevExt
    )
{
    InterlockedExchange(&DevExt->Stopping, 1);
    KeCancelTimer(&DevExt->PollTimer);
    KeFlushQueuedDpcs();

    KeWaitForSingleObject(
        &DevExt->WorkItemIdleEvent,
        Executive,
        KernelMode,
        FALSE,
        NULL
    );

    if (DevExt->PollWorkItem != NULL) {
        IoFreeWorkItem(DevExt->PollWorkItem);
        DevExt->PollWorkItem = NULL;
    }

    if (DevExt->WmiRegistered) {
        (VOID)IoWMIRegistrationControl(DevExt->Fdo, WMIREG_ACTION_DEREGISTER);
        DevExt->WmiRegistered = FALSE;
    }

    KeWaitForSingleObject(&DevExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    if (DevExt->ClassHandle != NULL) {
        BatteryClassUnload(DevExt->ClassHandle);
        DevExt->ClassHandle = NULL;
    }
    KeReleaseMutex(&DevExt->ClassInitLock, FALSE);

    if (DevExt->AdiBase != NULL) {
        MmUnmapIoSpace(DevExt->AdiBase, SPRD_ADI_MMIO_SIZE);
        DevExt->AdiBase = NULL;
    }
}

/* --------------------------------------------------------------------------
 * WDM IRP Dispatch & PnP
 * -------------------------------------------------------------------------- */

static NTSTATUS
SprdBattSyncComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_reads_opt_(_Inexpressible_("varies")) PVOID Context
    )
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    if (Context != NULL) {
        KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
SprdBattForwardSync(
    _In_ PSPRD_BATT_EXT DevExt,
    _In_ PIRP Irp
    )
{
    KEVENT event;
    NTSTATUS status;

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, SprdBattSyncComplete, &event, TRUE, TRUE, TRUE);

    status = IoCallDriver(DevExt->LowerDevice, Irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = Irp->IoStatus.Status;
    }
    return status;
}

static NTSTATUS
SprdBattCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    UNREFERENCED_PARAMETER(DeviceObject);
    if (InterlockedIncrement(&gCbTraceCnt) <= 120) {
        SprdMarkVal(100, L"LastCreateClose", (ULONG)irpSp->MajorFunction);
    }
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    ULONG ioctl = irpSp->Parameters.DeviceIoControl.IoControlCode;
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    LONG depth = InterlockedIncrement(&gDevCtlDepth);

    if (depth > 4) {
        SprdMarkVal(119, L"RecurseIoctl", ioctl);
        InterlockedDecrement(&gDevCtlDepth);
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    if (InterlockedIncrement(&gCbTraceCnt) <= 120) {
        SprdMarkVal(110, L"LastIoctl", ioctl);
    }
    KeWaitForSingleObject(&devExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    if (devExt->ClassHandle != NULL) {
        status = BatteryClassIoctl(devExt->ClassHandle, Irp);
    }
    KeReleaseMutex(&devExt->ClassInitLock, FALSE);
    if (InterlockedIncrement(&gCbTraceCnt) <= 120) {
        SprdMarkVal(111, L"LastIoctlStatus", (ULONG)status);
        SprdMarkVal(112, L"LastDoneIoctl", ioctl);
    }

    InterlockedDecrement(&gDevCtlDepth);

    if (status == STATUS_NOT_SUPPORTED) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    return status;
}

static NTSTATUS
SprdBattPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (irpSp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        SprdMark(3);
        status = SprdBattForwardSync(devExt, Irp);
        SprdMark(NT_SUCCESS(status) ? 4U : 9U);
        if (NT_SUCCESS(status)) {
            status = SprdBattStartDevice(devExt);
        }
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;

    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);

    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        SprdBattStopDevice(devExt);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);

    case IRP_MN_REMOVE_DEVICE:
        SprdBattStopDevice(devExt);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(devExt->LowerDevice, Irp);
        IoDetachDevice(devExt->LowerDevice);
        IoDeleteDevice(DeviceObject);
        return status;

    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);
    }
}

static NTSTATUS
SprdBattPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(devExt->LowerDevice, Irp);
}

static NTSTATUS
SprdBattQueryWmiRegInfo(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Out_ PULONG RegFlags,
    _Out_ PUNICODE_STRING InstanceName,
    _Out_ PUNICODE_STRING *RegistryPath,
    _Out_ PUNICODE_STRING MofResourceName,
    _Out_ PDEVICE_OBJECT *Pdo
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    UNREFERENCED_PARAMETER(InstanceName);
    UNREFERENCED_PARAMETER(MofResourceName);

    *RegFlags = WMIREG_FLAG_INSTANCE_PDO;
    *RegistryPath = &gRegPath;
    *Pdo = devExt->Pdo;
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattQueryWmiDataBlock(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ ULONG GuidIndex,
    _In_ ULONG InstanceIndex,
    _In_ ULONG InstanceCount,
    _Inout_ PULONG InstanceLengthArray,
    _In_ ULONG BufferAvail,
    _Out_writes_bytes_(BufferAvail) PUCHAR Buffer
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    NTSTATUS status = STATUS_WMI_GUID_NOT_FOUND;

    if (InstanceLengthArray == NULL) {
        return WmiCompleteRequest(DeviceObject, Irp, STATUS_BUFFER_TOO_SMALL, 0, IO_NO_INCREMENT);
    }

    if (devExt->ClassHandle != NULL) {
        status = BatteryClassQueryWmiDataBlock(
            devExt->ClassHandle,
            DeviceObject,
            Irp,
            GuidIndex,
            InstanceLengthArray,
            BufferAvail,
            Buffer
        );
    }

    if (status == STATUS_WMI_GUID_NOT_FOUND) {
        status = WmiCompleteRequest(DeviceObject, Irp, status, 0, IO_NO_INCREMENT);
    }

    UNREFERENCED_PARAMETER(InstanceIndex);
    UNREFERENCED_PARAMETER(InstanceCount);
    return status;
}

static NTSTATUS
SprdBattSystemControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    SYSCTL_IRP_DISPOSITION disposition = IrpForward;
    NTSTATUS status = STATUS_NOT_IMPLEMENTED;

    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    LONG depth = InterlockedIncrement(&gSysCtlDepth);
    if (depth > 4) {
        SprdMarkVal(129, L"RecurseWmiMinor", (ULONG)irpSp->MinorFunction);
        InterlockedDecrement(&gSysCtlDepth);
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);
    }
    if (InterlockedIncrement(&gCbTraceCnt) <= 120) {
        SprdMarkVal(120, L"LastWmiMinor", (ULONG)irpSp->MinorFunction);
    }
    KeWaitForSingleObject(&devExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    if (devExt->ClassHandle != NULL && devExt->WmiLibContext.QueryWmiRegInfo != NULL) {
        status = BatteryClassSystemControl(
            devExt->ClassHandle,
            &devExt->WmiLibContext,
            DeviceObject,
            Irp,
            &disposition
        );
    }
    KeReleaseMutex(&devExt->ClassInitLock, FALSE);
    if (InterlockedIncrement(&gCbTraceCnt) <= 120) {
        SprdMarkVal(121, L"LastWmiDisp", (ULONG)disposition);
    }
    InterlockedDecrement(&gSysCtlDepth);

    switch (disposition) {
    case IrpProcessed:
        return status;
    case IrpNotCompleted:
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    case IrpForward:
    case IrpNotWmi:
    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);
    }
}

NTSTATUS
SprdBattAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject
    )
{
    PDEVICE_OBJECT fdo = NULL;
    PSPRD_BATT_EXT devExt;
    NTSTATUS status;

    SprdBattTrace("A1: AddDevice enter\r\n");
    status = IoCreateDevice(
        DriverObject,
        sizeof(SPRD_BATT_EXT),
        NULL,
        FILE_DEVICE_BATTERY,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &fdo
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    devExt = (PSPRD_BATT_EXT)fdo->DeviceExtension;
    RtlZeroMemory(devExt, sizeof(*devExt));

    devExt->Fdo = fdo;
    devExt->Pdo = PhysicalDeviceObject;

    KeInitializeMutex(&devExt->ClassInitLock, 0);
    ExInitializeFastMutex(&devExt->AdiLock);
    ExInitializeFastMutex(&devExt->StateLock);
    KeInitializeTimer(&devExt->PollTimer);
    KeInitializeDpc(&devExt->PollDpc, SprdBattPollDpc, devExt);
    KeInitializeEvent(&devExt->WorkItemIdleEvent, NotificationEvent, TRUE);

    devExt->LowerDevice = IoAttachDeviceToDeviceStack(fdo, PhysicalDeviceObject);
    if (devExt->LowerDevice == NULL) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    SprdMark(2);
    return STATUS_SUCCESS;
}

VOID
SprdBattUnload(
    _In_ PDRIVER_OBJECT DriverObject
    )
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    gRegPath.Buffer        = gRegPathBuf;
    gRegPath.Length        = 0;
    gRegPath.MaximumLength = sizeof(gRegPathBuf);
    gParamsPath.Buffer        = gParamsPathBuf;
    gParamsPath.Length        = 0;
    gParamsPath.MaximumLength = sizeof(gParamsPathBuf);
    if (RegistryPath != NULL && RegistryPath->Length < sizeof(gRegPathBuf)) {
        static const WCHAR suffix[] = L"\\Parameters";
        RtlCopyMemory(gRegPathBuf, RegistryPath->Buffer, RegistryPath->Length);
        gRegPath.Length = RegistryPath->Length;
        if (RegistryPath->Length + sizeof(suffix) <= sizeof(gParamsPathBuf)) {
            RtlCopyMemory(gParamsPathBuf, RegistryPath->Buffer, RegistryPath->Length);
            RtlCopyMemory((PUCHAR)gParamsPathBuf + RegistryPath->Length, suffix, sizeof(suffix));
            gParamsPath.Length = (USHORT)(RegistryPath->Length + sizeof(suffix) - sizeof(WCHAR));
        }
    }

    DriverObject->DriverExtension->AddDevice       = SprdBattAddDevice;
    DriverObject->DriverUnload                     = SprdBattUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE]     = SprdBattCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]      = SprdBattCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]    = SprdBattCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = SprdBattDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP]        = SprdBattPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER]      = SprdBattPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = SprdBattSystemControl;

    SprdSavePrevSession();
    SprdMark(1);
    return STATUS_SUCCESS;
}
