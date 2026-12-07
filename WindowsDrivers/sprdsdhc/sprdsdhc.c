/*
 * sprdsdhc.c - Spreadtrum/Unisoc UMS9230 SDHCI-R11 eMMC Storport Miniport
 *
 * Pure Windows ARM64 Storport hardware miniport matching ACPI\SPRD7140.
 * Supports PNPBus + Internal registration, explicit AP_APB/AON_APB clock enable,
 * 32-bit/64-bit ADMA2 with automatic SDHCI PIO fallback, and registry diagnostics.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "sprdsdhc.h"

/* ---------- Registry Diagnostics (PASSIVE_LEVEL only) ---------- */

static VOID DiagWrite(PCWSTR ValueName, ULONG Value)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    (VOID)RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"sprdsdhc\\Diag");
    (VOID)RtlWriteRegistryValue(
        RTL_REGISTRY_SERVICES,
        L"sprdsdhc\\Diag",
        ValueName,
        REG_DWORD,
        &Value,
        sizeof(Value)
        );
}

static VOID SprdEnableClocks(VOID)
{
    PHYSICAL_ADDRESS Pa;
    PUCHAR           Base;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;

    Pa.QuadPart = 0x20000000ULL; /* AP_APB */
    Base = (PUCHAR)MmMapIoSpaceEx(Pa, 0x2000UL, PAGE_READWRITE | PAGE_NOCACHE);
    if (Base != NULL) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(Base + 0x1000UL), (1UL << 25)); /* emmc_eb */
        MmUnmapIoSpace(Base, 0x2000UL);
    }

    Pa.QuadPart = 0x64000000ULL; /* AON_APB */
    Base = (PUCHAR)MmMapIoSpaceEx(Pa, 0x2000UL, PAGE_READWRITE | PAGE_NOCACHE);
    if (Base != NULL) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(Base + 0x113CUL), (1UL << 8) | (1UL << 9)); /* emmc 2x/1x */
        MmUnmapIoSpace(Base, 0x2000UL);
    }
    StorPortStallExecution(1000);
}

/* ---------- SDHCI MMIO Helpers ---------- */

static __forceinline UCHAR SdRead8(PSPRD_EMMC_EXT Dev, ULONG Off)
{
    return StorPortReadRegisterUchar(Dev, (PUCHAR)(Dev->SdhciBase + Off));
}

static __forceinline VOID SdWrite8(PSPRD_EMMC_EXT Dev, ULONG Off, UCHAR Val)
{
    StorPortWriteRegisterUchar(Dev, (PUCHAR)(Dev->SdhciBase + Off), Val);
}

static __forceinline USHORT SdRead16(PSPRD_EMMC_EXT Dev, ULONG Off)
{
    return StorPortReadRegisterUshort(Dev, (PUSHORT)(Dev->SdhciBase + Off));
}

static __forceinline VOID SdWrite16(PSPRD_EMMC_EXT Dev, ULONG Off, USHORT Val)
{
    StorPortWriteRegisterUshort(Dev, (PUSHORT)(Dev->SdhciBase + Off), Val);
}

static __forceinline ULONG SdRead32(PSPRD_EMMC_EXT Dev, ULONG Off)
{
    return StorPortReadRegisterUlong(Dev, (PULONG)(Dev->SdhciBase + Off));
}

static __forceinline VOID SdWrite32(PSPRD_EMMC_EXT Dev, ULONG Off, ULONG Val)
{
    StorPortWriteRegisterUlong(Dev, (PULONG)(Dev->SdhciBase + Off), Val);
}

static VOID StallMs(ULONG Ms)
{
    ULONG i;
    for (i = 0; i < Ms; i++) {
        StorPortStallExecution(1000);
    }
}

static VOID SprdZeroMemory(PVOID Ptr, ULONG Len)
{
    PUCHAR p = (PUCHAR)Ptr;
    ULONG  i;
    for (i = 0; i < Len; i++) {
        p[i] = 0;
    }
}

/* ---------- SDHCI-R11 Hardware Operations ---------- */

static BOOLEAN SprdSdhciReset(PSPRD_EMMC_EXT Dev, UCHAR Mask)
{
    ULONG Timeout;
    UCHAR Val;

    /* Preserve BIT(3) SDHCI_HW_RESET_CARD so eMMC is not held in hardware reset */
    Val = SdRead8(Dev, SDHCI_SOFTWARE_RESET);
    if (Val & SDHCI_HW_RESET_CARD) {
        Mask |= SDHCI_HW_RESET_CARD;
    }
    SdWrite8(Dev, SDHCI_SOFTWARE_RESET, Mask);

    for (Timeout = 0; Timeout < 100UL; Timeout++) {
        if ((SdRead8(Dev, SDHCI_SOFTWARE_RESET) & (Mask & (UCHAR)~SDHCI_HW_RESET_CARD)) == 0) {
            return TRUE;
        }
        StorPortStallExecution(1000);
    }
    return FALSE;
}

static ULONG CalcDiv(ULONG BaseClk, ULONG Clk)
{
    ULONG Div;
    if (BaseClk <= Clk * 2UL) return 0;
    Div = BaseClk / (Clk * 2UL);
    if ((BaseClk / Div) > (Clk * 2UL)) Div++;
    Div = (Div % 2UL) ? ((Div + 1UL) / 2UL) : (Div / 2UL);
    if (Div > SDHCI_SPRD_CLK_MAX_DIV) Div = SDHCI_SPRD_CLK_MAX_DIV;
    return Div;
}

static BOOLEAN SprdSdhciSetClock(PSPRD_EMMC_EXT Dev, ULONG Clock)
{
    ULONG  Div, Timeout, Val, Mask, DllDly;
    USHORT DivReg, Clk;

    SdWrite16(Dev, SDHCI_CLOCK_CONTROL, 0);
    if (Clock == 0) return TRUE;

    Div    = CalcDiv(EMMC_BASE_RATE, Clock);
    DivReg = (USHORT)(((Div & 0x300UL) >> 2) | ((Div & 0xFFUL) << 8));
    Clk    = (USHORT)(DivReg | SDHCI_CLOCK_INT_EN);
    SdWrite16(Dev, SDHCI_CLOCK_CONTROL, Clk);

    for (Timeout = 0; Timeout < 200UL; Timeout++) {
        Clk = SdRead16(Dev, SDHCI_CLOCK_CONTROL);
        if (Clk & SDHCI_CLOCK_INT_STABLE) break;
        StorPortStallExecution(1000);
    }
    if (Timeout >= 200UL) return FALSE;

    Clk |= SDHCI_CLOCK_CARD_EN;
    SdWrite16(Dev, SDHCI_CLOCK_CONTROL, Clk);

    Val  = SdRead32(Dev, SDHCI_SPRD_REG_BUSY_POSI);
    Mask = SDHCI_SPRD_BIT_OUTR_CLK_AUTO_EN | SDHCI_SPRD_BIT_INNR_CLK_AUTO_EN;
    if (Clock > 400000UL) Val |= Mask; else Val &= ~Mask;
    SdWrite32(Dev, SDHCI_SPRD_REG_BUSY_POSI, Val);

    DllDly = SdRead32(Dev, SDHCI_SPRD_REG_DLL_DLY_OFFSET);
    if (Clock <= 400000UL) DllDly |= (SDHCI_SPRD_BIT_CMD_DLY_INV | SDHCI_SPRD_BIT_POSRD_DLY_INV);
    else                   DllDly &= ~(SDHCI_SPRD_BIT_CMD_DLY_INV | SDHCI_SPRD_BIT_POSRD_DLY_INV);
    SdWrite32(Dev, SDHCI_SPRD_REG_DLL_DLY_OFFSET, DllDly);

    return TRUE;
}

static BOOLEAN WaitInhibitClear(PSPRD_EMMC_EXT Dev, ULONG Mask, ULONG TimeoutUs)
{
    ULONG Elapsed;
    for (Elapsed = 0; Elapsed < TimeoutUs; Elapsed += 10UL) {
        if ((SdRead32(Dev, SDHCI_PRESENT_STATE) & Mask) == 0) return TRUE;
        StorPortStallExecution(10);
    }
    return FALSE;
}

static VOID AdmaSetHostCtrl(PSPRD_EMMC_EXT Dev)
{
    UCHAR  HostCtrl  = SdRead8(Dev, SDHCI_HOST_CONTROL);
    USHORT HostCtrl2 = SdRead16(Dev, SDHCI_HOST_CONTROL2);

    HostCtrl &= (UCHAR)~SDHCI_CTRL_DMA_MASK;
    if (!Dev->UsePio) {
        if (Dev->UseAdma64) {
            HostCtrl  |= SDHCI_CTRL_ADMA2_64;
            HostCtrl2 |= (SDHCI_CTRL2_V4_MODE | SDHCI_CTRL2_64BIT_ADDR);
        } else {
            HostCtrl  |= SDHCI_CTRL_ADMA2_32;
            HostCtrl2 &= (USHORT)~(SDHCI_CTRL2_64BIT_ADDR | SDHCI_CTRL2_V4_MODE);
        }
    } else {
        HostCtrl2 &= (USHORT)~(SDHCI_CTRL2_64BIT_ADDR | SDHCI_CTRL2_V4_MODE);
    }
    SdWrite8(Dev, SDHCI_HOST_CONTROL, HostCtrl);
    SdWrite16(Dev, SDHCI_HOST_CONTROL2, HostCtrl2);
}

static VOID HostRestoreAfterReset(PSPRD_EMMC_EXT Dev)
{
    SdWrite32(Dev, SDHCI_INT_ENABLE, 0x03FF003BUL);
    SdWrite32(Dev, SDHCI_SIGNAL_ENABLE, 0);
    SdWrite8(Dev, SDHCI_TIMEOUT_CONTROL, 0x0E);
    AdmaSetHostCtrl(Dev);
}

static BOOLEAN SprdSdhciSendCmd(PSPRD_EMMC_EXT Dev, USHORT CmdIdx, ULONG Arg, USHORT RespType, ULONG *Resp)
{
    ULONG j, IntSts;

    if (!WaitInhibitClear(Dev, SDHCI_CMD_INHIBIT, 100000UL)) return FALSE;

    SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
    SdWrite32(Dev, SDHCI_ARGUMENT, Arg);
    SdWrite16(Dev, SDHCI_COMMAND, (USHORT)((CmdIdx << 8) | RespType));

    for (j = 0; j < 200000UL; j++) {
        IntSts = SdRead32(Dev, SDHCI_INT_STATUS);
        if (IntSts & SDHCI_INT_ERROR) {
            SdWrite32(Dev, SDHCI_INT_STATUS, IntSts);
            return FALSE;
        }
        if (IntSts & SDHCI_INT_CMD_COMPLETE) {
            SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_CMD_COMPLETE);
            break;
        }
        StorPortStallExecution(1);
    }
    if (j >= 200000UL) return FALSE;

    if (Resp != NULL) {
        if ((RespType & 0x03U) == 0x01U) {
            Resp[0] = SdRead32(Dev, SDHCI_RESPONSE0);
            Resp[1] = SdRead32(Dev, SDHCI_RESPONSE1);
            Resp[2] = SdRead32(Dev, SDHCI_RESPONSE2);
            Resp[3] = SdRead32(Dev, SDHCI_RESPONSE3);
        } else {
            Resp[0] = SdRead32(Dev, SDHCI_RESPONSE0);
        }
    }
    return TRUE;
}

static BOOLEAN AdmaBuildDesc(PSPRD_EMMC_EXT Dev, ULONGLONG BufPhys, ULONG XferSize)
{
    ULONG     Idx = 0;
    ULONG     Remaining = XferSize;
    ULONGLONG Addr = BufPhys;

    while (Remaining > 0 && Idx < ADMA2_MAX_DESC_COUNT) {
        ULONG Chunk = (Remaining >= 65536UL) ? 65536UL : Remaining;
        if (Dev->UseAdma64) {
            ADMA2_DESC_64 *D = (ADMA2_DESC_64 *)Dev->DmaArea->DescRaw;
            D[Idx].Attr      = ADMA2_ATTR_ACT_TRAN | ADMA2_ATTR_VALID;
            D[Idx].Length    = (USHORT)(Chunk & 0xFFFFUL);
            D[Idx].AddressLo = (ULONG)(Addr & 0xFFFFFFFFULL);
            D[Idx].AddressHi = (ULONG)(Addr >> 32);
            D[Idx].Reserved  = 0;
        } else {
            ADMA2_DESC_32 *D = (ADMA2_DESC_32 *)Dev->DmaArea->DescRaw;
            D[Idx].Attr      = ADMA2_ATTR_ACT_TRAN | ADMA2_ATTR_VALID;
            D[Idx].Length    = (USHORT)(Chunk & 0xFFFFUL);
            D[Idx].AddressLo = (ULONG)(Addr & 0xFFFFFFFFULL);
        }
        Addr      += Chunk;
        Remaining -= Chunk;
        Idx++;
    }
    if (Remaining > 0 || Idx == 0) return FALSE;

    if (Dev->UseAdma64) {
        ((ADMA2_DESC_64 *)Dev->DmaArea->DescRaw)[Idx - 1].Attr |= ADMA2_ATTR_END;
    } else {
        ((ADMA2_DESC_32 *)Dev->DmaArea->DescRaw)[Idx - 1].Attr |= ADMA2_ATTR_END;
    }
    MemoryBarrier();
    return TRUE;
}

static BOOLEAN EmmcSendDataCmdPio(PSPRD_EMMC_EXT Dev, USHORT CmdIdx, ULONG Arg, PUCHAR Buf, ULONG BlkCount, BOOLEAN IsRead)
{
    USHORT TransMode;
    ULONG  blk, w, j, IntSts;
    ULONG  RdyBit = IsRead ? SDHCI_INT_BUF_RD_READY : SDHCI_INT_BUF_WR_READY;

    if (!WaitInhibitClear(Dev, SDHCI_CMD_INHIBIT | SDHCI_DATA_INHIBIT, 200000UL)) return FALSE;

    SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
    SdWrite8(Dev, SDHCI_TIMEOUT_CONTROL, 0x0E);

    SdWrite32(Dev, SDHCI_32BIT_BLK_CNT, BlkCount);
    SdWrite16(Dev, SDHCI_BLOCK_SIZE, (USHORT)(EMMC_BLOCK_SIZE | (7U << 12)));

    TransMode = SDHCI_TRNS_BLK_CNT_EN;
    if (BlkCount > 1UL) TransMode |= (SDHCI_TRNS_MULTI | SDHCI_TRNS_AUTO_CMD12);
    if (IsRead)         TransMode |= SDHCI_TRNS_READ;
    SdWrite16(Dev, SDHCI_TRANSFER_MODE, TransMode);

    SdWrite32(Dev, SDHCI_ARGUMENT, Arg);
    SdWrite16(Dev, SDHCI_COMMAND, (USHORT)((CmdIdx << 8) | EMMC_CMD_R1 | SDHCI_CMD_DATA_PRESENT));

    for (blk = 0; blk < BlkCount; blk++) {
        for (j = 0; j < 500000UL; j++) {
            IntSts = SdRead32(Dev, SDHCI_INT_STATUS);
            if (IntSts & SDHCI_INT_ERROR) {
                SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
                SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
                SprdSdhciReset(Dev, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
                HostRestoreAfterReset(Dev);
                return FALSE;
            }
            if (IntSts & RdyBit) {
                SdWrite32(Dev, SDHCI_INT_STATUS, RdyBit);
                break;
            }
            StorPortStallExecution(1);
        }
        if (j >= 500000UL) {
            SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
            SprdSdhciReset(Dev, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
            HostRestoreAfterReset(Dev);
            return FALSE;
        }
        for (w = 0; w < (EMMC_BLOCK_SIZE / 4UL); w++) {
            PULONG p32 = (PULONG)(Buf + blk * EMMC_BLOCK_SIZE + w * 4UL);
            if (IsRead) *p32 = SdRead32(Dev, SDHCI_BUFFER);
            else        SdWrite32(Dev, SDHCI_BUFFER, *p32);
        }
    }

    for (j = 0; j < 500000UL; j++) {
        IntSts = SdRead32(Dev, SDHCI_INT_STATUS);
        if (IntSts & SDHCI_INT_ERROR) {
            SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
            SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
            SprdSdhciReset(Dev, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
            HostRestoreAfterReset(Dev);
            return FALSE;
        }
        if (IntSts & SDHCI_INT_XFER_COMPLETE) {
            SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
            SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
            return TRUE;
        }
        StorPortStallExecution(1);
    }

    SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
    SprdSdhciReset(Dev, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
    HostRestoreAfterReset(Dev);
    return FALSE;
}

static BOOLEAN EmmcSendDataCmdAdma(PSPRD_EMMC_EXT Dev, USHORT CmdIdx, ULONG Arg, ULONG BlkCount, BOOLEAN IsRead)
{
    ULONG  XferSize = BlkCount * EMMC_BLOCK_SIZE;
    USHORT TransMode;
    ULONG  j, IntSts;

    if (!WaitInhibitClear(Dev, SDHCI_CMD_INHIBIT | SDHCI_DATA_INHIBIT, 200000UL)) return FALSE;

    SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
    StorPortStallExecution(5);

    SdWrite8(Dev, SDHCI_TIMEOUT_CONTROL, 0x0E);
    AdmaSetHostCtrl(Dev);

    if (!AdmaBuildDesc(Dev, (ULONGLONG)Dev->BouncePhys.QuadPart, XferSize)) return FALSE;

    SdWrite32(Dev, SDHCI_ADMA_ADDRESS, Dev->DescPhys.LowPart);
    SdWrite32(Dev, SDHCI_ADMA_ADDRESS_HI, Dev->UseAdma64 ? (ULONG)Dev->DescPhys.HighPart : 0UL);

    SdWrite32(Dev, SDHCI_32BIT_BLK_CNT, BlkCount);
    SdWrite16(Dev, SDHCI_BLOCK_SIZE, (USHORT)(EMMC_BLOCK_SIZE | (7U << 12)));

    TransMode = SDHCI_TRNS_DMA_EN | SDHCI_TRNS_BLK_CNT_EN;
    if (BlkCount > 1UL) TransMode |= (SDHCI_TRNS_MULTI | SDHCI_TRNS_AUTO_CMD12);
    if (IsRead)         TransMode |= SDHCI_TRNS_READ;
    SdWrite16(Dev, SDHCI_TRANSFER_MODE, TransMode);

    SdWrite32(Dev, SDHCI_ARGUMENT, Arg);
    SdWrite16(Dev, SDHCI_COMMAND, (USHORT)((CmdIdx << 8) | EMMC_CMD_R1 | SDHCI_CMD_DATA_PRESENT));

    for (j = 0; j < 2000000UL; j++) {
        IntSts = SdRead32(Dev, SDHCI_INT_STATUS);
        if (IntSts & SDHCI_INT_ERROR) {
            DiagWrite(L"AdmaErrInt", IntSts);
            SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
            SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
            SprdSdhciReset(Dev, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
            HostRestoreAfterReset(Dev);
            return FALSE;
        }
        if (IntSts & SDHCI_INT_XFER_COMPLETE) {
            SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_ALL_MASK);
            SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
            MemoryBarrier();
            return TRUE;
        }
        if (IntSts & SDHCI_INT_DMA_INT) {
            SdWrite32(Dev, SDHCI_INT_STATUS, SDHCI_INT_DMA_INT);
        }
        StorPortStallExecution(1);
    }

    SdWrite16(Dev, SDHCI_TRANSFER_MODE, 0);
    SprdSdhciReset(Dev, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
    HostRestoreAfterReset(Dev);
    return FALSE;
}

static BOOLEAN EmmcSendDataCmd(PSPRD_EMMC_EXT Dev, USHORT CmdIdx, ULONG Arg, PUCHAR Buf, ULONG BlkCount, BOOLEAN IsRead)
{
    ULONG   Resp[4];
    BOOLEAN Ok;

    if (Dev->UsePio) {
        Ok = EmmcSendDataCmdPio(Dev, CmdIdx, Arg, Buf, BlkCount, IsRead);
    } else {
        Ok = EmmcSendDataCmdAdma(Dev, CmdIdx, Arg, BlkCount, IsRead);
    }
    if (Ok) return TRUE;

    (VOID)SprdSdhciSendCmd(Dev, 12, 0, EMMC_CMD_R1B, Resp);
    StallMs(2);
    if (SprdSdhciSendCmd(Dev, 13, Dev->Rca << 16, EMMC_CMD_R1, Resp)) {
        if (((Resp[0] >> 9) & 0xFUL) != 4UL) {
            (VOID)SprdSdhciSendCmd(Dev, 7, 0, EMMC_CMD_R1B, Resp);
            StallMs(1);
            (VOID)SprdSdhciSendCmd(Dev, 7, Dev->Rca << 16, EMMC_CMD_R1B, Resp);
            StallMs(5);
        }
    }

    if (Dev->UsePio) {
        return EmmcSendDataCmdPio(Dev, CmdIdx, Arg, Buf, BlkCount, IsRead);
    }
    return EmmcSendDataCmdAdma(Dev, CmdIdx, Arg, BlkCount, IsRead);
}

static BOOLEAN EmmcWaitReady(PSPRD_EMMC_EXT Dev)
{
    ULONG Resp[4], Timeout;
    for (Timeout = 0; Timeout < 1000UL; Timeout++) {
        if (!SprdSdhciSendCmd(Dev, 13, Dev->Rca << 16, EMMC_CMD_R1, Resp)) return FALSE;
        if ((Resp[0] & 0x1E00UL) == 0x0800UL) return TRUE;
        StallMs(1);
    }
    return FALSE;
}

static BOOLEAN EmmcSwitch(PSPRD_EMMC_EXT Dev, UCHAR Index, UCHAR Value)
{
    ULONG Resp[4];
    ULONG Arg = (EMMC_SWITCH_ACCESS_WRITE << 24) | ((ULONG)Index << 16) | ((ULONG)Value << 8);
    if (!SprdSdhciSendCmd(Dev, 6, Arg, EMMC_CMD_R1B, Resp)) return FALSE;
    StallMs(10);
    return EmmcWaitReady(Dev);
}

static BOOLEAN EmmcInitCardFull(PSPRD_EMMC_EXT Dev)
{
    ULONG  Resp[4], Timeout, SecCount, Val;
    PUCHAR ExtCsd;
    UCHAR  HostCtrl;

    SprdSdhciReset(Dev, SDHCI_RESET_ALL);

    Val = SdRead32(Dev, SDHCI_SPRD_REG_DEBOUNCE);
    Val |= (SDHCI_SPRD_BIT_DLL_BAK | SDHCI_SPRD_BIT_DLL_VAL);
    SdWrite32(Dev, SDHCI_SPRD_REG_DEBOUNCE, Val);

    SdWrite8(Dev, SDHCI_POWER_CONTROL, 0x0B);
    SdWrite8(Dev, SDHCI_TIMEOUT_CONTROL, 0x0E);
    SdWrite32(Dev, SDHCI_INT_ENABLE, 0x03FF003BUL);
    SdWrite32(Dev, SDHCI_SIGNAL_ENABLE, 0);
    AdmaSetHostCtrl(Dev);

    if (!SprdSdhciSetClock(Dev, 400000UL)) { DiagWrite(L"Stage", 50); return FALSE; }
    StallMs(10);

    (VOID)SprdSdhciSendCmd(Dev, 0, 0, EMMC_CMD_NONE, NULL);
    StallMs(2);

    for (Timeout = 0; Timeout < 1000UL; Timeout++) {
        if (SprdSdhciSendCmd(Dev, 1, EMMC_OCR_SECTOR | EMMC_OCR_VOLTAGE, EMMC_CMD_R3, Resp)) {
            if (Resp[0] & EMMC_OCR_BUSY) break;
        }
        StallMs(1);
    }
    if (Timeout >= 1000UL) { DiagWrite(L"Stage", 51); return FALSE; }
    DiagWrite(L"Stage", 5);

    if (!SprdSdhciSendCmd(Dev, 2, 0, EMMC_CMD_R2, Resp)) { DiagWrite(L"Stage", 52); return FALSE; }

    Dev->Rca = EMMC_RCA;
    if (!SprdSdhciSendCmd(Dev, 3, Dev->Rca << 16, EMMC_CMD_R1, Resp))  { DiagWrite(L"Stage", 53); return FALSE; }
    if (!SprdSdhciSendCmd(Dev, 9, Dev->Rca << 16, EMMC_CMD_R2, Resp))  { DiagWrite(L"Stage", 54); return FALSE; }
    if (!SprdSdhciSendCmd(Dev, 7, Dev->Rca << 16, EMMC_CMD_R1B, Resp)) { DiagWrite(L"Stage", 55); return FALSE; }
    StallMs(5);
    DiagWrite(L"Stage", 6);

    ExtCsd = Dev->UsePio ? Dev->ExtCsdBuf : Dev->DmaArea->Bounce;
    SprdZeroMemory(ExtCsd, EMMC_BLOCK_SIZE);

    if (!EmmcSendDataCmd(Dev, 8, 0, ExtCsd, 1, TRUE)) {
        if (!Dev->UsePio) {
            /* ADMA2 failed (e.g. non-coherent or >4GB quirk) -> fall back cleanly to PIO! */
            Dev->UsePio = TRUE;
            AdmaSetHostCtrl(Dev);
            ExtCsd = Dev->ExtCsdBuf;
            SprdZeroMemory(ExtCsd, EMMC_BLOCK_SIZE);
            if (!EmmcSendDataCmd(Dev, 8, 0, ExtCsd, 1, TRUE)) {
                DiagWrite(L"Stage", 56);
                return FALSE;
            }
        } else {
            DiagWrite(L"Stage", 56);
            return FALSE;
        }
    }

    SecCount = (ULONG)ExtCsd[EMMC_EXT_CSD_SEC_COUNT] |
               ((ULONG)ExtCsd[EMMC_EXT_CSD_SEC_COUNT + 1] << 8) |
               ((ULONG)ExtCsd[EMMC_EXT_CSD_SEC_COUNT + 2] << 16) |
               ((ULONG)ExtCsd[EMMC_EXT_CSD_SEC_COUNT + 3] << 24);
    DiagWrite(L"SecCount", SecCount);
    DiagWrite(L"UsePio", Dev->UsePio ? 1UL : 0UL);
    if (SecCount == 0) { DiagWrite(L"Stage", 57); return FALSE; }
    DiagWrite(L"Stage", 7);

    if (EmmcSwitch(Dev, EMMC_EXT_CSD_BUS_WIDTH, EMMC_BUS_WIDTH_8)) {
        HostCtrl = SdRead8(Dev, SDHCI_HOST_CONTROL);
        HostCtrl &= (UCHAR)~(SDHCI_CTRL_DMA_MASK | 0x02U);
        HostCtrl |= (UCHAR)0x20U;
        if (!Dev->UsePio) {
            HostCtrl |= (UCHAR)(Dev->UseAdma64 ? SDHCI_CTRL_ADMA2_64 : SDHCI_CTRL_ADMA2_32);
        }
        SdWrite8(Dev, SDHCI_HOST_CONTROL, HostCtrl);
    }
    if (EmmcSwitch(Dev, EMMC_EXT_CSD_HS_TIMING, EMMC_HS_TIMING_HS)) {
        (VOID)SprdSdhciSetClock(Dev, 52000000UL);
    }

    Dev->SectorCount = SecCount;
    Dev->CardReady   = TRUE;
    DiagWrite(L"Stage", 8);
    return TRUE;
}

static BOOLEAN EmmcTransfer(PSPRD_EMMC_EXT Dev, ULONGLONG Lba, ULONG BlkCount, PUCHAR Buf, BOOLEAN IsRead)
{
    ULONG  Done = 0;
    USHORT CmdSingle = IsRead ? 17 : 24;
    USHORT CmdMulti  = IsRead ? 18 : 25;

    if (!Dev->CardReady || (Lba + BlkCount) > (ULONGLONG)Dev->SectorCount) {
        return FALSE;
    }

    while (Done < BlkCount) {
        ULONG Chunk = BlkCount - Done;
        ULONG Bytes;
        if (Chunk > SPRD_BOUNCE_BLOCKS) Chunk = SPRD_BOUNCE_BLOCKS;
        Bytes = Chunk * EMMC_BLOCK_SIZE;

        if (Dev->UsePio) {
            if (!EmmcSendDataCmd(Dev, (Chunk > 1UL) ? CmdMulti : CmdSingle,
                                 (ULONG)(Lba + Done), Buf + (Done * EMMC_BLOCK_SIZE), Chunk, IsRead)) {
                return FALSE;
            }
        } else {
            if (!IsRead) {
                StorPortMoveMemory(Dev->DmaArea->Bounce, Buf + (Done * EMMC_BLOCK_SIZE), Bytes);
                MemoryBarrier();
            }
            if (!EmmcSendDataCmd(Dev, (Chunk > 1UL) ? CmdMulti : CmdSingle,
                                 (ULONG)(Lba + Done), Dev->DmaArea->Bounce, Chunk, IsRead)) {
                return FALSE;
            }
            if (IsRead) {
                StorPortMoveMemory(Buf + (Done * EMMC_BLOCK_SIZE), Dev->DmaArea->Bounce, Bytes);
            }
        }
        Done += Chunk;
    }
    return TRUE;
}

/* ---------- SCSI Command Execution ---------- */

static UCHAR HandleInquiry(PSPRD_EMMC_EXT Dev, PSCSI_REQUEST_BLOCK Srb)
{
    PUCHAR Cdb = Srb->Cdb;
    PUCHAR Buf = (PUCHAR)Srb->DataBuffer;
    ULONG  Len = Srb->DataTransferLength;

    UNREFERENCED_PARAMETER(Dev);
    if (Buf == NULL || Len == 0) return SRB_STATUS_DATA_OVERRUN;
    SprdZeroMemory(Buf, Len);

    if ((Cdb[1] & 0x01U) != 0) {
        UCHAR Page = Cdb[2];
        if (Page == 0x00U) {
            UCHAR P00[] = { 0x00, 0x00, 0x00, 0x03, 0x00, 0x80, 0x83 };
            ULONG Copy = (Len < sizeof(P00)) ? Len : sizeof(P00);
            StorPortMoveMemory(Buf, P00, Copy);
            Srb->DataTransferLength = Copy;
            return SRB_STATUS_SUCCESS;
        } else if (Page == 0x80U) {
            CHAR  Ser[] = "X6525EMMC0001";
            UCHAR P80[4 + 13];
            ULONG Copy;
            P80[0] = 0x00; P80[1] = 0x80; P80[2] = 0x00; P80[3] = 13;
            StorPortMoveMemory(&P80[4], Ser, 13);
            Copy = (Len < sizeof(P80)) ? Len : sizeof(P80);
            StorPortMoveMemory(Buf, P80, Copy);
            Srb->DataTransferLength = Copy;
            return SRB_STATUS_SUCCESS;
        } else if (Page == 0x83U) {
            CHAR  IdStr[] = "UNISOC  UMS9230-EMMC-000";
            UCHAR P83[4 + 4 + 24];
            ULONG Copy;
            P83[0] = 0x00; P83[1] = 0x83; P83[2] = 0x00; P83[3] = 4 + 24;
            P83[4] = 0x02; P83[5] = 0x01; P83[6] = 0x00; P83[7] = 24;
            StorPortMoveMemory(&P83[8], IdStr, 24);
            Copy = (Len < sizeof(P83)) ? Len : sizeof(P83);
            StorPortMoveMemory(Buf, P83, Copy);
            Srb->DataTransferLength = Copy;
            return SRB_STATUS_SUCCESS;
        }
        return SRB_STATUS_INVALID_REQUEST;
    }

    if (Len < 36UL) return SRB_STATUS_DATA_OVERRUN;
    Buf[0] = 0x00;
    Buf[1] = 0x00;
    Buf[2] = 0x06;
    Buf[3] = 0x02;
    Buf[4] = 31;
    StorPortMoveMemory(&Buf[8],  "UNISOC  ", 8);
    StorPortMoveMemory(&Buf[16], "UMS9230 eMMC    ", 16);
    StorPortMoveMemory(&Buf[32], "1.0 ", 4);
    Srb->DataTransferLength = 36UL;
    return SRB_STATUS_SUCCESS;
}

static UCHAR HandleScsiCmd(PSPRD_EMMC_EXT Dev, PSCSI_REQUEST_BLOCK Srb)
{
    PUCHAR Cdb = Srb->Cdb;
    PUCHAR Buf = (PUCHAR)Srb->DataBuffer;
    ULONG  Len = Srb->DataTransferLength;

    if (Srb->PathId != 0 || Srb->TargetId != 0 || Srb->Lun != 0) {
        return SRB_STATUS_SELECTION_TIMEOUT;
    }

    switch (Cdb[0]) {
        case SCSIOP_INQUIRY:
            return HandleInquiry(Dev, Srb);

        case SCSIOP_REPORT_LUNS:
            if (Buf == NULL || Len < 16UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[3] = 8;
            Srb->DataTransferLength = 16UL;
            return SRB_STATUS_SUCCESS;

        case SCSIOP_TEST_UNIT_READY:
        case SCSIOP_SYNCHRONIZE_CACHE:
        case SCSIOP_SYNCHRONIZE_CACHE16:
        case SCSIOP_VERIFY:
        case SCSIOP_VERIFY16:
        case SCSIOP_START_STOP_UNIT:
        case SCSIOP_MEDIUM_REMOVAL:
            return Dev->CardReady ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR;

        case SCSIOP_READ_CAPACITY: {
            ULONG LastLba = (Dev->SectorCount > 0) ? (Dev->SectorCount - 1UL) : 0UL;
            if (Buf == NULL || Len < 8UL) return SRB_STATUS_DATA_OVERRUN;
            Buf[0] = (UCHAR)(LastLba >> 24);
            Buf[1] = (UCHAR)(LastLba >> 16);
            Buf[2] = (UCHAR)(LastLba >> 8);
            Buf[3] = (UCHAR)(LastLba);
            Buf[4] = (UCHAR)(EMMC_BLOCK_SIZE >> 24);
            Buf[5] = (UCHAR)(EMMC_BLOCK_SIZE >> 16);
            Buf[6] = (UCHAR)(EMMC_BLOCK_SIZE >> 8);
            Buf[7] = (UCHAR)(EMMC_BLOCK_SIZE);
            Srb->DataTransferLength = 8UL;
            return SRB_STATUS_SUCCESS;
        }

        case SCSIOP_READ_CAPACITY16: {
            ULONGLONG LastLba = (Dev->SectorCount > 0) ? ((ULONGLONG)Dev->SectorCount - 1ULL) : 0ULL;
            if (Buf == NULL || Len < 12UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[0] = (UCHAR)(LastLba >> 56);
            Buf[1] = (UCHAR)(LastLba >> 48);
            Buf[2] = (UCHAR)(LastLba >> 40);
            Buf[3] = (UCHAR)(LastLba >> 32);
            Buf[4] = (UCHAR)(LastLba >> 24);
            Buf[5] = (UCHAR)(LastLba >> 16);
            Buf[6] = (UCHAR)(LastLba >> 8);
            Buf[7] = (UCHAR)(LastLba);
            Buf[8]  = (UCHAR)(EMMC_BLOCK_SIZE >> 24);
            Buf[9]  = (UCHAR)(EMMC_BLOCK_SIZE >> 16);
            Buf[10] = (UCHAR)(EMMC_BLOCK_SIZE >> 8);
            Buf[11] = (UCHAR)(EMMC_BLOCK_SIZE);
            Srb->DataTransferLength = (Len < 32UL) ? Len : 32UL;
            return SRB_STATUS_SUCCESS;
        }

        case SCSIOP_MODE_SENSE:
            if (Buf == NULL || Len < 4UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[0] = 3;
            Srb->DataTransferLength = 4UL;
            return SRB_STATUS_SUCCESS;

        case SCSIOP_MODE_SENSE10:
            if (Buf == NULL || Len < 8UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[1] = 6;
            Srb->DataTransferLength = 8UL;
            return SRB_STATUS_SUCCESS;

        case SCSIOP_READ:
        case SCSIOP_WRITE: {
            ULONG   Lba = ((ULONG)Cdb[2] << 24) | ((ULONG)Cdb[3] << 16) | ((ULONG)Cdb[4] << 8) | (ULONG)Cdb[5];
            ULONG   Cnt = ((ULONG)Cdb[7] << 8) | (ULONG)Cdb[8];
            BOOLEAN IsRead = (Cdb[0] == SCSIOP_READ);
            if (Cnt == 0) return SRB_STATUS_SUCCESS;
            if (Buf == NULL || Len < Cnt * EMMC_BLOCK_SIZE) return SRB_STATUS_DATA_OVERRUN;
            return EmmcTransfer(Dev, (ULONGLONG)Lba, Cnt, Buf, IsRead) ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR;
        }

        case SCSIOP_READ16:
        case SCSIOP_WRITE16: {
            ULONGLONG Lba = ((ULONGLONG)Cdb[2] << 56) | ((ULONGLONG)Cdb[3] << 48) |
                            ((ULONGLONG)Cdb[4] << 40) | ((ULONGLONG)Cdb[5] << 32) |
                            ((ULONGLONG)Cdb[6] << 24) | ((ULONGLONG)Cdb[7] << 16) |
                            ((ULONGLONG)Cdb[8] << 8)  | (ULONGLONG)Cdb[9];
            ULONG     Cnt = ((ULONG)Cdb[10] << 24) | ((ULONG)Cdb[11] << 16) |
                            ((ULONG)Cdb[12] << 8)  | (ULONG)Cdb[13];
            BOOLEAN   IsRead = (Cdb[0] == SCSIOP_READ16);
            if (Cnt == 0) return SRB_STATUS_SUCCESS;
            if (Buf == NULL || Len < Cnt * EMMC_BLOCK_SIZE) return SRB_STATUS_DATA_OVERRUN;
            return EmmcTransfer(Dev, Lba, Cnt, Buf, IsRead) ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR;
        }

        default:
            return SRB_STATUS_INVALID_REQUEST;
    }
}

/* ---------- Storport Miniport Callbacks (Virtual + Physical PNPBus) ---------- */

static PDRIVER_ADD_DEVICE gStorPortAddDevice = NULL;

static NTSTATUS SprdAddDeviceWrapper(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo)
{
    INTERFACE_TYPE BusType = InterfaceTypeUndefined;
    ULONG          RetLen  = 0;
    NTSTATUS       Status;

    if (NT_SUCCESS(IoGetDeviceProperty(Pdo, DevicePropertyLegacyBusType, sizeof(BusType), &BusType, &RetLen))) {
        DiagWrite(L"PdoBusType", (ULONG)BusType);
    } else {
        DiagWrite(L"PdoBusType", 0xFFFFFFFFUL);
    }

    Status = gStorPortAddDevice(DriverObject, Pdo);
    DiagWrite(L"AddStatus", (ULONG)Status);
    return Status;
}

static ULONG SprdFindAdapterCommon(
    PVOID                           DeviceExtension,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    PBOOLEAN                        Again,
    BOOLEAN                         IsVirtual
    )
{
    PSPRD_EMMC_EXT   Dev = (PSPRD_EMMC_EXT)DeviceExtension;
    PHYSICAL_ADDRESS Pa, LowAddr, HighAddr, BoundAddr;

    if (Again != NULL) *Again = FALSE;

    SprdZeroMemory(Dev, sizeof(*Dev));
    KeInitializeSpinLock(&Dev->IoLock);
    DiagWrite(L"Stage", 2);
    DiagWrite(L"IsVirtual", IsVirtual ? 1UL : 0UL);

    ConfigInfo->VirtualDevice               = IsVirtual;
    ConfigInfo->MaximumTransferLength       = SPRD_BOUNCE_SIZE;
    ConfigInfo->NumberOfPhysicalBreaks      = 64;
    ConfigInfo->NumberOfBuses               = 1;
    ConfigInfo->MaximumNumberOfTargets      = 1;
    ConfigInfo->MaximumNumberOfLogicalUnits = 1;
    ConfigInfo->InitiatorBusId[0]           = (CCHAR)0xFF;
    ConfigInfo->ScatterGather               = TRUE;
    ConfigInfo->Master                      = TRUE;
    ConfigInfo->CachesData                  = FALSE;
    ConfigInfo->Dma32BitAddresses           = TRUE;
    ConfigInfo->Dma64BitAddresses           = SCSI_DMA64_MINIPORT_FULL64BIT_SUPPORTED;
    ConfigInfo->MapBuffers                  = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    ConfigInfo->SynchronizationModel        = StorSynchronizeFullDuplex;
    ConfigInfo->SrbType                     = SRB_TYPE_SCSI_REQUEST_BLOCK;
    ConfigInfo->WmiDataProvider             = FALSE;
    ConfigInfo->MaxIOsPerLun                = 1;
    ConfigInfo->MaxNumberOfIO               = 1;

    SprdEnableClocks();

    Pa.QuadPart = 0x201D0000ULL; /* UMS9230 SDIO3/eMMC */
    Dev->SdhciBase = (PUCHAR)MmMapIoSpaceEx(Pa, 0x1000UL, PAGE_READWRITE | PAGE_NOCACHE);
    if (Dev->SdhciBase == NULL) {
        DiagWrite(L"Stage", 30);
        return SP_RETURN_ERROR;
    }
    DiagWrite(L"Stage", 3);

    LowAddr.QuadPart   = 0ULL;
    HighAddr.QuadPart  = 0xFFFFFFFFULL; /* Strictly < 4 GiB for verified 32-bit ADMA2 */
    BoundAddr.QuadPart = 0ULL;
    Dev->DmaArea = (PSPRD_DMA_AREA)MmAllocateContiguousMemorySpecifyCache(
        sizeof(SPRD_DMA_AREA), LowAddr, HighAddr, BoundAddr, MmNonCached
        );
    if (Dev->DmaArea == NULL) {
        Dev->UsePio = TRUE;
        DiagWrite(L"Stage", 40);
    } else {
        SprdZeroMemory(Dev->DmaArea, sizeof(SPRD_DMA_AREA));
        Dev->DescPhys   = MmGetPhysicalAddress(Dev->DmaArea->DescRaw);
        Dev->BouncePhys = MmGetPhysicalAddress(Dev->DmaArea->Bounce);
        Dev->UseAdma64  = (Dev->DescPhys.HighPart != 0 || Dev->BouncePhys.HighPart != 0);
        Dev->UsePio     = FALSE;
        DiagWrite(L"PhysHi", (ULONG)Dev->BouncePhys.HighPart);
        DiagWrite(L"UseAdma64", Dev->UseAdma64 ? 1UL : 0UL);
        DiagWrite(L"Stage", 4);
    }

    if (!EmmcInitCardFull(Dev)) {
        return SP_RETURN_ERROR;
    }

    DiagWrite(L"FoundRet", 1);
    return SP_RETURN_FOUND;
}

static ULONG SprdHwFindAdapterVirt(
    PVOID                           DeviceExtension,
    PVOID                           HwContext,
    PVOID                           BusInformation,
    PVOID                           LowerDevice,
    PCHAR                           ArgumentString,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    PBOOLEAN                        Again
    )
{
    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(LowerDevice);
    UNREFERENCED_PARAMETER(ArgumentString);
    return SprdFindAdapterCommon(DeviceExtension, ConfigInfo, Again, TRUE);
}

static ULONG SprdHwFindAdapterPhys(
    PVOID                           DeviceExtension,
    PVOID                           HwContext,
    PVOID                           BusInformation,
    PCHAR                           ArgumentString,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    PBOOLEAN                        Again
    )
{
    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ArgumentString);
    return SprdFindAdapterCommon(DeviceExtension, ConfigInfo, Again, FALSE);
}

static BOOLEAN SprdHwInterrupt(PVOID DeviceExtension)
{
    UNREFERENCED_PARAMETER(DeviceExtension);
    return FALSE;
}

static BOOLEAN SprdHwInitialize(PVOID DeviceExtension)
{
    PSPRD_EMMC_EXT Dev = (PSPRD_EMMC_EXT)DeviceExtension;
    DiagWrite(L"Stage", 9);
    return Dev->CardReady;
}

static BOOLEAN SprdHwStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb)
{
    PSPRD_EMMC_EXT Dev = (PSPRD_EMMC_EXT)DeviceExtension;
    UCHAR          SrbStatus = SRB_STATUS_SUCCESS;
    KIRQL          OldIrql;

    KeAcquireSpinLock(&Dev->IoLock, &OldIrql);
    switch (Srb->Function) {
        case SRB_FUNCTION_EXECUTE_SCSI:
            SrbStatus = HandleScsiCmd(Dev, Srb);
            break;

        case SRB_FUNCTION_FLUSH:
        case SRB_FUNCTION_SHUTDOWN:
        case SRB_FUNCTION_PNP:
        case SRB_FUNCTION_POWER:
        case SRB_FUNCTION_RESET_BUS:
        case SRB_FUNCTION_RESET_DEVICE:
        case SRB_FUNCTION_RESET_LOGICAL_UNIT:
        case SRB_FUNCTION_WMI:
            SrbStatus = SRB_STATUS_SUCCESS;
            break;

        default:
            SrbStatus = SRB_STATUS_INVALID_REQUEST;
            break;
    }
    KeReleaseSpinLock(&Dev->IoLock, OldIrql);

    Srb->SrbStatus = SrbStatus;
    StorPortNotification(RequestComplete, Dev, Srb);
    return TRUE;
}

static BOOLEAN SprdHwResetBus(PVOID DeviceExtension, ULONG PathId)
{
    PSPRD_EMMC_EXT Dev = (PSPRD_EMMC_EXT)DeviceExtension;
    KIRQL          OldIrql;

    UNREFERENCED_PARAMETER(PathId);
    KeAcquireSpinLock(&Dev->IoLock, &OldIrql);
    SprdSdhciReset(Dev, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
    HostRestoreAfterReset(Dev);
    KeReleaseSpinLock(&Dev->IoLock, OldIrql);
    return TRUE;
}

static VOID SprdHwFreeAdapterResources(PVOID DeviceExtension)
{
    PSPRD_EMMC_EXT Dev = (PSPRD_EMMC_EXT)DeviceExtension;
    if (Dev->DmaArea != NULL) {
        MmFreeContiguousMemorySpecifyCache(Dev->DmaArea, sizeof(SPRD_DMA_AREA), MmNonCached);
        Dev->DmaArea = NULL;
    }
    if (Dev->SdhciBase != NULL) {
        MmUnmapIoSpace(Dev->SdhciBase, 0x1000UL);
        Dev->SdhciBase = NULL;
    }
}

static VOID SprdHwProcessServiceRequest(PVOID DeviceExtension, PVOID Irp)
{
    PIRP pIrp = (PIRP)Irp;
    pIrp->IoStatus.Status      = STATUS_NOT_SUPPORTED;
    pIrp->IoStatus.Information = 0;
    StorPortCompleteServiceIrp(DeviceExtension, Irp);
}

static VOID SprdHwCompleteServiceIrp(PVOID DeviceExtension)
{
    UNREFERENCED_PARAMETER(DeviceExtension);
}

static SCSI_ADAPTER_CONTROL_STATUS SprdHwAdapterControl(
    PVOID                     DeviceExtension,
    SCSI_ADAPTER_CONTROL_TYPE ControlType,
    PVOID                     Parameters
    )
{
    PSPRD_EMMC_EXT Dev = (PSPRD_EMMC_EXT)DeviceExtension;

    switch (ControlType) {
        case ScsiQuerySupportedControlTypes: {
            PSCSI_SUPPORTED_CONTROL_TYPE_LIST List = (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)Parameters;
            if (List->MaxControlType > ScsiQuerySupportedControlTypes) List->SupportedTypeList[ScsiQuerySupportedControlTypes] = TRUE;
            if (List->MaxControlType > ScsiStopAdapter)                List->SupportedTypeList[ScsiStopAdapter]                = TRUE;
            if (List->MaxControlType > ScsiRestartAdapter)             List->SupportedTypeList[ScsiRestartAdapter]             = TRUE;
            return ScsiAdapterControlSuccess;
        }
        case ScsiStopAdapter:
            if (Dev->SdhciBase != NULL) {
                SdWrite32(Dev, SDHCI_SIGNAL_ENABLE, 0);
                SdWrite32(Dev, SDHCI_INT_ENABLE, 0);
            }
            return ScsiAdapterControlSuccess;
        case ScsiRestartAdapter:
            (VOID)EmmcInitCardFull(Dev);
            return ScsiAdapterControlSuccess;
        default:
            return ScsiAdapterControlUnsuccessful;
    }
}

ULONG DriverEntry(PVOID DriverObject, PVOID RegistryPath)
{
    VIRTUAL_HW_INITIALIZATION_DATA VirtInit;
    HW_INITIALIZATION_DATA         PhysInit;
    ULONG                          Status = (ULONG)STATUS_UNSUCCESSFUL;
    PDRIVER_OBJECT                 DrvObj = (PDRIVER_OBJECT)DriverObject;

    DiagWrite(L"Stage", 1);

    /* 1. Try Virtual Storport on ACPIBus (0x11, exact PdoBusType of ACPI\SPRD7140) */
    SprdZeroMemory(&VirtInit, sizeof(VirtInit));
    VirtInit.HwInitializationDataSize = (ULONG)sizeof(VIRTUAL_HW_INITIALIZATION_DATA);
    VirtInit.AdapterInterfaceType     = (INTERFACE_TYPE)0x11; /* ACPIBus */
    VirtInit.HwInitialize             = SprdHwInitialize;
    VirtInit.HwStartIo                = SprdHwStartIo;
    VirtInit.HwFindAdapter            = SprdHwFindAdapterVirt;
    VirtInit.HwResetBus               = SprdHwResetBus;
    VirtInit.HwAdapterControl         = SprdHwAdapterControl;
    VirtInit.HwFreeAdapterResources   = SprdHwFreeAdapterResources;
    VirtInit.HwProcessServiceRequest  = SprdHwProcessServiceRequest;
    VirtInit.HwCompleteServiceIrp     = SprdHwCompleteServiceIrp;
    VirtInit.DeviceExtensionSize      = sizeof(SPRD_EMMC_EXT);
    VirtInit.NumberOfAccessRanges     = 0;
    VirtInit.MapBuffers               = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    VirtInit.TaggedQueuing            = TRUE;
    VirtInit.AutoRequestSense         = TRUE;
    VirtInit.MultipleRequestPerLu     = TRUE;
    VirtInit.ReceiveEvent             = FALSE;

    Status = StorPortInitialize(DriverObject, RegistryPath, (PHW_INITIALIZATION_DATA)&VirtInit, NULL);
    DiagWrite(L"VirtAcpiStatus", Status);

    /* 2. If Virtual Storport rejects ACPIBus, register Physical Storport on ACPIBus (0x11) */
    if (Status != 0) {
        SprdZeroMemory(&PhysInit, sizeof(PhysInit));
        PhysInit.HwInitializationDataSize = (ULONG)sizeof(HW_INITIALIZATION_DATA);
        PhysInit.AdapterInterfaceType     = (INTERFACE_TYPE)0x11; /* ACPIBus */
        PhysInit.HwInitialize             = SprdHwInitialize;
        PhysInit.HwStartIo                = SprdHwStartIo;
        PhysInit.HwInterrupt              = SprdHwInterrupt;
        PhysInit.HwFindAdapter            = SprdHwFindAdapterPhys;
        PhysInit.HwResetBus               = SprdHwResetBus;
        PhysInit.HwAdapterControl         = SprdHwAdapterControl;
        PhysInit.DeviceExtensionSize      = sizeof(SPRD_EMMC_EXT);
        PhysInit.NumberOfAccessRanges     = 1;
        PhysInit.MapBuffers               = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
        PhysInit.TaggedQueuing            = TRUE;
        PhysInit.AutoRequestSense         = TRUE;
        PhysInit.MultipleRequestPerLu     = TRUE;
        PhysInit.NeedPhysicalAddresses    = FALSE;

        Status = StorPortInitialize(DriverObject, RegistryPath, &PhysInit, NULL);
        DiagWrite(L"PhysAcpiStatus", Status);
    }

    if (Status == 0 && DrvObj->DriverExtension->AddDevice != NULL) {
        gStorPortAddDevice = DrvObj->DriverExtension->AddDevice;
        DrvObj->DriverExtension->AddDevice = SprdAddDeviceWrapper;
    }

    return Status;
}
