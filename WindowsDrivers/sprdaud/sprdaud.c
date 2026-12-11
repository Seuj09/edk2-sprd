/*
 * sprdaud.c - Audio Step 2 hardware bring-up for UMS9230 (Infinix Smart 8 / X6525),
 * binding ACPI\SPRD0A03 (AUDI in DSDT).
 *
 * Builds on Kyros70/edk2_m5a's Step 1 AGDSP SIPC probe:
 *   1. Enables AON_APB MBOX_EB (0x64001004 BIT2) and ap_access_ena (0x6400114C 0x21).
 *   2. Consumes AGDSP_BOOT_OK (0xBEEE) from the 20-byte aud_smsg RX ring (0x94380900).
 *   3. Sends a live SND_VBC_DSP_IO_KCTL_GET (cmd=8, SND_KCTL_TYPE_REG) command to
 *      AGDSP over TX ring (0x94380400) + Hardware Mailbox Inbox (0x641C0000, target=5)
 *      and reads back the AGDSP reply + VBC register 0 value.
 *   4. Verifies SC2730 analog codec ID (0x1800/0x1804 = 0xB000/0x2730) via ADI
 *      and X6525 external speaker PA GPIO 113 (0x641B0000 bank 7 bit 1).
 *   5. If AGCP/AGDSP is awake, probes AGCP_AHB (0x56000000), MCDT (0x56490000),
 *      AGCP DMA (0x56580000), and Digital Audio Codec (0x56750000).
 *
 * Every diagnostic value is flushed immediately (ZwFlushKey) to HKLM\SOFTWARE\SprdAud.
 */
#include <ntddk.h>

#define LOG_KEY             L"\\Registry\\Machine\\SOFTWARE\\SprdAud"

/* Audio SIPC shared memory (from live X6525 DTB /audio-mem-mgr) */
#define AUD_SHM_PA          0x94380000ULL
#define AUD_SHM_MAP_SIZE    0x1000U
#define AUD_CMD_OFF         0x0000U   /* param_addr_p = 0x94380000 (size 0x400) */
#define AUD_TX_RING_OFF     0x0400U   /* 64 x 20-byte aud_smsg = 0x500 bytes */
#define AUD_RX_RING_OFF     0x0900U   /* 64 x 20-byte aud_smsg = 0x500 bytes */
#define AUD_RING_HDR_OFF    0x0E00U   /* tx_rd, tx_wr, rx_rd, rx_wr */
#define AUD_RING_SLOTS      64U

#define AGDSP_BOOT_OK       0xBEEEU
#define AMSG_CH_VBC_CTL     0U
#define SND_VBC_DSP_IO_KCTL_GET 8U
#define SND_KCTL_TYPE_REG   0U

/* AON_APB / PMU_APB / Hardware Mailbox (from live X6525 DTB) */
#define AON_APB_PA          0x64000000ULL
#define AON_APB_EB1_SET     0x1004U
#define AON_APB_MBOX_EB     0x00000004U
#define AON_APB_AUD_ACC     0x014CU
#define AON_APB_AUD_ACC_SET 0x114CU
#define AON_APB_AUD_ACC_VAL 0x00000021U  /* access_aud_en (BIT0) | ap_access_ena (BIT5) */

#define PMU_APB_PA          0x64020000ULL
#define PMU_AUD_PWR_STATUS  0x0544U      /* [12:8] sysstatus, [20:16] corestatus */
#define PMU_AUD_SLP_STATUS  0x0860U

#define MBOX_INBOX_PA       0x641C0000ULL
#define MBOX_OUTBOX_PA      0x641D0000ULL
#define MBOX_ID_REG         0x00U
#define MBOX_MSG_LOW_REG    0x04U
#define MBOX_MSG_HIGH_REG   0x08U
#define MBOX_TRIGGER_REG    0x0CU
#define MBOX_FIFO_STS1_REG  0x14U
#define MBOX_IRQ_STS_REG    0x18U
#define MBOX_TARGET_AGDSP   5U

/* SC2730 PMIC via ADI */
#define ADI_PA              0x64200000ULL
#define ADI_SLAVE_PHYS      0x64220000UL
#define REG_ADI_RD_CMD      0x28U
#define REG_ADI_RD_DATA     0x2CU
#define BIT_RD_BUSY         0x80000000UL
#define SC2730_CHIP_ID_LO   0x1800UL
#define SC2730_CHIP_ID_HI   0x1804UL
#define SC2730_ARM_MOD_EN   0x1808UL
#define SC2730_ARM_CLK_EN   0x180CUL
#define SC2730_AUD_CTRL0    0x1B94UL

/* AP GPIO controller (X6525 external speaker PA: pin 113 = bank 7, bit 1) */
#define AP_GPIO_PA          0x641B0000ULL
#define SPK_PA_BANK_OFF     (7U * 0x80U)
#define GPIO_DATA_OFF       0x00U
#define GPIO_DMSK_OFF       0x04U
#define GPIO_DIR_OFF        0x08U

/* AGCP audio subsystem bases (probed only after confirming AGCP is awake) */
#define AGCP_AHB_PA         0x56000000ULL
#define MCDT_PA             0x56490000ULL
#define AGCP_DMA_PA         0x56580000ULL
#define DIG_CODEC_PA        0x56750000ULL

#pragma pack(push, 1)
typedef struct _AUD_SMSG {
    USHORT Command;
    USHORT Channel;
    ULONG  Param0;
    ULONG  Param1;
    ULONG  Param2;
    ULONG  Param3;
} AUD_SMSG;

typedef struct _VBC_KCTL_REG {
    ULONG Reg;
    ULONG Mask;
    ULONG Value;
} VBC_KCTL_REG;
#pragma pack(pop)

typedef struct _AUD_EXT {
    PDEVICE_OBJECT Next;
    PKTHREAD       Thread;
    KEVENT         Stop;
    BOOLEAN        Running;
} AUD_EXT, *PAUD_EXT;

static VOID LogVal(PCWSTR Name, ULONG Val)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyPath, valName;
    HANDLE hKey = NULL;

    RtlInitUnicodeString(&keyPath, LOG_KEY);
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&valName, Name);
        ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Val, sizeof(Val));
        ZwFlushKey(hKey);
        ZwClose(hKey);
    }
}

static __inline ULONG Rd32(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(Base + Off));
}

static __inline VOID Wr32(PUCHAR Base, ULONG Off, ULONG Val)
{
    WRITE_REGISTER_ULONG((PULONG)(Base + Off), Val);
}

static BOOLEAN AdiRead(PUCHAR Adi, ULONG Reg, PULONG Out)
{
    ULONG i, v;
    Wr32(Adi, REG_ADI_RD_CMD, ADI_SLAVE_PHYS + Reg);
    KeMemoryBarrier();
    for (i = 0; i < 2000; i++) {
        v = Rd32(Adi, REG_ADI_RD_DATA);
        if ((v & BIT_RD_BUSY) == 0) {
            *Out = v & 0xFFFFU;
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static VOID ReadSmsgSlot(PUCHAR Shm, ULONG RingOff, ULONG SlotIdx, AUD_SMSG *Out)
{
    ULONG off = RingOff + (SlotIdx & (AUD_RING_SLOTS - 1)) * sizeof(AUD_SMSG);
    ULONG w0 = Rd32(Shm, off + 0);
    Out->Command = (USHORT)(w0 & 0xFFFFU);
    Out->Channel = (USHORT)(w0 >> 16);
    Out->Param0  = Rd32(Shm, off + 4);
    Out->Param1  = Rd32(Shm, off + 8);
    Out->Param2  = Rd32(Shm, off + 12);
    Out->Param3  = Rd32(Shm, off + 16);
}

static VOID WriteSmsgSlot(PUCHAR Shm, ULONG RingOff, ULONG SlotIdx, const AUD_SMSG *Msg)
{
    ULONG off = RingOff + (SlotIdx & (AUD_RING_SLOTS - 1)) * sizeof(AUD_SMSG);
    ULONG w0 = ((ULONG)Msg->Command) | (((ULONG)Msg->Channel) << 16);
    Wr32(Shm, off + 0,  w0);
    Wr32(Shm, off + 4,  Msg->Param0);
    Wr32(Shm, off + 8,  Msg->Param1);
    Wr32(Shm, off + 12, Msg->Param2);
    Wr32(Shm, off + 16, Msg->Param3);
    KeMemoryBarrier();
}

static VOID DrainOutbox(PUCHAR Outbox)
{
    ULONG i;
    for (i = 0; i < 16; i++) {
        ULONG sts = Rd32(Outbox, MBOX_FIFO_STS1_REG);
        ULONG wr = (sts >> 16) & 0xFFU;
        ULONG rd = (sts >> 24) & 0xFFU;
        if (wr == rd) break;
        (VOID)Rd32(Outbox, MBOX_MSG_LOW_REG);
        (VOID)Rd32(Outbox, MBOX_MSG_HIGH_REG);
        (VOID)Rd32(Outbox, MBOX_ID_REG);
        Wr32(Outbox, MBOX_TRIGGER_REG, 1);
        KeMemoryBarrier();
    }
}

static VOID ProbeAudioHardware(VOID)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR shm = NULL, aon = NULL, pmu = NULL, mboxIn = NULL, mboxOut = NULL, adi = NULL, gpio = NULL;
    ULONG pmuSt = 0xFFFFFFFFU, aonAcc = 0, txRd, txWr, rxRd, rxWr;
    ULONG val = 0, i;
    BOOLEAN dspReplied = FALSE;

    LogVal(L"Step2Version", 2);
    LogVal(L"Step", 1);

    pa.QuadPart = AUD_SHM_PA;
    shm = (PUCHAR)MmMapIoSpaceEx(pa, AUD_SHM_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = AON_APB_PA;
    aon = (PUCHAR)MmMapIoSpaceEx(pa, 0x2000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = PMU_APB_PA;
    pmu = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = MBOX_INBOX_PA;
    mboxIn = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = MBOX_OUTBOX_PA;
    mboxOut = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = ADI_PA;
    adi = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = AP_GPIO_PA;
    gpio = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);

    if (shm == NULL || aon == NULL || pmu == NULL || mboxIn == NULL || mboxOut == NULL) {
        LogVal(L"MapError", 1);
        goto cleanup;
    }

    /* 1. Enable Mailbox clock and AP access to AGCP/AGDSP */
    LogVal(L"Step", 2);
    Wr32(aon, AON_APB_EB1_SET, AON_APB_MBOX_EB);
    Wr32(aon, AON_APB_AUD_ACC_SET, AON_APB_AUD_ACC_VAL);
    KeStallExecutionProcessor(100);

    aonAcc = Rd32(aon, AON_APB_AUD_ACC);
    pmuSt  = Rd32(pmu, PMU_AUD_PWR_STATUS);
    LogVal(L"AonAudAcc", aonAcc);
    LogVal(L"PmuAudPwrStatus", pmuSt);
    LogVal(L"PmuAudSlpStatus", Rd32(pmu, PMU_AUD_SLP_STATUS));
    LogVal(L"MboxInSts1Init", Rd32(mboxIn, MBOX_FIFO_STS1_REG));
    LogVal(L"MboxOutSts1Init", Rd32(mboxOut, MBOX_FIFO_STS1_REG));

    /* 2. Consume initial AGDSP_BOOT_OK (0xBEEE) messages from RX ring */
    LogVal(L"Step", 3);
    txRd = Rd32(shm, AUD_RING_HDR_OFF + 0);
    txWr = Rd32(shm, AUD_RING_HDR_OFF + 4);
    rxRd = Rd32(shm, AUD_RING_HDR_OFF + 8);
    rxWr = Rd32(shm, AUD_RING_HDR_OFF + 12);
    LogVal(L"InitTxRd", txRd);
    LogVal(L"InitTxWr", txWr);
    LogVal(L"InitRxRd", rxRd);
    LogVal(L"InitRxWr", rxWr);

    while (rxRd != rxWr && (rxWr - rxRd) <= AUD_RING_SLOTS) {
        AUD_SMSG msg;
        ReadSmsgSlot(shm, AUD_RX_RING_OFF, rxRd, &msg);
        if (msg.Command == AGDSP_BOOT_OK && msg.Channel == AGDSP_BOOT_OK) {
            LogVal(L"BootOkSeen", 1);
        }
        LogVal(L"InitRxCmd", msg.Command);
        LogVal(L"InitRxCh", msg.Channel);
        LogVal(L"InitRxP0", msg.Param0);
        rxRd++;
        Wr32(shm, AUD_RING_HDR_OFF + 8, rxRd);
        KeMemoryBarrier();
    }
    DrainOutbox(mboxOut);

    /* 3. Send live SND_VBC_DSP_IO_KCTL_GET (read VBC reg 0) to AGDSP via Mailbox target 5 */
    LogVal(L"Step", 4);
    Wr32(shm, AUD_CMD_OFF + 0, 0x00000000U); /* reg = 0 */
    Wr32(shm, AUD_CMD_OFF + 4, 0xFFFFFFFFU); /* mask = 0xFFFFFFFF */
    Wr32(shm, AUD_CMD_OFF + 8, 0xDEADBEEFU); /* sentinel value */
    KeMemoryBarrier();

    {
        AUD_SMSG req;
        ULONG msgLo, msgHi;
        req.Command = SND_VBC_DSP_IO_KCTL_GET;
        req.Channel = AMSG_CH_VBC_CTL;
        req.Param0  = SND_KCTL_TYPE_REG;
        req.Param1  = 0xFFFFFFFFU;
        req.Param2  = (ULONG)AUD_SHM_PA; /* param_addr_p = 0x94380000 */
        req.Param3  = 0;

        txWr = Rd32(shm, AUD_RING_HDR_OFF + 4);
        WriteSmsgSlot(shm, AUD_TX_RING_OFF, txWr, &req);
        Wr32(shm, AUD_RING_HDR_OFF + 4, txWr + 1);
        KeMemoryBarrier();

        /* Ring hardware mailbox inbox -> target 5 (AGDSP) */
        msgLo = req.Param0;
        msgHi = (((ULONG)req.Command) << 16) | ((ULONG)req.Channel);
        Wr32(mboxIn, MBOX_MSG_LOW_REG, msgLo);
        Wr32(mboxIn, MBOX_MSG_HIGH_REG, msgHi);
        Wr32(mboxIn, MBOX_ID_REG, MBOX_TARGET_AGDSP);
        KeMemoryBarrier();
        Wr32(mboxIn, MBOX_TRIGGER_REG, 1);
        KeMemoryBarrier();
        LogVal(L"MboxSent", 1);
    }

    /* Poll RX ring for up to 1000 ms for AGDSP reply */
    for (i = 0; i < 1000; i++) {
        rxWr = Rd32(shm, AUD_RING_HDR_OFF + 12);
        if (rxWr != rxRd) {
            AUD_SMSG rep;
            ReadSmsgSlot(shm, AUD_RX_RING_OFF, rxRd, &rep);
            rxRd++;
            Wr32(shm, AUD_RING_HDR_OFF + 8, rxRd);
            DrainOutbox(mboxOut);
            LogVal(L"DspReplyOk", 1);
            LogVal(L"DspReplyCmd", rep.Command);
            LogVal(L"DspReplyCh", rep.Channel);
            LogVal(L"DspReplyP0", rep.Param0);
            LogVal(L"DspReplyP1", rep.Param1);
            LogVal(L"DspReplyP2", rep.Param2);
            LogVal(L"DspReplyP3", rep.Param3);
            LogVal(L"VbcReg0Val", Rd32(shm, AUD_CMD_OFF + 8));
            dspReplied = TRUE;
            break;
        }
        KeStallExecutionProcessor(1000);
    }
    if (!dspReplied) {
        LogVal(L"DspReplyOk", 0);
        LogVal(L"MboxInSts1After", Rd32(mboxIn, MBOX_FIFO_STS1_REG));
        LogVal(L"MboxOutSts1After", Rd32(mboxOut, MBOX_FIFO_STS1_REG));
    }
    LogVal(L"AfterTxRd", Rd32(shm, AUD_RING_HDR_OFF + 0));
    LogVal(L"AfterTxWr", Rd32(shm, AUD_RING_HDR_OFF + 4));
    LogVal(L"AfterRxRd", Rd32(shm, AUD_RING_HDR_OFF + 8));
    LogVal(L"AfterRxWr", Rd32(shm, AUD_RING_HDR_OFF + 12));

    /* 4. Verify SC2730 analog codec ID & audio clock registers via ADI */
    LogVal(L"Step", 5);
    if (adi != NULL) {
        if (AdiRead(adi, SC2730_CHIP_ID_LO, &val)) LogVal(L"Sc2730IdLo", val);
        if (AdiRead(adi, SC2730_CHIP_ID_HI, &val)) LogVal(L"Sc2730IdHi", val);
        if (AdiRead(adi, SC2730_ARM_MOD_EN, &val)) LogVal(L"Sc2730ModEn", val);
        if (AdiRead(adi, SC2730_ARM_CLK_EN, &val)) LogVal(L"Sc2730ClkEn", val);
        if (AdiRead(adi, SC2730_AUD_CTRL0,  &val)) LogVal(L"Sc2730AudCtrl0", val);
    }

    /* 5. Verify X6525 external speaker PA GPIO 113 (bank 7, bit 1) */
    LogVal(L"Step", 6);
    if (gpio != NULL) {
        LogVal(L"SpkGpioData", Rd32(gpio, SPK_PA_BANK_OFF + GPIO_DATA_OFF));
        LogVal(L"SpkGpioDmsk", Rd32(gpio, SPK_PA_BANK_OFF + GPIO_DMSK_OFF));
        LogVal(L"SpkGpioDir",  Rd32(gpio, SPK_PA_BANK_OFF + GPIO_DIR_OFF));
    }

    /* 6. Probe AGCP audio subsystem registers ONLY if AGCP is awake (sysstatus == 0 or DSP replied) */
    LogVal(L"Step", 7);
    if (dspReplied || ((pmuSt & 0x00001F00U) == 0 && (aonAcc & 0x20U) != 0)) {
        PUCHAR agcp = NULL, mcdt = NULL, dma = NULL, dig = NULL;
        pa.QuadPart = AGCP_AHB_PA;
        agcp = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = MCDT_PA;
        mcdt = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = AGCP_DMA_PA;
        dma  = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = DIG_CODEC_PA;
        dig  = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);

        if (agcp != NULL) {
            LogVal(L"AgcpAhbEb0", Rd32(agcp, 0x00));
            LogVal(L"AgcpAhbEb1", Rd32(agcp, 0x04));
            MmUnmapIoSpace(agcp, 0x1000);
        }
        if (mcdt != NULL) {
            LogVal(L"McdtDmaEn", Rd32(mcdt, 0xB0));
            LogVal(L"McdtFifoSt0", Rd32(mcdt, 0x134));
            MmUnmapIoSpace(mcdt, 0x1000);
        }
        if (dma != NULL) {
            LogVal(L"AgcpDmaChnEn", Rd32(dma, 0x1C));
            MmUnmapIoSpace(dma, 0x1000);
        }
        if (dig != NULL) {
            LogVal(L"DigCodecTopCtl", Rd32(dig, 0x00));
            MmUnmapIoSpace(dig, 0x1000);
        }
    }

    LogVal(L"Step", 8);
    LogVal(L"Done", 1);

cleanup:
    if (gpio    != NULL) MmUnmapIoSpace(gpio,    0x1000);
    if (adi     != NULL) MmUnmapIoSpace(adi,     0x1000);
    if (mboxOut != NULL) MmUnmapIoSpace(mboxOut, 0x1000);
    if (mboxIn  != NULL) MmUnmapIoSpace(mboxIn,  0x1000);
    if (pmu     != NULL) MmUnmapIoSpace(pmu,     0x1000);
    if (aon     != NULL) MmUnmapIoSpace(aon,     0x2000);
    if (shm     != NULL) MmUnmapIoSpace(shm,     AUD_SHM_MAP_SIZE);
}

static VOID Worker(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    ProbeAudioHardware();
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
        HANDLE Th = NULL;
        KeInitializeEvent(&Evt, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, SyncDone, &Evt, TRUE, TRUE, TRUE);
        S = IoCallDriver(E->Next, Irp);
        if (S == STATUS_PENDING) {
            KeWaitForSingleObject(&Evt, Executive, KernelMode, FALSE, NULL);
            S = Irp->IoStatus.Status;
        }
        if (NT_SUCCESS(S) && !E->Running) {
            E->Running = TRUE;
            KeResetEvent(&E->Stop);
            if (NT_SUCCESS(PsCreateSystemThread(&Th, THREAD_ALL_ACCESS, NULL, NULL, NULL, Worker, E))) {
                ObReferenceObjectByHandle(Th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&E->Thread, NULL);
                ZwClose(Th);
            }
            LogVal(L"Started", 1);
        }
        Irp->IoStatus.Status = S;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    }
    case IRP_MN_REMOVE_DEVICE:
        StopWorker(E);
        E->Running = FALSE;
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        S = IoCallDriver(E->Next, Irp);
        IoDetachDevice(E->Next);
        IoDeleteDevice(Dev);
        return S;
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(E->Next, Irp);
    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(E->Next, Irp);
    }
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
    NTSTATUS S = IoCreateDevice(Drv, sizeof(AUD_EXT), NULL, FILE_DEVICE_UNKNOWN,
                                FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(S)) return S;
    E = (PAUD_EXT)Fdo->DeviceExtension;
    RtlZeroMemory(E, sizeof(*E));
    KeInitializeEvent(&E->Stop, NotificationEvent, FALSE);
    E->Next = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (E->Next == NULL) {
        IoDeleteDevice(Fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID AudUnload(PDRIVER_OBJECT Drv)
{
    UNREFERENCED_PARAMETER(Drv);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    ULONG I;
    UNREFERENCED_PARAMETER(Reg);
    LogVal(L"DriverLoaded", 1);
    for (I = 0; I <= IRP_MJ_MAXIMUM_FUNCTION; I++) DrvObj->MajorFunction[I] = AudPass;
    DrvObj->MajorFunction[IRP_MJ_PNP] = AudPnp;
    DrvObj->MajorFunction[IRP_MJ_POWER] = AudPower;
    DrvObj->DriverExtension->AddDevice = AudAddDevice;
    DrvObj->DriverUnload = AudUnload;
    return STATUS_SUCCESS;
}
