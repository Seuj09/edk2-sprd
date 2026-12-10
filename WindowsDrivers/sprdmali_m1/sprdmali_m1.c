// SPDX-License-Identifier: GPL-2.0
/*
 * sprdmali_m1.c - Milestone M1 GPU bring-up probe for Unisoc UMS9230
 * Arm Mali-G57 (Valhall Gen 1, r0p1, GPU_ID 0x9091), binding ACPI\SPRD9091.
 *
 * Adapted from gahingwoo/wddm-mali-g52 (drivers/m1probe/m1probe.c) as a
 * self-contained WDM driver for Windows 11 ARM64.
 *
 * Sequence:
 *   1. Verify PD_GPU_TOP power domain (PMU_APB 0x64020000) and GPU APB clocks
 *      (AON_APB 0x64000000, GPU_APB 0x23000000) are active before touching any
 *      Mali register (prevents SError if the domain is off).
 *   2. Identify GPU_ID (expected 0x90910001) and feature/present registers.
 *   3. Soft-reset the GPU and power on L2, Tiler, and Shader core(s).
 *   4. Allocate 5 contiguous uncached pages (L0..L3 Mali LPAE page tables +
 *      job/target page), program AS0, and submit a WRITE_VALUE (Immediate 32)
 *      job on JS0 to write 0xC0FFEE42 to GPU_VA + 0x100.
 *   5. Log every register and step with ZwFlushKey to HKLM\SOFTWARE\SprdMaliM1.
 *      Result = 1 means the Mali-G57 GPU executed the job and wrote 0xC0FFEE42.
 */

#include <ntddk.h>

#define LOG_KEY_PATH              L"\\Registry\\Machine\\SOFTWARE\\SprdMaliM1"

/* UMS9230 (QogirL6) GPU power & clock registers (from live X6525 DTB) */
#define PMU_APB_PA                0x64020000ULL
#define PMU_PD_GPU_TOP_CFG        0x02C4U
#define PMU_PD_GPU_TOP_FORCE_SHDN 0x02000000U
#define PMU_PWR_STATUS            0x0500U
#define PMU_GPU_TOP_STATE_MASK    0x001F0000U

#define AON_APB_PA                0x64000000ULL
#define AON_APB_EB0               0x0000U
#define AON_APB_EB0_SET           0x1000U
#define AON_APB_GPU_EB            0x00000800U

#define GPU_APB_PA                0x23000000ULL
#define GPU_CORE_CLK_REG          0x0004U
#define GPU_MEM_CLK_REG           0x0008U
#define GPU_SYS_CLK_REG           0x000CU
#define GPU_CUR_ST_ST0_REG        0x002CU
#define GPU_CLK_GATE_EB           0x00000001U

/* Arm Mali Job Manager (JM) registers (Bifrost / Valhall Gen 1) */
#define GPU_ID                    0x000U
#define L2_FEATURES               0x004U
#define TILER_FEATURES            0x00CU
#define MEM_FEATURES              0x010U
#define MMU_FEATURES              0x014U
#define AS_PRESENT                0x018U
#define JS_PRESENT                0x01CU
#define GPU_INT_RAWSTAT           0x020U
#define GPU_INT_CLEAR             0x024U
#define GPU_CMD                   0x030U
#define GPU_CMD_SOFT_RESET        1U
#define GPU_IRQ_RESET_COMPLETED   0x100U

#define SHADER_PRESENT_LO         0x100U
#define TILER_PRESENT_LO          0x110U
#define L2_PRESENT_LO             0x120U
#define SHADER_READY_LO           0x140U
#define TILER_READY_LO            0x150U
#define L2_READY_LO               0x160U
#define SHADER_PWRON_LO           0x180U
#define TILER_PWRON_LO            0x190U
#define L2_PWRON_LO               0x1A0U
#define SHADER_PWRTRANS_LO        0x1C0U

#define JOB_INT_RAWSTAT           0x1000U
#define JOB_INT_CLEAR             0x1004U
#define JS0                       0x1800U
#define JS_STATUS                 0x0024U
#define JS_HEAD_NEXT_LO           0x0040U
#define JS_HEAD_NEXT_HI           0x0044U
#define JS_AFFINITY_NEXT_LO       0x0050U
#define JS_AFFINITY_NEXT_HI       0x0054U
#define JS_CONFIG_NEXT            0x0058U
#define JS_COMMAND_NEXT           0x0060U

#define MMU_INT_RAWSTAT           0x2000U
#define MMU_INT_CLEAR             0x2004U
#define AS0                       0x2400U
#define AS_TRANSTAB_LO            0x0000U
#define AS_TRANSTAB_HI            0x0004U
#define AS_MEMATTR_LO             0x0008U
#define AS_MEMATTR_HI             0x000CU
#define AS_COMMAND                0x0018U
#define AS_FAULTSTATUS            0x001CU
#define AS_STATUS                 0x0028U
#define AS_TRANSCFG_LO            0x0030U
#define AS_TRANSCFG_HI            0x0034U
#define AS_CMD_UPDATE             1U

/* AS 0, thread priority 8, clean+invalidate caches at start and end. */
#define JS_CONFIG                 ((8U << 16) | (3U << 8) | (3U << 12))

#define GPU_VA                    0x2000000ULL
#define TARGET_OFFSET             0x100U
#define MAGIC                     0xC0FFEE42U
#define NPAGES                    5U

enum {
    STEP_PMU = 1,
    STEP_ID,
    STEP_RESET,
    STEP_POWER,
    STEP_ALLOC,
    STEP_AS,
    STEP_JOB,
    STEP_DONE
};

typedef struct _MALI_M1_EXT {
    PDEVICE_OBJECT   LowerDevice;
    volatile ULONG  *Gpu;
    SIZE_T           GpuLength;
    BOOLEAN          Started;
} MALI_M1_EXT, *PMALI_M1_EXT;

#define RD(b, o)    READ_REGISTER_ULONG((PULONG)((PUCHAR)(b) + (o)))
#define WR(b, o, v) WRITE_REGISTER_ULONG((PULONG)((PUCHAR)(b) + (o)), (v))

static VOID LogDword(PCWSTR Name, ULONG Value)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyPath;
    UNICODE_STRING valName;
    HANDLE hKey = NULL;

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "sprdmali_m1: %ws = 0x%08x\n", Name, Value);

    RtlInitUnicodeString(&keyPath, LOG_KEY_PATH);
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&valName, Name);
        ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
        ZwFlushKey(hKey);
        ZwClose(hKey);
    }
}

static BOOLEAN PollReg(volatile ULONG *Base, ULONG Off, ULONG Mask, ULONG Want, ULONG MaxIters)
{
    ULONG i;
    for (i = 0; i < MaxIters; i++) {
        if ((RD(Base, Off) & Mask) == Want) {
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

static BOOLEAN WaitGpuTopOn(volatile ULONG *Pmu)
{
    ULONG stable = 0;
    ULONG i;
    for (i = 0; i < 400; i++) {
        if ((RD(Pmu, PMU_PWR_STATUS) & PMU_GPU_TOP_STATE_MASK) == 0) {
            if (++stable >= 5) {
                return TRUE;
            }
        } else {
            stable = 0;
            KeStallExecutionProcessor(50);
        }
    }
    return FALSE;
}

static BOOLEAN EnsureGpuPowerAndClocks(VOID)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *pmu = NULL;
    volatile ULONG *aon = NULL;
    volatile ULONG *gapb = NULL;
    ULONG topCfg, pwrSt, aonEb0, coreClk, memClk, sysClk;
    BOOLEAN ok = FALSE;

    pa.QuadPart = PMU_APB_PA;
    pmu = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = AON_APB_PA;
    aon = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x2000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = GPU_APB_PA;
    gapb = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);

    if (pmu == NULL || aon == NULL || gapb == NULL) {
        LogDword(L"PmuMapErr", 1);
        goto cleanup;
    }

    topCfg = RD(pmu, PMU_PD_GPU_TOP_CFG);
    pwrSt  = RD(pmu, PMU_PWR_STATUS);
    aonEb0 = RD(aon, AON_APB_EB0);
    LogDword(L"PmuTopCfgInit", topCfg);
    LogDword(L"PmuPwrStatusInit", pwrSt);
    LogDword(L"AonApbEb0Init", aonEb0);

    if ((topCfg & PMU_PD_GPU_TOP_FORCE_SHDN) != 0 || (pwrSt & PMU_GPU_TOP_STATE_MASK) != 0) {
        WR(pmu, PMU_PD_GPU_TOP_CFG, topCfg & ~PMU_PD_GPU_TOP_FORCE_SHDN);
        KeStallExecutionProcessor(100);
        if (!WaitGpuTopOn(pmu)) {
            LogDword(L"PmuPwrStatusFail", RD(pmu, PMU_PWR_STATUS));
            goto cleanup;
        }
    }

    if ((aonEb0 & AON_APB_GPU_EB) == 0) {
        WR(aon, AON_APB_EB0_SET, AON_APB_GPU_EB);
        KeStallExecutionProcessor(50);
    }

    aonEb0 = RD(aon, AON_APB_EB0);
    LogDword(L"AonApbEb0", aonEb0);
    if ((aonEb0 & AON_APB_GPU_EB) == 0) {
        goto cleanup;
    }

    coreClk = RD(gapb, GPU_CORE_CLK_REG);
    memClk  = RD(gapb, GPU_MEM_CLK_REG);
    sysClk  = RD(gapb, GPU_SYS_CLK_REG);
    if ((coreClk & GPU_CLK_GATE_EB) == 0) WR(gapb, GPU_CORE_CLK_REG, coreClk | GPU_CLK_GATE_EB);
    if ((memClk  & GPU_CLK_GATE_EB) == 0) WR(gapb, GPU_MEM_CLK_REG,  memClk  | GPU_CLK_GATE_EB);
    if ((sysClk  & GPU_CLK_GATE_EB) == 0) WR(gapb, GPU_SYS_CLK_REG,  sysClk  | GPU_CLK_GATE_EB);
    KeStallExecutionProcessor(200);

    coreClk = RD(gapb, GPU_CORE_CLK_REG);
    memClk  = RD(gapb, GPU_MEM_CLK_REG);
    sysClk  = RD(gapb, GPU_SYS_CLK_REG);
    pwrSt   = RD(pmu, PMU_PWR_STATUS);

    LogDword(L"GpuCoreClk", coreClk);
    LogDword(L"GpuMemClk", memClk);
    LogDword(L"GpuSysClk", sysClk);
    LogDword(L"GpuCurStSt0", RD(gapb, GPU_CUR_ST_ST0_REG));
    LogDword(L"PmuPwrStatus", pwrSt);

    if ((pwrSt & PMU_GPU_TOP_STATE_MASK) == 0 &&
        (coreClk & GPU_CLK_GATE_EB) != 0 &&
        (memClk  & GPU_CLK_GATE_EB) != 0 &&
        (sysClk  & GPU_CLK_GATE_EB) != 0) {
        ok = TRUE;
    }

cleanup:
    if (gapb != NULL) MmUnmapIoSpace((PVOID)gapb, 0x1000);
    if (aon  != NULL) MmUnmapIoSpace((PVOID)aon,  0x2000);
    if (pmu  != NULL) MmUnmapIoSpace((PVOID)pmu,  0x1000);
    return ok;
}

static VOID SubmitWriteValueJob(volatile ULONG *Gpu, volatile ULONG *Data, ULONG Cores, ULONG HeaderWord4)
{
    ULONG i;

    Data[0] = 0;
    Data[1] = 0;
    Data[2] = 0;
    Data[3] = 0;
    Data[4] = HeaderWord4;
    Data[TARGET_OFFSET / 4] = 0;
    KeMemoryBarrier();

    WR(Gpu, JOB_INT_CLEAR, 0xFFFFFFFFU);
    WR(Gpu, JS0 + JS_HEAD_NEXT_LO, (ULONG)GPU_VA);
    WR(Gpu, JS0 + JS_HEAD_NEXT_HI, (ULONG)(GPU_VA >> 32));
    WR(Gpu, JS0 + JS_AFFINITY_NEXT_LO, Cores);
    WR(Gpu, JS0 + JS_AFFINITY_NEXT_HI, 0);
    WR(Gpu, JS0 + JS_CONFIG_NEXT, JS_CONFIG);
    WR(Gpu, JS0 + JS_COMMAND_NEXT, 1U); /* START */

    for (i = 0; i < 50000 && !(RD(Gpu, JOB_INT_RAWSTAT) & 0x10001U); i++) {
        KeStallExecutionProcessor(10);
    }
}

static VOID RunM1(volatile ULONG *Gpu)
{
    PHYSICAL_ADDRESS low, high, skip;
    PUCHAR mem = NULL;
    ULONG gpuId, archMajor;
    ULONG l2Present, tilerPresent, shaderPresent;
    ULONG64 base, target;
    volatile ULONG64 *l0, *l1, *l2, *l3;
    volatile ULONG *data;
    ULONG hdr4, targetVal;

    LogDword(L"Result", 0);

    /* 1. Verify PD_GPU_TOP + clocks are live before touching 0x23100000. */
    LogDword(L"Step", STEP_PMU);
    if (!EnsureGpuPowerAndClocks()) {
        LogDword(L"Result", 0xE001U);
        return;
    }

    /* 2. Identify GPU. */
    LogDword(L"Step", STEP_ID);
    gpuId = RD(Gpu, GPU_ID);
    LogDword(L"GpuId", gpuId);
    LogDword(L"L2Features", RD(Gpu, L2_FEATURES));
    LogDword(L"TilerFeatures", RD(Gpu, TILER_FEATURES));
    LogDword(L"MemFeatures", RD(Gpu, MEM_FEATURES));
    LogDword(L"MmuFeatures", RD(Gpu, MMU_FEATURES));
    LogDword(L"AsPresent", RD(Gpu, AS_PRESENT));
    LogDword(L"JsPresent", RD(Gpu, JS_PRESENT));
    if (gpuId == 0 || gpuId == 0xFFFFFFFFU) {
        LogDword(L"Result", 0xE002U);
        return;
    }
    archMajor = (gpuId >> 28) & 0xFU;

    /* 3. Soft reset. */
    LogDword(L"Step", STEP_RESET);
    WR(Gpu, GPU_INT_CLEAR, 0xFFFFFFFFU);
    WR(Gpu, GPU_CMD, GPU_CMD_SOFT_RESET);
    if (!PollReg(Gpu, GPU_INT_RAWSTAT, GPU_IRQ_RESET_COMPLETED, GPU_IRQ_RESET_COMPLETED, 10000)) {
        LogDword(L"GpuIntRawResetFail", RD(Gpu, GPU_INT_RAWSTAT));
        LogDword(L"Result", 0xE003U);
        return;
    }
    WR(Gpu, GPU_INT_CLEAR, 0xFFFFFFFFU);

    /* 4. Power on L2, Tiler, and Shader core(s). */
    LogDword(L"Step", STEP_POWER);
    l2Present     = RD(Gpu, L2_PRESENT_LO);
    tilerPresent  = RD(Gpu, TILER_PRESENT_LO);
    shaderPresent = RD(Gpu, SHADER_PRESENT_LO);
    LogDword(L"L2Present", l2Present);
    LogDword(L"TilerPresent", tilerPresent);
    LogDword(L"ShaderPresent", shaderPresent);

    if (l2Present == 0) l2Present = 1;
    if (tilerPresent == 0) tilerPresent = 1;
    if (shaderPresent == 0) shaderPresent = 1;

    WR(Gpu, L2_PWRON_LO, l2Present);
    if (!PollReg(Gpu, L2_READY_LO, l2Present, l2Present, 10000)) {
        LogDword(L"L2Ready", RD(Gpu, L2_READY_LO));
        LogDword(L"Result", 0xE004U);
        return;
    }
    WR(Gpu, TILER_PWRON_LO, tilerPresent);
    WR(Gpu, SHADER_PWRON_LO, shaderPresent);
    if (!PollReg(Gpu, TILER_READY_LO, tilerPresent, tilerPresent, 10000) ||
        !PollReg(Gpu, SHADER_READY_LO, shaderPresent, shaderPresent, 10000) ||
        !PollReg(Gpu, SHADER_PWRTRANS_LO, shaderPresent, 0, 10000)) {
        LogDword(L"TilerReady", RD(Gpu, TILER_READY_LO));
        LogDword(L"ShaderReady", RD(Gpu, SHADER_READY_LO));
        LogDword(L"ShaderPwrTrans", RD(Gpu, SHADER_PWRTRANS_LO));
        LogDword(L"Result", 0xE005U);
        return;
    }
    LogDword(L"L2Ready", RD(Gpu, L2_READY_LO));
    LogDword(L"TilerReady", RD(Gpu, TILER_READY_LO));
    LogDword(L"ShaderReady", RD(Gpu, SHADER_READY_LO));

    /* 5. Allocate 5 uncached contiguous pages: 0..3 = L0..L3, 4 = job + target. */
    LogDword(L"Step", STEP_ALLOC);
    low.QuadPart  = 0;
    high.QuadPart = 0xFFFFFFFFFFULL; /* 40-bit PA */
    skip.QuadPart = 0;
    mem = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(
        NPAGES * PAGE_SIZE, low, high, skip, MmNonCached);
    if (mem == NULL) {
        LogDword(L"Result", 0xE006U);
        return;
    }
    RtlZeroMemory(mem, NPAGES * PAGE_SIZE);
    base = (ULONG64)MmGetPhysicalAddress(mem).QuadPart;
    LogDword(L"MemPhysLo", (ULONG)base);
    LogDword(L"MemPhysHi", (ULONG)(base >> 32));

    l0   = (volatile ULONG64 *)(mem + 0 * PAGE_SIZE);
    l1   = (volatile ULONG64 *)(mem + 1 * PAGE_SIZE);
    l2   = (volatile ULONG64 *)(mem + 2 * PAGE_SIZE);
    l3   = (volatile ULONG64 *)(mem + 3 * PAGE_SIZE);
    data = (volatile ULONG   *)(mem + 4 * PAGE_SIZE);

    /* Mali LPAE: tables type 3; leaves type 1 even at L3, RW (0xC0),
     * ATTRINDX 1 (0x4), outer shareable (0x200) -> 0x2C5. */
    l0[(GPU_VA >> 39) & 0x1FF] = (base + 1 * PAGE_SIZE) | 3ULL;
    l1[(GPU_VA >> 30) & 0x1FF] = (base + 2 * PAGE_SIZE) | 3ULL;
    l2[(GPU_VA >> 21) & 0x1FF] = (base + 3 * PAGE_SIZE) | 3ULL;
    l3[(GPU_VA >> 12) & 0x1FF] = (base + 4 * PAGE_SIZE) | 0x2C5ULL;

    /* WRITE_VALUE (Immediate 32) job payload at byte offset 32 (data[8..13]). */
    target   = GPU_VA + TARGET_OFFSET;
    data[8]  = (ULONG)target;
    data[9]  = (ULONG)(target >> 32);
    data[10] = 6U;      /* Immediate 32 */
    data[12] = MAGIC;   /* 0xC0FFEE42 */
    KeMemoryBarrier();

    /* 6. Program Address Space 0 (Mali LPAE legacy mode). */
    LogDword(L"Step", STEP_AS);
    WR(Gpu, MMU_INT_CLEAR, 0xFFFFFFFFU);
    WR(Gpu, AS0 + AS_TRANSTAB_LO, (ULONG)(base | 0x7ULL));
    WR(Gpu, AS0 + AS_TRANSTAB_HI, (ULONG)(base >> 32));
    WR(Gpu, AS0 + AS_MEMATTR_LO,  0x00888D88U);
    WR(Gpu, AS0 + AS_MEMATTR_HI,  0U);
    WR(Gpu, AS0 + AS_TRANSCFG_LO, 0U);
    WR(Gpu, AS0 + AS_TRANSCFG_HI, 0U);
    WR(Gpu, AS0 + AS_COMMAND,     AS_CMD_UPDATE);

    if (!PollReg(Gpu, AS0 + AS_STATUS, 1U, 0U, 10000)) {
        LogDword(L"As0StatusFail", RD(Gpu, AS0 + AS_STATUS));
        LogDword(L"Result", 0xE007U);
        MmFreeContiguousMemorySpecifyCache(mem, NPAGES * PAGE_SIZE, MmNonCached);
        return;
    }

    /* 7. Submit WRITE_VALUE job on JS0.
     * Valhall (arch >= 9) has no Is64b bit (bit 0 = 0); Bifrost sets bit 0 = 1. */
    LogDword(L"Step", STEP_JOB);
    hdr4 = (archMajor >= 9U) ? ((2U << 1) | (1U << 16))
                             : (1U | (2U << 1) | (1U << 16));
    SubmitWriteValueJob(Gpu, data, shaderPresent, hdr4);

    targetVal = data[TARGET_OFFSET / 4];
    if (targetVal != MAGIC && archMajor >= 9U) {
        /* One-shot fallback with Is64b bit set in case r0p1 requires it */
        LogDword(L"FirstAttemptException", data[0]);
        LogDword(L"FirstAttemptJobIntRaw", RD(Gpu, JOB_INT_RAWSTAT));
        SubmitWriteValueJob(Gpu, data, shaderPresent, hdr4 | 1U);
        targetVal = data[TARGET_OFFSET / 4];
    }

    LogDword(L"JobIntRaw",      RD(Gpu, JOB_INT_RAWSTAT));
    LogDword(L"Js0Status",      RD(Gpu, JS0 + JS_STATUS));
    LogDword(L"MmuIntRaw",      RD(Gpu, MMU_INT_RAWSTAT));
    LogDword(L"As0FaultStatus", RD(Gpu, AS0 + AS_FAULTSTATUS));
    LogDword(L"JobException",   data[0]);
    LogDword(L"Target",         targetVal);
    LogDword(L"Step",           STEP_DONE);
    LogDword(L"Result",         (targetVal == MAGIC) ? 1U : 2U);

    MmFreeContiguousMemorySpecifyCache(mem, NPAGES * PAGE_SIZE, MmNonCached);
}

static NTSTATUS SyncCompletion(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS MaliPnp(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PMALI_M1_EXT ext = (PMALI_M1_EXT)Dev->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        KEVENT evt;
        PCM_RESOURCE_LIST resList;
        KeInitializeEvent(&evt, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, SyncCompletion, &evt, TRUE, TRUE, TRUE);
        status = IoCallDriver(ext->LowerDevice, Irp);
        if (status == STATUS_PENDING) {
            KeWaitForSingleObject(&evt, Executive, KernelMode, FALSE, NULL);
            status = Irp->IoStatus.Status;
        }
        if (NT_SUCCESS(status)) {
            resList = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
            if (resList != NULL && resList->Count > 0) {
                PCM_PARTIAL_RESOURCE_LIST partial = &resList->List[0].PartialResourceList;
                ULONG i;
                for (i = 0; i < partial->Count; i++) {
                    PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &partial->PartialDescriptors[i];
                    if (d->Type == CmResourceTypeMemory && ext->Gpu == NULL) {
                        ext->GpuLength = d->u.Memory.Length;
                        ext->Gpu = (volatile ULONG *)MmMapIoSpaceEx(
                            d->u.Memory.Start, d->u.Memory.Length,
                            PAGE_READWRITE | PAGE_NOCACHE);
                    }
                }
            }
            if (ext->Gpu != NULL) {
                ext->Started = TRUE;
                RunM1(ext->Gpu);
            } else {
                LogDword(L"Result", 0xE000U);
                status = STATUS_DEVICE_CONFIGURATION_ERROR;
            }
        }
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }

    case IRP_MN_REMOVE_DEVICE:
        if (ext->Gpu != NULL) {
            MmUnmapIoSpace((PVOID)ext->Gpu, ext->GpuLength);
            ext->Gpu = NULL;
        }
        ext->Started = FALSE;
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(ext->LowerDevice, Irp);
        IoDetachDevice(ext->LowerDevice);
        IoDeleteDevice(Dev);
        return status;

    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(ext->LowerDevice, Irp);

    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(ext->LowerDevice, Irp);
    }
}

static NTSTATUS MaliPower(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PMALI_M1_EXT ext = (PMALI_M1_EXT)Dev->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(ext->LowerDevice, Irp);
}

static NTSTATUS MaliPassThrough(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PMALI_M1_EXT ext = (PMALI_M1_EXT)Dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

static NTSTATUS MaliAddDevice(PDRIVER_OBJECT Driver, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT fdo = NULL;
    PMALI_M1_EXT ext;
    NTSTATUS status;

    status = IoCreateDevice(Driver, sizeof(MALI_M1_EXT), NULL,
                            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &fdo);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ext = (PMALI_M1_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(MALI_M1_EXT));
    ext->LowerDevice = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (ext->LowerDevice == NULL) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    fdo->Flags |= DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID MaliUnload(PDRIVER_OBJECT Driver)
{
    UNREFERENCED_PARAMETER(Driver);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    ULONG i;
    UNREFERENCED_PARAMETER(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) {
        DriverObject->MajorFunction[i] = MaliPassThrough;
    }
    DriverObject->MajorFunction[IRP_MJ_PNP]   = MaliPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = MaliPower;
    DriverObject->DriverExtension->AddDevice  = MaliAddDevice;
    DriverObject->DriverUnload                = MaliUnload;

    return STATUS_SUCCESS;
}
