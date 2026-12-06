/*
 * td4160hid.c - OmniVision TD4160 TCM SPI3 WDM HID Touchscreen Minidriver
 *
 * Pure WDM HID minidriver (no KMDF version coupling) for Infinix Smart 8
 * (X6525 / Unisoc Tiger T606 UMS9230). Ported directly from our hardware-
 * verified SprdTd4160TouchDxe + SprdSpi3 UEFI driver.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "td4160hid.h"

/* ---------- Spreadtrum SPI3 registers ---------- */
#define SPRD_SPI_TXD              0x00UL
#define SPRD_SPI_CLKD             0x04UL
#define SPRD_SPI_CTL0             0x08UL
#define SPRD_SPI_CTL1             0x0CUL
#define SPRD_SPI_CTL2             0x10UL
#define SPRD_SPI_CTL3             0x14UL
#define SPRD_SPI_CTL5             0x1CUL
#define SPRD_SPI_INT_EN           0x20UL
#define SPRD_SPI_INT_CLR          0x24UL
#define SPRD_SPI_INT_RAW_STS      0x28UL
#define SPRD_SPI_STS2             0x34UL
#define SPRD_SPI_CTL6             0x40UL
#define SPRD_SPI_FIFO_RST         0x48UL
#define SPRD_SPI_CTL7             0x4CUL
#define SPRD_SPI_CTL8             0x54UL
#define SPRD_SPI_CTL9             0x58UL
#define SPRD_SPI_CTL10            0x5CUL
#define SPRD_SPI_CTL11            0x60UL

#define SPRD_SPI_NG_RX            (1UL << 0)
#define SPRD_SPI_CHNL_LEN_SHIFT   2UL
#define SPRD_SPI_CS0_VALID        (1UL << 8)
#define SPRD_SPI_CSN_MASK         (0xFUL << 8)
#define SPRD_SPI_SCK_REV          (1UL << 13)
#define SPRD_SPI_RX_MODE          (1UL << 12)
#define SPRD_SPI_TX_MODE          (1UL << 13)
#define SPRD_SPI_RTX_MD_MASK      (SPRD_SPI_RX_MODE | SPRD_SPI_TX_MODE)
#define SPRD_SPI_DO_STAY_LASTBIT  ((1UL << 14) | (1UL << 15))
#define SPRD_SPI_DMA_EN           (1UL << 6)
#define SPRD_SPI_ALL_INT_CLR      0x33FUL
#define SPRD_SPI_TX_END_IRQ       (1UL << 8)
#define SPRD_SPI_RX_END_IRQ       (1UL << 9)
#define SPRD_SPI_TX_BUSY          (1UL << 8)
#define SPRD_SPI_FIFO_SIZE        32UL
#define SPRD_SPI_ITVL_NUM         0x09UL

/* ---------- TCM protocol constants ---------- */
#define MSG_HEADER_SIZE               4U
#define MSG_MARKER                    0xA5U
#define MSG_PADDING                   0x5AU
#define MIN_READ_LEN                  9U
#define RD_CHUNK_SIZE                 256U
#define WR_CHUNK_SIZE                 256U

#define CMD_CONTINUE_WRITE            0x01U
#define CMD_IDENTIFY                  0x02U
#define CMD_GET_APPLICATION_INFO      0x20U
#define CMD_GET_TOUCH_REPORT_CONFIG   0x25U
#define CMD_SET_TOUCH_REPORT_CONFIG   0x26U
#define CMD_DOWNLOAD_CONFIG           0x30U
#define CMD_ROMBOOT_RUN_BOOTLOADER_FW 0x42U
#define CMD_ROMBOOT_DOWNLOAD          0x45U

#define STATUS_IDLE                   0x00U
#define STATUS_OK                     0x01U
#define STATUS_BUSY                   0x02U
#define STATUS_CONTINUED_READ         0x03U
#define STATUS_INVALID                0xFFU

#define REPORT_IDENTIFY               0x10U
#define REPORT_TOUCH                  0x11U
#define REPORT_STATUS                 0x1BU

#define MODE_APPLICATION_FIRMWARE     0x01U
#define MODE_HOSTDOWNLOAD_FIRMWARE    0x02U
#define MODE_ROMBOOTLOADER            0x04U
#define APP_STATUS_OK                 0x00U

#define TOUCH_END                     0U
#define TOUCH_FOREACH_ACTIVE_OBJECT   1U
#define TOUCH_FOREACH_OBJECT          2U
#define TOUCH_FOREACH_END             3U
#define TOUCH_PAD_TO_NEXT_BYTE        4U
#define TOUCH_TIMESTAMP               5U
#define TOUCH_OBJECT_N_INDEX          6U
#define TOUCH_OBJECT_N_CLASSIFICATION 7U
#define TOUCH_OBJECT_N_X_POSITION     8U
#define TOUCH_OBJECT_N_Y_POSITION     9U
#define TOUCH_OBJECT_N_Z              10U
#define TOUCH_OBJECT_N_X_WIDTH        11U
#define TOUCH_OBJECT_N_Y_WIDTH        12U

#define IMAGE_FILE_MAGIC              0x4818472BUL
#define FLASH_AREA_MAGIC              0x7C05E516UL
#define ROMBOOT_HDR_BYTES             14U
#define HDL_TOUCH_CONFIG              1U
#define HDL_DISPLAY_CONFIG            2U
#define HDL_OPEN_SHORT_CONFIG         3U

/* ---------- Windows Touch Screen HID Report Descriptor ---------- */
static const UCHAR gHidReportDescriptor[] = {
    0x05, 0x0D,                    /* Usage Page (Digitizers) */
    0x09, 0x04,                    /* Usage (Touch Screen) */
    0xA1, 0x01,                    /* Collection (Application) */
    0x85, REPORTID_TOUCH,          /*   Report ID (1) */
    0x09, 0x22,                    /*   Usage (Finger) */
    0xA1, 0x02,                    /*   Collection (Logical) */
    0x09, 0x42,                    /*     Usage (Tip Switch) */
    0x09, 0x32,                    /*     Usage (In Range) */
    0x15, 0x00,                    /*     Logical Minimum (0) */
    0x25, 0x01,                    /*     Logical Maximum (1) */
    0x75, 0x01,                    /*     Report Size (1) */
    0x95, 0x02,                    /*     Report Count (2) */
    0x81, 0x02,                    /*     Input (Data,Var,Abs) */
    0x75, 0x06,                    /*     Report Size (6) */
    0x95, 0x01,                    /*     Report Count (1) */
    0x81, 0x03,                    /*     Input (Const,Var,Abs) */
    0x75, 0x08,                    /*     Report Size (8) */
    0x09, 0x51,                    /*     Usage (Contact Identifier) */
    0x95, 0x01,                    /*     Report Count (1) */
    0x81, 0x02,                    /*     Input (Data,Var,Abs) */
    0x05, 0x01,                    /*     Usage Page (Generic Desktop) */
    0x26, 0x7F, 0x16,              /*     Logical Maximum (5759) */
    0x75, 0x10,                    /*     Report Size (16) */
    0x55, 0x0F,                    /*     Unit Exponent (-1) */
    0x65, 0x11,                    /*     Unit (SI Linear: cm) */
    0x35, 0x00,                    /*     Physical Minimum (0) */
    0x46, 0xA8, 0x02,              /*     Physical Maximum (680 = 68.0 mm) */
    0x09, 0x30,                    /*     Usage (X) */
    0x81, 0x02,                    /*     Input (Data,Var,Abs) */
    0x26, 0x5F, 0x32,              /*     Logical Maximum (12895) */
    0x46, 0xF0, 0x05,              /*     Physical Maximum (1520 = 152.0 mm) */
    0x09, 0x31,                    /*     Usage (Y) */
    0x81, 0x02,                    /*     Input (Data,Var,Abs) */
    0xC0,                          /*   End Collection (Logical) */
    0x05, 0x0D,                    /*   Usage Page (Digitizers) */
    0x55, 0x00,                    /*   Unit Exponent (0) */
    0x65, 0x00,                    /*   Unit (None) */
    0x25, 0x05,                    /*   Logical Maximum (5) */
    0x75, 0x08,                    /*   Report Size (8) */
    0x95, 0x01,                    /*   Report Count (1) */
    0x09, 0x54,                    /*   Usage (Contact Count) */
    0x81, 0x02,                    /*   Input (Data,Var,Abs) */
    0x55, 0x0C,                    /*   Unit Exponent (-4: 100us) */
    0x66, 0x01, 0x10,              /*   Unit (Seconds) */
    0x47, 0xFF, 0xFF, 0x00, 0x00,  /*   Physical Maximum (65535) */
    0x27, 0xFF, 0xFF, 0x00, 0x00,  /*   Logical Maximum (65535) */
    0x75, 0x10,                    /*   Report Size (16) */
    0x95, 0x01,                    /*   Report Count (1) */
    0x09, 0x56,                    /*   Usage (Scan Time) */
    0x81, 0x02,                    /*   Input (Data,Var,Abs) */
    0x85, REPORTID_MAX_COUNT,      /*   Report ID (2) */
    0x09, 0x55,                    /*   Usage (Contact Count Maximum) */
    0x15, 0x00,                    /*   Logical Minimum (0) */
    0x25, 0x05,                    /*   Logical Maximum (5) */
    0x75, 0x08,                    /*   Report Size (8) */
    0x95, 0x01,                    /*   Report Count (1) */
    0xB1, 0x02,                    /*   Feature (Data,Var,Abs) */
    0xC0                           /* End Collection (Application) */
};

static const HID_DESCRIPTOR gHidDescriptor = {
    sizeof(HID_DESCRIPTOR),
    HID_HID_DESCRIPTOR_TYPE,
    HID_REVISION,
    0x00,
    0x01,
    { { HID_REPORT_DESCRIPTOR_TYPE, sizeof(gHidReportDescriptor) } }
};

/* ---------- MMIO & Timing Helpers ---------- */

static __forceinline ULONG RegRead32(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Base + Off));
}

static __forceinline VOID RegWrite32(PUCHAR Base, ULONG Off, ULONG Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Base + Off), Val);
}

static __forceinline UCHAR RegRead8(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_UCHAR((volatile UCHAR *)(Base + Off));
}

static __forceinline VOID RegWrite8(PUCHAR Base, ULONG Off, UCHAR Val)
{
    WRITE_REGISTER_UCHAR((volatile UCHAR *)(Base + Off), Val);
}

static VOID SleepMs(ULONG Ms)
{
    LARGE_INTEGER Interval;
    Interval.QuadPart = -((LONGLONG)Ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static PVOID AllocZero(SIZE_T Size)
{
    PVOID p = ExAllocatePool2(POOL_FLAG_NON_PAGED, Size, TD4160_POOL_TAG);
    if (p != NULL) {
        RtlZeroMemory(p, Size);
    }
    return p;
}

static VOID FreeMem(PVOID p)
{
    if (p != NULL) {
        ExFreePoolWithTag(p, TD4160_POOL_TAG);
    }
}

/* ---------- AP GPIO 145 & EIC_ASYNC 16 ---------- */

static VOID ApGpioSetOutput(PTD4160_DEV_EXT Dev, ULONG Gpio, BOOLEAN High)
{
    ULONG Off = (Gpio / 16UL) * 0x80UL;
    ULONG Bit = 1UL << (Gpio % 16UL);
    ULONG Val;

    Val = RegRead32(Dev->ApGpioBase, Off + 0x04UL);
    RegWrite32(Dev->ApGpioBase, Off + 0x04UL, Val | Bit);

    Val = RegRead32(Dev->ApGpioBase, Off + 0x00UL);
    if (High) Val |= Bit; else Val &= ~Bit;
    RegWrite32(Dev->ApGpioBase, Off + 0x00UL, Val);

    Val = RegRead32(Dev->ApGpioBase, Off + 0x28UL);
    RegWrite32(Dev->ApGpioBase, Off + 0x28UL, Val & ~Bit);

    Val = RegRead32(Dev->ApGpioBase, Off + 0x08UL);
    RegWrite32(Dev->ApGpioBase, Off + 0x08UL, Val | Bit);
}

static VOID Td4160GpioInit(PTD4160_DEV_EXT Dev)
{
    RegWrite32(Dev->AonApbBase, UMS9230_AON_APB_EB1 + UMS9230_AON_APB_SET_OFF, UMS9230_AON_GPIO_EB);
    RegWrite32(Dev->AonApbBase, UMS9230_AON_APB_EB2 + UMS9230_AON_APB_SET_OFF, UMS9230_AON_EIC_EB);
    RegWrite32(Dev->AonApbBase, UMS9230_AON_APB_RTC_EB0 + UMS9230_AON_APB_SET_OFF,
               UMS9230_AON_EIC_RTC_EB | UMS9230_AON_EIC_RTCDV5_EB);
}

static BOOLEAN Td4160IrqAsserted(PTD4160_DEV_EXT Dev)
{
    ULONG Data = RegRead32(Dev->EicBank2Base, TD4160_EIC_ASYNC_DATA_OFF);
    return (Data & TD4160_EIC_ASYNC_BIT) == 0UL;
}

static VOID Td4160HwReset(PTD4160_DEV_EXT Dev)
{
    ApGpioSetOutput(Dev, TD4160_RESET_GPIO, FALSE);
    SleepMs(20);
    ApGpioSetOutput(Dev, TD4160_RESET_GPIO, TRUE);
    SleepMs(200);
}

static BOOLEAN Td4160WaitIrq(PTD4160_DEV_EXT Dev, ULONG TimeoutMs)
{
    ULONG Elapsed = 0;
    while (Elapsed < TimeoutMs) {
        if (Td4160IrqAsserted(Dev)) return TRUE;
        SleepMs(1);
        Elapsed += 1;
    }
    return FALSE;
}

/* ---------- Spreadtrum SPI3 Mode 3 PIO ---------- */

static VOID SpiCsAssert(PTD4160_DEV_EXT Dev, BOOLEAN Assert)
{
    ULONG Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL0);
    if (Assert) Val &= ~SPRD_SPI_CS0_VALID;
    else        Val |= SPRD_SPI_CSN_MASK;
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL0, Val);
}

static VOID SpiResetFifo(PTD4160_DEV_EXT Dev)
{
    RegWrite32(Dev->Spi3Base, SPRD_SPI_FIFO_RST, 1UL);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_FIFO_RST, 0UL);
}

static VOID SpiSetTxLen(PTD4160_DEV_EXT Dev, ULONG Len)
{
    ULONG Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL8);
    Val = (Val & ~0xFUL) | ((Len >> 16) & 0xFUL);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL8, Val);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL9, Len & 0xFFFFUL);
}

static VOID SpiSetRxLen(PTD4160_DEV_EXT Dev, ULONG Len)
{
    ULONG Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL10);
    Val = (Val & ~0xFUL) | ((Len >> 16) & 0xFUL);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL10, Val);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL11, Len & 0xFFFFUL);
}

static NTSTATUS SpiWaitTxEnd(PTD4160_DEV_EXT Dev)
{
    ULONG t;
    for (t = 0; t < 50000UL; t++) {
        if ((RegRead32(Dev->Spi3Base, SPRD_SPI_INT_RAW_STS) & SPRD_SPI_TX_END_IRQ) != 0) break;
        KeStallExecutionProcessor(1);
    }
    if (t >= 50000UL) return STATUS_IO_TIMEOUT;

    for (t = 0; t < 50000UL; t++) {
        if ((RegRead32(Dev->Spi3Base, SPRD_SPI_STS2) & SPRD_SPI_TX_BUSY) == 0) break;
        KeStallExecutionProcessor(1);
    }
    if (t >= 50000UL) return STATUS_IO_TIMEOUT;

    RegWrite32(Dev->Spi3Base, SPRD_SPI_INT_CLR, SPRD_SPI_TX_END_IRQ | SPRD_SPI_RX_END_IRQ);
    return STATUS_SUCCESS;
}

static NTSTATUS SpiWaitRxEnd(PTD4160_DEV_EXT Dev)
{
    ULONG t;
    for (t = 0; t < 50000UL; t++) {
        if ((RegRead32(Dev->Spi3Base, SPRD_SPI_INT_RAW_STS) & SPRD_SPI_RX_END_IRQ) != 0) {
            RegWrite32(Dev->Spi3Base, SPRD_SPI_INT_CLR, SPRD_SPI_TX_END_IRQ | SPRD_SPI_RX_END_IRQ);
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(1);
    }
    return STATUS_IO_TIMEOUT;
}

static VOID SpiEnterIdle(PTD4160_DEV_EXT Dev)
{
    ULONG Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL1);
    Val &= ~SPRD_SPI_RTX_MD_MASK;
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL1, Val);
}

static VOID SprdSpi3Init(PTD4160_DEV_EXT Dev)
{
    ULONG ClkDiv, Val;

    RegWrite32(Dev->ApApbBase, UMS9230_AP_APB_SET_OFF,
               UMS9230_AP_APB_SPI3_EB | UMS9230_AP_APB_SPI3_LFIN_EB);
    RegWrite32(Dev->ApClkBase, UMS9230_AP_CLK_SPI3_CFG, 0UL);
    KeStallExecutionProcessor(100);

    RegWrite32(Dev->Spi3Base, SPRD_SPI_INT_EN, 0UL);
    Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL2);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL2, Val & ~SPRD_SPI_DMA_EN);

    Val = SPRD_SPI_SCK_REV | SPRD_SPI_NG_RX | (8UL << SPRD_SPI_CHNL_LEN_SHIFT) | SPRD_SPI_CSN_MASK;
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL0, Val);

    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL5, SPRD_SPI_ITVL_NUM);
    Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL7);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL7, Val & ~((0x7UL << 3) | (1UL << 15)));
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL6, (2UL << 8) | 8UL);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL3, (2UL << 8) | 8UL);

    ClkDiv = (UMS9230_SPI3_SRC_CLK_HZ + (UMS9230_SPI3_SPEED_HZ * 2UL) - 1UL) /
             (UMS9230_SPI3_SPEED_HZ * 2UL);
    if (ClkDiv > 0) ClkDiv--;
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CLKD, ClkDiv);

    SpiResetFifo(Dev);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_INT_CLR, SPRD_SPI_ALL_INT_CLR);
    SpiEnterIdle(Dev);
}

static NTSTATUS SprdSpi3Write(PTD4160_DEV_EXT Dev, const UCHAR *TxBuf, SIZE_T Len)
{
    NTSTATUS Status = STATUS_SUCCESS;
    SIZE_T   Offset = 0;
    ULONG    Val;

    SpiResetFifo(Dev);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_INT_CLR, SPRD_SPI_ALL_INT_CLR);

    Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL1);
    Val &= ~(SPRD_SPI_RTX_MD_MASK | SPRD_SPI_DO_STAY_LASTBIT);
    Val |= SPRD_SPI_TX_MODE | SPRD_SPI_DO_STAY_LASTBIT;
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL1, Val);

    SpiCsAssert(Dev, TRUE);
    while (Offset < Len) {
        ULONG Chunk = (ULONG)((Len - Offset > SPRD_SPI_FIFO_SIZE) ? SPRD_SPI_FIFO_SIZE : (Len - Offset));
        ULONG i;
        SpiSetTxLen(Dev, Chunk);
        for (i = 0; i < Chunk; i++) {
            RegWrite8(Dev->Spi3Base, SPRD_SPI_TXD, TxBuf[Offset + i]);
        }
        Status = SpiWaitTxEnd(Dev);
        if (!NT_SUCCESS(Status)) break;
        Offset += Chunk;
    }
    SpiCsAssert(Dev, FALSE);
    SpiEnterIdle(Dev);
    return Status;
}

static NTSTATUS SprdSpi3Read(PTD4160_DEV_EXT Dev, UCHAR *RxBuf, SIZE_T Len)
{
    NTSTATUS Status = STATUS_SUCCESS;
    SIZE_T   Offset = 0;
    ULONG    Val;

    SpiResetFifo(Dev);
    RegWrite32(Dev->Spi3Base, SPRD_SPI_INT_CLR, SPRD_SPI_ALL_INT_CLR);

    Val = RegRead32(Dev->Spi3Base, SPRD_SPI_CTL1);
    Val &= ~(SPRD_SPI_RTX_MD_MASK | SPRD_SPI_DO_STAY_LASTBIT);
    Val |= SPRD_SPI_TX_MODE | SPRD_SPI_RX_MODE | SPRD_SPI_DO_STAY_LASTBIT;
    RegWrite32(Dev->Spi3Base, SPRD_SPI_CTL1, Val);

    SpiCsAssert(Dev, TRUE);
    while (Offset < Len) {
        ULONG Chunk = (ULONG)((Len - Offset > SPRD_SPI_FIFO_SIZE) ? SPRD_SPI_FIFO_SIZE : (Len - Offset));
        ULONG i;
        SpiSetTxLen(Dev, Chunk);
        SpiSetRxLen(Dev, Chunk);
        for (i = 0; i < Chunk; i++) {
            RegWrite8(Dev->Spi3Base, SPRD_SPI_TXD, 0xFF);
        }
        Status = SpiWaitRxEnd(Dev);
        if (!NT_SUCCESS(Status)) break;
        for (i = 0; i < Chunk; i++) {
            RxBuf[Offset + i] = RegRead8(Dev->Spi3Base, SPRD_SPI_TXD);
        }
        Offset += Chunk;
    }
    SpiCsAssert(Dev, FALSE);
    SpiEnterIdle(Dev);
    return Status;
}

/* ---------- TCM Framing & HDL ---------- */

static NTSTATUS TcmReadMessage(PTD4160_DEV_EXT Dev, UCHAR *Code, UCHAR **Payload, SIZE_T *PayloadLen)
{
    UCHAR    First[MIN_READ_LEN];
    UCHAR    *Msg = NULL, *Tmp = NULL;
    SIZE_T   Len, Total, Off, ChunkSpace, Remaining, Xfer;
    BOOLEAN  Retry = TRUE;
    NTSTATUS Status;

    *Payload    = NULL;
    *PayloadLen = 0;

RetryRead:
    Status = SprdSpi3Read(Dev, First, MIN_READ_LEN);
    if (NT_SUCCESS(Status) && First[0] != MSG_MARKER) Status = STATUS_NO_SUCH_DEVICE;
    if (!NT_SUCCESS(Status)) {
        if (Retry) { Retry = FALSE; SleepMs(5); goto RetryRead; }
        return Status;
    }

    *Code = First[1];
    Len   = (SIZE_T)First[2] | ((SIZE_T)First[3] << 8);
    if (*Code == STATUS_IDLE || *Code == STATUS_BUSY || *Code == STATUS_CONTINUED_READ) {
        return STATUS_SUCCESS;
    }
    if (*Code == STATUS_INVALID && Retry) {
        Retry = FALSE; SleepMs(5); goto RetryRead;
    }

    Total = MSG_HEADER_SIZE + Len + 1U;
    Msg = (UCHAR *)AllocZero(Total + 2U);
    if (Msg == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(Msg, First, (Total < MIN_READ_LEN) ? Total : MIN_READ_LEN);

    if (Total > MIN_READ_LEN) {
        if (Total - 1U == MIN_READ_LEN) {
            Msg[Total - 1U] = MSG_PADDING;
        } else {
            Remaining  = Total - MIN_READ_LEN;
            ChunkSpace = (Dev->Id.Mode == MODE_ROMBOOTLOADER) ? Remaining : (RD_CHUNK_SIZE - 2U);
            Off        = MIN_READ_LEN;
            Tmp        = (UCHAR *)AllocZero(ChunkSpace + 2U);
            if (Tmp == NULL) { FreeMem(Msg); return STATUS_INSUFFICIENT_RESOURCES; }

            while (Remaining > 0) {
                Xfer = (Remaining < ChunkSpace) ? Remaining : ChunkSpace;
                if (Xfer == 1U) { Msg[Off++] = MSG_PADDING; Remaining--; continue; }
                Status = SprdSpi3Read(Dev, Tmp, Xfer + 2U);
                if (!NT_SUCCESS(Status) || Tmp[0] != MSG_MARKER || Tmp[1] != STATUS_CONTINUED_READ) {
                    FreeMem(Tmp); FreeMem(Msg); return STATUS_IO_DEVICE_ERROR;
                }
                RtlCopyMemory(&Msg[Off], &Tmp[2], Xfer);
                Off += Xfer; Remaining -= Xfer;
            }
            FreeMem(Tmp);
        }
    }

    if (Msg[Total - 1U] != MSG_PADDING) { FreeMem(Msg); return STATUS_DATA_ERROR; }
    RtlMoveMemory(Msg, Msg + MSG_HEADER_SIZE, Len);
    *Payload    = Msg;
    *PayloadLen = Len;
    return STATUS_SUCCESS;
}

static NTSTATUS TcmWriteCommand(PTD4160_DEV_EXT Dev, UCHAR Cmd, const UCHAR *Payload, SIZE_T Len)
{
    SIZE_T   Remaining = Len + 2U;
    SIZE_T   ChunkSpace, Idx = 0, i;
    UCHAR    *Buf;
    NTSTATUS Status = STATUS_SUCCESS;

    ChunkSpace = (Dev->WrChunk >= 4U && Cmd != CMD_ROMBOOT_DOWNLOAD) ? (Dev->WrChunk - 1U) : Remaining;
    Buf = (UCHAR *)AllocZero(ChunkSpace + 1U);
    if (Buf == NULL) return STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; Remaining > 0; i++) {
        SIZE_T Xfer = (Remaining < ChunkSpace) ? Remaining : ChunkSpace;
        if (i == 0) {
            Buf[0] = Cmd;
            Buf[1] = (UCHAR)(Len & 0xFFU);
            Buf[2] = (UCHAR)((Len >> 8) & 0xFFU);
            if (Xfer > 2U && Payload != NULL) RtlCopyMemory(&Buf[3], Payload, Xfer - 2U);
            Idx = (Xfer > 2U) ? (Xfer - 2U) : 0U;
        } else {
            Buf[0] = CMD_CONTINUE_WRITE;
            RtlCopyMemory(&Buf[1], Payload + Idx, Xfer);
            Idx += Xfer;
        }
        Status = SprdSpi3Write(Dev, Buf, Xfer + 1U);
        if (!NT_SUCCESS(Status)) break;
        Remaining -= Xfer;
        if (Remaining > 0) KeStallExecutionProcessor(600);
    }

    FreeMem(Buf);
    return Status;
}

static NTSTATUS TcmCommand(PTD4160_DEV_EXT Dev, UCHAR Cmd, const UCHAR *Payload, SIZE_T Len,
                           UCHAR **Resp, SIZE_T *RespLen, ULONG TimeoutMs)
{
    NTSTATUS Status;
    ULONG    Elapsed = 0;

    if (Resp != NULL) *Resp = NULL;
    if (RespLen != NULL) *RespLen = 0;

    Status = TcmWriteCommand(Dev, Cmd, Payload, Len);
    if (!NT_SUCCESS(Status)) return Status;

    while (Elapsed < TimeoutMs) {
        UCHAR  *Msg = NULL;
        SIZE_T MsgLen = 0;
        UCHAR  Code = 0;

        if (!Td4160WaitIrq(Dev, 50)) {
            Elapsed += 50;
            if ((Elapsed % 100UL) != 0) continue;
        }
        Status = TcmReadMessage(Dev, &Code, &Msg, &MsgLen);
        if (!NT_SUCCESS(Status)) { SleepMs(5); Elapsed += 5; continue; }
        if (Code == STATUS_IDLE || Code == STATUS_BUSY || Code == STATUS_CONTINUED_READ) {
            FreeMem(Msg); SleepMs(2); Elapsed += 2; continue;
        }
        if (Code == REPORT_IDENTIFY) {
            if (MsgLen >= 2U) {
                RtlZeroMemory(&Dev->Id, sizeof(Dev->Id));
                RtlCopyMemory(&Dev->Id, Msg, (MsgLen < sizeof(Dev->Id)) ? MsgLen : sizeof(Dev->Id));
            }
            if (Cmd == CMD_IDENTIFY || Cmd == CMD_ROMBOOT_RUN_BOOTLOADER_FW) {
                if (Resp != NULL) { *Resp = Msg; if (RespLen != NULL) *RespLen = MsgLen; }
                else FreeMem(Msg);
                return STATUS_SUCCESS;
            }
            FreeMem(Msg); continue;
        }
        if (Code == REPORT_STATUS) {
            if (MsgLen >= 2U) RtlCopyMemory(&Dev->FwStatus, Msg, 2U);
            FreeMem(Msg); continue;
        }
        if (Code < REPORT_IDENTIFY) {
            if (Code == STATUS_OK) {
                if (Resp != NULL) { *Resp = Msg; if (RespLen != NULL) *RespLen = MsgLen; }
                else FreeMem(Msg);
                return STATUS_SUCCESS;
            }
            FreeMem(Msg);
            return STATUS_IO_DEVICE_ERROR;
        }
        FreeMem(Msg);
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS TcmParseHdlImage(PTD4160_DEV_EXT Dev)
{
    const UCHAR *Img = gTd4160HdlFirmware;
    SIZE_T      Size = gTd4160HdlFirmwareSize;
    ULONG       Magic, Areas, i;

    if (Size < 8U) return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&Magic, Img, 4U);
    if (Magic != IMAGE_FILE_MAGIC) return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&Areas, Img + 4U, 4U);
    if (Areas > (Size - 8U) / 4U) return STATUS_INVALID_PARAMETER;

    for (i = 0; i < Areas; i++) {
        ULONG               Addr;
        const HDL_AREA_DESC *Desc;
        FW_AREA             *Dst = NULL;

        RtlCopyMemory(&Addr, Img + 8U + 4U * i, 4U);
        if (Addr > Size || (Size - Addr) < sizeof(HDL_AREA_DESC)) return STATUS_INVALID_PARAMETER;
        Desc = (const HDL_AREA_DESC *)(Img + Addr);
        if (Desc->Magic != FLASH_AREA_MAGIC) continue;
        if (Desc->Length > (Size - Addr - sizeof(HDL_AREA_DESC))) return STATUS_INVALID_PARAMETER;

        if (RtlCompareMemory(Desc->Id, "ROMBOOT_APP_CODE", 16) == 16)      Dst = &Dev->AppCode;
        else if (RtlCompareMemory(Desc->Id, "APP_CONFIG", 10) == 10)       Dst = &Dev->AppCfg;
        else if (RtlCompareMemory(Desc->Id, "DISPLAY", 7) == 7)            Dst = &Dev->DispCfg;
        else if (RtlCompareMemory(Desc->Id, "OPENSHORT", 9) == 9)          Dst = &Dev->OsCfg;
        else continue;

        Dst->Data = (const UCHAR *)(Desc + 1);
        Dst->Size = Desc->Length;
    }
    return (Dev->AppCode.Size > 0 && Dev->AppCfg.Size > 0) ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

static NTSTATUS TcmSendConfig(PTD4160_DEV_EXT Dev, UCHAR Type, const FW_AREA *Area)
{
    SIZE_T   Pad = (Type == HDL_TOUCH_CONFIG) ? (((Area->Size + 7U) & ~7U) - Area->Size) : 0;
    SIZE_T   Len = Area->Size + 2U + Pad;
    UCHAR    *Buf, *Resp = NULL;
    SIZE_T   RespLen = 0;
    NTSTATUS Status;

    if (Area->Size == 0) return STATUS_INVALID_PARAMETER;
    Buf = (UCHAR *)AllocZero(Len);
    if (Buf == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    Buf[0] = (((Dev->FwStatus >> 3) & 0xFU) == 2U) ? 2U : 1U;
    Buf[1] = Type;
    RtlCopyMemory(&Buf[2], Area->Data, Area->Size);

    Status = TcmCommand(Dev, CMD_DOWNLOAD_CONFIG, Buf, Len, &Resp, &RespLen, 3000);
    FreeMem(Buf);
    if (NT_SUCCESS(Status) && Resp != NULL) {
        if (RespLen >= 2U) RtlCopyMemory(&Dev->FwStatus, Resp, 2U);
        FreeMem(Resp);
    }
    return Status;
}

static NTSTATUS TcmPerformHdl(PTD4160_DEV_EXT Dev)
{
    NTSTATUS Status;
    UCHAR    *Buf;
    SIZE_T   TotalLen;
    ULONG    WaitMs, Guard;

    Status = TcmParseHdlImage(Dev);
    if (!NT_SUCCESS(Status)) return Status;

    TotalLen = Dev->AppCode.Size + ROMBOOT_HDR_BYTES;
    Buf = (UCHAR *)AllocZero(TotalLen);
    if (Buf == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    Buf[0] = (UCHAR)(Dev->AppCode.Size >> 16);
    RtlCopyMemory(Buf + ROMBOOT_HDR_BYTES, Dev->AppCode.Data, Dev->AppCode.Size);

    Dev->WrChunk = 0;
    Status = TcmCommand(Dev, CMD_ROMBOOT_DOWNLOAD, Buf, TotalLen, NULL, NULL, 5000);
    FreeMem(Buf);
    if (!NT_SUCCESS(Status)) return Status;

    Dev->FwStatus = 0;
    Status = TcmCommand(Dev, CMD_ROMBOOT_RUN_BOOTLOADER_FW, NULL, 0, NULL, NULL, 3000);
    if (!NT_SUCCESS(Status)) return Status;

    for (WaitMs = 0; WaitMs < 2000UL && Dev->FwStatus == 0; WaitMs += 20UL) {
        UCHAR *Msg = NULL; SIZE_T MsgLen = 0; UCHAR Code = 0;
        if (!Td4160WaitIrq(Dev, 20)) continue;
        if (NT_SUCCESS(TcmReadMessage(Dev, &Code, &Msg, &MsgLen))) {
            if (Code == REPORT_STATUS && MsgLen >= 2U) RtlCopyMemory(&Dev->FwStatus, Msg, 2U);
            FreeMem(Msg);
        }
    }

    for (Guard = 0; Guard < 10UL; Guard++) {
        BOOLEAN NeedDisp = (Dev->FwStatus & (1U << 1)) != 0;
        BOOLEAN NeedApp  = (Dev->FwStatus & (1U << 2)) != 0;
        BOOLEAN NeedOs   = ((Dev->FwStatus & (1U << 7)) != 0) && (Dev->OsCfg.Size > 0);
        if (!NeedApp && !NeedDisp && !NeedOs) break;
        if (NeedApp)       Status = TcmSendConfig(Dev, HDL_TOUCH_CONFIG, &Dev->AppCfg);
        else if (NeedDisp) Status = TcmSendConfig(Dev, HDL_DISPLAY_CONFIG, &Dev->DispCfg);
        else               Status = TcmSendConfig(Dev, HDL_OPEN_SHORT_CONFIG, &Dev->OsCfg);
        if (!NT_SUCCESS(Status)) return Status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS TcmBringUpTouch(PTD4160_DEV_EXT Dev)
{
    static const UCHAR Layout[] = {
        TOUCH_FOREACH_ACTIVE_OBJECT,
        TOUCH_OBJECT_N_INDEX, 4,
        TOUCH_OBJECT_N_CLASSIFICATION, 4,
        TOUCH_OBJECT_N_X_POSITION, 16,
        TOUCH_OBJECT_N_Y_POSITION, 16,
        TOUCH_OBJECT_N_X_WIDTH, 12,
        TOUCH_OBJECT_N_Y_WIDTH, 12,
        TOUCH_OBJECT_N_Z, 16,
        TOUCH_FOREACH_END,
        TOUCH_END,
    };
    NTSTATUS     Status;
    UCHAR        *Resp = NULL;
    SIZE_T       RespLen = 0;
    TCM_APP_INFO App;
    ULONG        Tries;

    Status = TcmCommand(Dev, CMD_IDENTIFY, NULL, 0, &Resp, &RespLen, 2000);
    if (!NT_SUCCESS(Status)) return Status;
    if (Resp != NULL) {
        RtlCopyMemory(&Dev->Id, Resp, (RespLen < sizeof(Dev->Id)) ? RespLen : sizeof(Dev->Id));
        FreeMem(Resp);
    }
    Dev->WrChunk = (Dev->Id.MaxWriteSize < WR_CHUNK_SIZE) ? Dev->Id.MaxWriteSize : WR_CHUNK_SIZE;
    if (Dev->Id.Mode != MODE_APPLICATION_FIRMWARE && Dev->Id.Mode != MODE_HOSTDOWNLOAD_FIRMWARE) {
        return STATUS_IO_DEVICE_ERROR;
    }

    RtlZeroMemory(&App, sizeof(App));
    for (Tries = 0; Tries < 20UL; Tries++) {
        Resp = NULL;
        Status = TcmCommand(Dev, CMD_GET_APPLICATION_INFO, NULL, 0, &Resp, &RespLen, 2000);
        if (!NT_SUCCESS(Status)) return Status;
        RtlZeroMemory(&App, sizeof(App));
        if (Resp != NULL) {
            RtlCopyMemory(&App, Resp, (RespLen < sizeof(App)) ? RespLen : sizeof(App));
            FreeMem(Resp);
        }
        if (App.Status != 0x01U && App.Status != 0x02U) break;
        SleepMs(100);
    }
    if (App.Status != APP_STATUS_OK || App.MaxX == 0 || App.MaxY == 0 || App.MaxObjects == 0) {
        return STATUS_IO_DEVICE_ERROR;
    }

    Dev->MaxX       = App.MaxX;
    Dev->MaxY       = App.MaxY;
    Dev->MaxObjects = (App.MaxObjects < TD4160_MAX_OBJECTS) ? App.MaxObjects : TD4160_MAX_OBJECTS;

    if (App.MaxTouchReportConfigSize >= 128U) {
        UCHAR *CfgBuf = (UCHAR *)AllocZero(App.MaxTouchReportConfigSize);
        if (CfgBuf != NULL) {
            RtlCopyMemory(CfgBuf, Layout, sizeof(Layout));
            (VOID)TcmCommand(Dev, CMD_SET_TOUCH_REPORT_CONFIG, CfgBuf, App.MaxTouchReportConfigSize, NULL, NULL, 2000);
            FreeMem(CfgBuf);
        }
    }

    Resp = NULL;
    Status = TcmCommand(Dev, CMD_GET_TOUCH_REPORT_CONFIG, NULL, 0, &Resp, &RespLen, 2000);
    if (!NT_SUCCESS(Status) || Resp == NULL || RespLen == 0) {
        FreeMem(Resp);
        return STATUS_IO_DEVICE_ERROR;
    }
    FreeMem(Dev->ReportCfg);
    Dev->ReportCfg    = Resp;
    Dev->ReportCfgLen = RespLen;
    return STATUS_SUCCESS;
}

static BOOLEAN ReadBits(const UCHAR *Rep, SIZE_T RepLen, SIZE_T Offset, SIZE_T Bits, ULONG *Out)
{
    SIZE_T BitOff = Offset % 8U, ByteOff = Offset / 8U, Left = Bits;
    ULONG  Val = 0;

    if (Bits == 0 || Bits > 32U) return FALSE;
    if (Offset + Bits > RepLen * 8U) { *Out = 0; return TRUE; }
    while (Left > 0) {
        SIZE_T n = ((8U - BitOff) < Left) ? (8U - BitOff) : Left;
        UCHAR  b = (UCHAR)((Rep[ByteOff] >> BitOff) & (0xFFU >> (8U - n)));
        Val |= ((ULONG)b) << (Bits - Left);
        BitOff = 0; ByteOff++; Left -= n;
    }
    *Out = Val;
    return TRUE;
}

static VOID ParseTouchReport(PTD4160_DEV_EXT Dev, const UCHAR *Rep, SIZE_T Len,
                             BOOLEAN *Active, ULONG *OutX, ULONG *OutY)
{
    const UCHAR *Cfg = Dev->ReportCfg;
    SIZE_T      Idx = 0, Offset = 0, Obj = 0, Next = 0, LoopStart = 0;
    BOOLEAN     ActiveOnly = FALSE;
    ULONG       Data = 0, i;

    *Active = FALSE;
    *OutX   = Dev->LastX;
    *OutY   = Dev->LastY;
    if (Cfg == NULL || Dev->ReportCfgLen == 0) return;

    RtlZeroMemory(Dev->Objs, sizeof(Dev->Objs));
    while (Idx < Dev->ReportCfgLen) {
        UCHAR  Code = Cfg[Idx++];
        SIZE_T Bits;
        switch (Code) {
            case TOUCH_END: goto Done;
            case TOUCH_FOREACH_ACTIVE_OBJECT:
                Obj = 0; Next = Idx; LoopStart = Offset; ActiveOnly = TRUE; break;
            case TOUCH_FOREACH_OBJECT:
                Obj = 0; Next = Idx; ActiveOnly = FALSE; break;
            case TOUCH_FOREACH_END:
                if (ActiveOnly) {
                    if (Offset < Len * 8U && Offset > LoopStart) { LoopStart = Offset; Idx = Next; }
                } else {
                    if (++Obj < Dev->MaxObjects) Idx = Next;
                }
                break;
            case TOUCH_PAD_TO_NEXT_BYTE:
                Offset = (Offset + 7U) & ~7U; break;
            case TOUCH_TIMESTAMP:
            case TOUCH_OBJECT_N_INDEX:
            case TOUCH_OBJECT_N_CLASSIFICATION:
            case TOUCH_OBJECT_N_X_POSITION:
            case TOUCH_OBJECT_N_Y_POSITION:
            case TOUCH_OBJECT_N_Z:
            case TOUCH_OBJECT_N_X_WIDTH:
            case TOUCH_OBJECT_N_Y_WIDTH:
                if (Idx >= Dev->ReportCfgLen) goto Done;
                Bits = Cfg[Idx++];
                if (!ReadBits(Rep, Len, Offset, Bits, &Data)) goto Done;
                Offset += Bits;
                if (Code == TOUCH_OBJECT_N_INDEX) Obj = Data;
                else if (Obj < TD4160_MAX_OBJECTS) {
                    if (Code == TOUCH_OBJECT_N_CLASSIFICATION)  Dev->Objs[Obj].Status = (UCHAR)Data;
                    else if (Code == TOUCH_OBJECT_N_X_POSITION) Dev->Objs[Obj].X = Data;
                    else if (Code == TOUCH_OBJECT_N_Y_POSITION) Dev->Objs[Obj].Y = Data;
                }
                break;
            default:
                if (Idx >= Dev->ReportCfgLen) goto Done;
                Offset += Cfg[Idx++];
                break;
        }
    }
Done:
    for (i = 0; i < Dev->MaxObjects && i < TD4160_MAX_OBJECTS; i++) {
        if (Dev->Objs[i].Status == 1U || Dev->Objs[i].Status == 2U) {
            *Active = TRUE;
            *OutX   = (Dev->Objs[i].X <= Dev->MaxX) ? Dev->Objs[i].X : Dev->MaxX;
            *OutY   = (Dev->Objs[i].Y <= Dev->MaxY) ? Dev->Objs[i].Y : Dev->MaxY;
            break;
        }
    }
}

/* ---------- Cancel-Safe Queue for IOCTL_HID_READ_REPORT ---------- */

static VOID CsqInsertIrp(PIO_CSQ Csq, PIRP Irp)
{
    PTD4160_DEV_EXT Dev = CONTAINING_RECORD(Csq, TD4160_DEV_EXT, ReadCsq);
    InsertTailList(&Dev->ReadIrpList, &Irp->Tail.Overlay.ListEntry);
}

static VOID CsqRemoveIrp(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
}

static PIRP CsqPeekNextIrp(PIO_CSQ Csq, PIRP Irp, PVOID PeekContext)
{
    PTD4160_DEV_EXT Dev = CONTAINING_RECORD(Csq, TD4160_DEV_EXT, ReadCsq);
    PLIST_ENTRY     Next;

    UNREFERENCED_PARAMETER(PeekContext);
    Next = (Irp == NULL) ? Dev->ReadIrpList.Flink : Irp->Tail.Overlay.ListEntry.Flink;
    if (Next == &Dev->ReadIrpList) return NULL;
    return CONTAINING_RECORD(Next, IRP, Tail.Overlay.ListEntry);
}

static VOID CsqAcquireLock(PIO_CSQ Csq, PKIRQL Irql)
{
    PTD4160_DEV_EXT Dev = CONTAINING_RECORD(Csq, TD4160_DEV_EXT, ReadCsq);
    KeAcquireSpinLock(&Dev->ReadLock, Irql);
}

static VOID CsqReleaseLock(PIO_CSQ Csq, KIRQL Irql)
{
    PTD4160_DEV_EXT Dev = CONTAINING_RECORD(Csq, TD4160_DEV_EXT, ReadCsq);
    KeReleaseSpinLock(&Dev->ReadLock, Irql);
}

static VOID CsqCompleteCanceledIrp(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    Irp->IoStatus.Status      = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

/* ---------- Dedicated PASSIVE_LEVEL Touch Polling Thread ---------- */

static VOID Td4160SubmitHidReport(PTD4160_DEV_EXT Dev, BOOLEAN Active, ULONG X, ULONG Y)
{
    PIRP                    Irp;
    PIO_STACK_LOCATION      Sp;
    TD4160_HID_INPUT_REPORT Rep;
    LARGE_INTEGER           Tick;
    ULONG                   ScaledX, ScaledY;

    Irp = IoCsqRemoveNextIrp(&Dev->ReadCsq, NULL);
    if (Irp == NULL) return;

    ScaledX = (Dev->MaxX > 0) ? (ULONG)(((ULONGLONG)X * TD4160_HID_MAX_X) / Dev->MaxX) : X;
    ScaledY = (Dev->MaxY > 0) ? (ULONG)(((ULONGLONG)Y * TD4160_HID_MAX_Y) / Dev->MaxY) : Y;
    if (ScaledX > TD4160_HID_MAX_X) ScaledX = TD4160_HID_MAX_X;
    if (ScaledY > TD4160_HID_MAX_Y) ScaledY = TD4160_HID_MAX_Y;

    KeQuerySystemTime(&Tick);

    Rep.ReportId     = REPORTID_TOUCH;
    Rep.Flags        = Active ? 0x03 : 0x00; /* TipSwitch | InRange */
    Rep.ContactId    = 0;
    Rep.X            = (USHORT)ScaledX;
    Rep.Y            = (USHORT)ScaledY;
    Rep.ContactCount = 1; /* Must remain 1 on lift packet so Windows sees pointer-up! */
    Rep.ScanTime     = (USHORT)((Tick.QuadPart / 1000LL) & 0xFFFF);

    Sp = IoGetCurrentIrpStackLocation(Irp);
    if (Sp->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(Rep) && Irp->UserBuffer != NULL) {
        RtlCopyMemory(Irp->UserBuffer, &Rep, sizeof(Rep));
        Irp->IoStatus.Status      = STATUS_SUCCESS;
        Irp->IoStatus.Information = sizeof(Rep);
    } else {
        Irp->IoStatus.Status      = STATUS_BUFFER_TOO_SMALL;
        Irp->IoStatus.Information = 0;
    }
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static VOID Td4160WorkerThread(PVOID Context)
{
    PTD4160_DEV_EXT Dev = (PTD4160_DEV_EXT)Context;
    NTSTATUS        Status;
    UCHAR           *Msg = NULL;
    SIZE_T          MsgLen = 0;
    UCHAR           Code = 0;
    LARGE_INTEGER   Wait10Ms;

    Wait10Ms.QuadPart = -100000LL; /* 10 ms */

    Td4160GpioInit(Dev);
    SprdSpi3Init(Dev);

    /* Fast path: reuse already-running firmware loaded by UEFI SprdTd4160TouchDxe */
    Status = TcmCommand(Dev, CMD_IDENTIFY, NULL, 0, &Msg, &MsgLen, 500);
    if (NT_SUCCESS(Status) && Msg != NULL) {
        RtlCopyMemory(&Dev->Id, Msg, (MsgLen < sizeof(Dev->Id)) ? MsgLen : sizeof(Dev->Id));
        FreeMem(Msg);
        Msg = NULL;
    } else {
        FreeMem(Msg);
        Msg = NULL;
        Dev->Id.Mode = MODE_ROMBOOTLOADER;
    }

    if (Dev->Id.Mode != MODE_APPLICATION_FIRMWARE && Dev->Id.Mode != MODE_HOSTDOWNLOAD_FIRMWARE) {
        Td4160HwReset(Dev);
        if (NT_SUCCESS(TcmReadMessage(Dev, &Code, &Msg, &MsgLen)) && Code == REPORT_IDENTIFY && MsgLen >= 2U) {
            RtlCopyMemory(&Dev->Id, Msg, (MsgLen < sizeof(Dev->Id)) ? MsgLen : sizeof(Dev->Id));
            FreeMem(Msg);
        } else {
            FreeMem(Msg);
            (VOID)TcmCommand(Dev, CMD_IDENTIFY, NULL, 0, NULL, NULL, 1000);
        }
        if (Dev->Id.Mode == MODE_ROMBOOTLOADER) {
            (VOID)TcmPerformHdl(Dev);
        }
    }

    Status = TcmBringUpTouch(Dev);
    if (!NT_SUCCESS(Status)) {
        /* Try one full reset + HDL recovery */
        Td4160HwReset(Dev);
        (VOID)TcmCommand(Dev, CMD_IDENTIFY, NULL, 0, NULL, NULL, 1000);
        if (Dev->Id.Mode == MODE_ROMBOOTLOADER) {
            (VOID)TcmPerformHdl(Dev);
        }
        Status = TcmBringUpTouch(Dev);
    }

    while (KeWaitForSingleObject(&Dev->StopEvent, Executive, KernelMode, FALSE, &Wait10Ms) == STATUS_TIMEOUT) {
        BOOLEAN Active = FALSE;
        ULONG   X = 0, Y = 0;

        if (!NT_SUCCESS(Status)) continue;
        if (!Td4160IrqAsserted(Dev)) continue;

        Msg = NULL; MsgLen = 0; Code = 0;
        if (NT_SUCCESS(TcmReadMessage(Dev, &Code, &Msg, &MsgLen))) {
            if (Code == REPORT_TOUCH && Msg != NULL && MsgLen > 0) {
                BOOLEAN Changed;
                ParseTouchReport(Dev, Msg, MsgLen, &Active, &X, &Y);
                Changed = (Active != Dev->LastActive) || (Active && (X != Dev->LastX || Y != Dev->LastY));
                if (Active) {
                    Dev->LastX = X;
                    Dev->LastY = Y;
                }
                if (Changed) {
                    Td4160SubmitHidReport(Dev, Active, Active ? X : Dev->LastX, Active ? Y : Dev->LastY);
                }
                Dev->LastActive = Active;
            }
            FreeMem(Msg);
        }
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---------- WDM HID Minidriver Dispatch ---------- */

static VOID Td4160UnmapHardware(PTD4160_DEV_EXT Dev)
{
    if (Dev->Spi3Base)     { MmUnmapIoSpace(Dev->Spi3Base,     UMS9230_SPI3_SIZE);     Dev->Spi3Base     = NULL; }
    if (Dev->ApApbBase)    { MmUnmapIoSpace(Dev->ApApbBase,    UMS9230_AP_APB_SIZE);   Dev->ApApbBase    = NULL; }
    if (Dev->ApClkBase)    { MmUnmapIoSpace(Dev->ApClkBase,    UMS9230_AP_CLK_SIZE);   Dev->ApClkBase    = NULL; }
    if (Dev->AonApbBase)   { MmUnmapIoSpace(Dev->AonApbBase,   UMS9230_AON_APB_SIZE);  Dev->AonApbBase   = NULL; }
    if (Dev->EicBank2Base) { MmUnmapIoSpace(Dev->EicBank2Base, UMS9230_EIC_BANK2_SIZE); Dev->EicBank2Base = NULL; }
    if (Dev->ApGpioBase)   { MmUnmapIoSpace(Dev->ApGpioBase,   UMS9230_AP_GPIO_SIZE);  Dev->ApGpioBase   = NULL; }
}

static NTSTATUS Td4160MapHardware(PTD4160_DEV_EXT Dev)
{
    PHYSICAL_ADDRESS Pa;

    Pa.QuadPart = UMS9230_SPI3_PHYS;
    Dev->Spi3Base = (PUCHAR)MmMapIoSpaceEx(Pa, UMS9230_SPI3_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = UMS9230_AP_APB_PHYS;
    Dev->ApApbBase = (PUCHAR)MmMapIoSpaceEx(Pa, UMS9230_AP_APB_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = UMS9230_AP_CLK_PHYS;
    Dev->ApClkBase = (PUCHAR)MmMapIoSpaceEx(Pa, UMS9230_AP_CLK_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = UMS9230_AON_APB_PHYS;
    Dev->AonApbBase = (PUCHAR)MmMapIoSpaceEx(Pa, UMS9230_AON_APB_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = UMS9230_EIC_BANK2_PHYS;
    Dev->EicBank2Base = (PUCHAR)MmMapIoSpaceEx(Pa, UMS9230_EIC_BANK2_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = UMS9230_AP_GPIO_PHYS;
    Dev->ApGpioBase = (PUCHAR)MmMapIoSpaceEx(Pa, UMS9230_AP_GPIO_SIZE, PAGE_READWRITE | PAGE_NOCACHE);

    if (!Dev->Spi3Base || !Dev->ApApbBase || !Dev->ApClkBase ||
        !Dev->AonApbBase || !Dev->EicBank2Base || !Dev->ApGpioBase) {
        Td4160UnmapHardware(Dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

static VOID Td4160StopWorker(PTD4160_DEV_EXT Dev)
{
    PIRP Irp;

    if (Dev->WorkerThreadObj != NULL) {
        KeSetEvent(&Dev->StopEvent, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(Dev->WorkerThreadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Dev->WorkerThreadObj);
        Dev->WorkerThreadObj = NULL;
    }
    while ((Irp = IoCsqRemoveNextIrp(&Dev->ReadCsq, NULL)) != NULL) {
        Irp->IoStatus.Status      = STATUS_DEVICE_NOT_CONNECTED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
    FreeMem(Dev->ReportCfg);
    Dev->ReportCfg    = NULL;
    Dev->ReportCfgLen = 0;
    Dev->Started      = FALSE;
}

static NTSTATUS Td4160SyncCompletion(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(DevObj);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS Td4160Pnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PTD4160_DEV_EXT       Dev    = (PTD4160_DEV_EXT)HidExt->MiniDeviceExtension;
    PIO_STACK_LOCATION    Sp     = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS              Status;

    switch (Sp->MinorFunction) {
        case IRP_MN_START_DEVICE: {
            KEVENT Evt;
            HANDLE ThreadHandle = NULL;

            KeInitializeEvent(&Evt, NotificationEvent, FALSE);
            IoCopyCurrentIrpStackLocationToNext(Irp);
            IoSetCompletionRoutine(Irp, Td4160SyncCompletion, &Evt, TRUE, TRUE, TRUE);
            Status = IoCallDriver(Dev->NextDeviceObject, Irp);
            if (Status == STATUS_PENDING) {
                KeWaitForSingleObject(&Evt, Executive, KernelMode, FALSE, NULL);
                Status = Irp->IoStatus.Status;
            }
            if (NT_SUCCESS(Status)) {
                Status = Td4160MapHardware(Dev);
                if (NT_SUCCESS(Status)) {
                    KeResetEvent(&Dev->StopEvent);
                    Status = PsCreateSystemThread(&ThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                                  Td4160WorkerThread, Dev);
                    if (NT_SUCCESS(Status)) {
                        ObReferenceObjectByHandle(ThreadHandle, THREAD_ALL_ACCESS, *PsThreadType,
                                                  KernelMode, &Dev->WorkerThreadObj, NULL);
                        ZwClose(ThreadHandle);
                        Dev->Started = TRUE;
                    } else {
                        Td4160UnmapHardware(Dev);
                    }
                }
            }
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;
        }
        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
        case IRP_MN_REMOVE_DEVICE:
            Td4160StopWorker(Dev);
            Td4160UnmapHardware(Dev);
            break;
        default:
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Dev->NextDeviceObject, Irp);
}

static NTSTATUS Td4160Power(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(HidExt->NextDeviceObject, Irp);
}

static NTSTATUS Td4160SystemControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(HidExt->NextDeviceObject, Irp);
}

static NTSTATUS Td4160InternalIoctl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PTD4160_DEV_EXT       Dev    = (PTD4160_DEV_EXT)HidExt->MiniDeviceExtension;
    PIO_STACK_LOCATION    Sp     = IoGetCurrentIrpStackLocation(Irp);
    ULONG                 OutLen = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS              Status = STATUS_NOT_SUPPORTED;
    ULONG_PTR             Info   = 0;

    switch (Sp->Parameters.DeviceIoControl.IoControlCode) {
        case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
            if (OutLen < sizeof(gHidDescriptor) || Irp->UserBuffer == NULL) {
                Status = STATUS_BUFFER_TOO_SMALL;
            } else {
                RtlCopyMemory(Irp->UserBuffer, &gHidDescriptor, sizeof(gHidDescriptor));
                Info   = sizeof(gHidDescriptor);
                Status = STATUS_SUCCESS;
            }
            break;

        case IOCTL_HID_GET_REPORT_DESCRIPTOR:
            if (OutLen < sizeof(gHidReportDescriptor) || Irp->UserBuffer == NULL) {
                Status = STATUS_BUFFER_TOO_SMALL;
            } else {
                RtlCopyMemory(Irp->UserBuffer, gHidReportDescriptor, sizeof(gHidReportDescriptor));
                Info   = sizeof(gHidReportDescriptor);
                Status = STATUS_SUCCESS;
            }
            break;

        case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
            if (OutLen < sizeof(HID_DEVICE_ATTRIBUTES) || Irp->UserBuffer == NULL) {
                Status = STATUS_BUFFER_TOO_SMALL;
            } else {
                PHID_DEVICE_ATTRIBUTES Attr = (PHID_DEVICE_ATTRIBUTES)Irp->UserBuffer;
                RtlZeroMemory(Attr, sizeof(*Attr));
                Attr->Size          = sizeof(*Attr);
                Attr->VendorID      = 0x4F56; /* 'OV' */
                Attr->ProductID     = 0x4160; /* TD4160 */
                Attr->VersionNumber = 0x0100;
                Info   = sizeof(*Attr);
                Status = STATUS_SUCCESS;
            }
            break;

        case IOCTL_HID_GET_FEATURE: {
            PHID_XFER_PACKET Pkt = (PHID_XFER_PACKET)Irp->UserBuffer;
            if (Pkt != NULL && Pkt->reportId == REPORTID_MAX_COUNT &&
                Pkt->reportBuffer != NULL && Pkt->reportBufferLen >= 2) {
                Pkt->reportBuffer[0] = REPORTID_MAX_COUNT;
                Pkt->reportBuffer[1] = 1; /* 1 contact per report */
                Info   = 2;
                Status = STATUS_SUCCESS;
            } else {
                Status = STATUS_INVALID_DEVICE_REQUEST;
            }
            break;
        }

        case IOCTL_HID_READ_REPORT:
            IoMarkIrpPending(Irp);
            IoCsqInsertIrp(&Dev->ReadCsq, Irp, NULL);
            return STATUS_PENDING;

        case IOCTL_HID_ACTIVATE_DEVICE:
        case IOCTL_HID_DEACTIVATE_DEVICE:
            Status = STATUS_SUCCESS;
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }

    Irp->IoStatus.Status      = Status;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS Td4160AddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT FunctionalDeviceObject)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)FunctionalDeviceObject->DeviceExtension;
    PTD4160_DEV_EXT       Dev    = (PTD4160_DEV_EXT)HidExt->MiniDeviceExtension;

    UNREFERENCED_PARAMETER(DriverObject);

    RtlZeroMemory(Dev, sizeof(*Dev));
    Dev->DeviceObject     = FunctionalDeviceObject;
    Dev->NextDeviceObject = HidExt->NextDeviceObject;

    InitializeListHead(&Dev->ReadIrpList);
    KeInitializeSpinLock(&Dev->ReadLock);
    KeInitializeEvent(&Dev->StopEvent, NotificationEvent, FALSE);
    IoCsqInitialize(&Dev->ReadCsq,
                    CsqInsertIrp, CsqRemoveIrp, CsqPeekNextIrp,
                    CsqAcquireLock, CsqReleaseLock, CsqCompleteCanceledIrp);

    FunctionalDeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID Td4160Unload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    HID_MINIDRIVER_REGISTRATION Reg;

    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = Td4160InternalIoctl;
    DriverObject->MajorFunction[IRP_MJ_PNP]                     = Td4160Pnp;
    DriverObject->MajorFunction[IRP_MJ_POWER]                   = Td4160Power;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL]          = Td4160SystemControl;
    DriverObject->DriverExtension->AddDevice                    = Td4160AddDevice;
    DriverObject->DriverUnload                                  = Td4160Unload;

    RtlZeroMemory(&Reg, sizeof(Reg));
    Reg.Revision            = HID_REVISION;
    Reg.DriverObject        = DriverObject;
    Reg.RegistryPath        = RegistryPath;
    Reg.DeviceExtensionSize = sizeof(TD4160_DEV_EXT);
    Reg.DevicesArePolled    = FALSE;

    return HidRegisterMinidriver(&Reg);
}
