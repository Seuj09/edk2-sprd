/** @file
  SprdSpi3.c

  Minimal PIO driver for Spreadtrum UMS9230 SPI3 (@ 0x20150000),
  configured for SPI Mode 3 (CPOL=1, CPHA=1), 8-bit, 4-wire, CS0.
  Register map verified directly against android_kernel_ums9230/drivers/spi/spi-sprd.c.

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include "SprdTd4160TouchDxe.h"

#define SPRD_SPI_TXD              0x00U
#define SPRD_SPI_CLKD             0x04U
#define SPRD_SPI_CTL0             0x08U
#define SPRD_SPI_CTL1             0x0CU
#define SPRD_SPI_CTL2             0x10U
#define SPRD_SPI_CTL3             0x14U
#define SPRD_SPI_CTL4             0x18U
#define SPRD_SPI_CTL5             0x1CU
#define SPRD_SPI_INT_EN           0x20U
#define SPRD_SPI_INT_CLR          0x24U
#define SPRD_SPI_INT_RAW_STS      0x28U
#define SPRD_SPI_STS2             0x34U
#define SPRD_SPI_CTL6             0x40U
#define SPRD_SPI_FIFO_RST         0x48U
#define SPRD_SPI_CTL7             0x4CU
#define SPRD_SPI_CTL8             0x54U
#define SPRD_SPI_CTL9             0x58U
#define SPRD_SPI_CTL10            0x5CU
#define SPRD_SPI_CTL11            0x60U

/* CTL0 */
#define SPRD_SPI_NG_RX            BIT0
#define SPRD_SPI_NG_TX            BIT1
#define SPRD_SPI_CHNL_LEN_SHIFT   2U
#define SPRD_SPI_CHNL_LEN_MASK    (0x1FU << 2)
#define SPRD_SPI_CS0_VALID        BIT8
#define SPRD_SPI_CSN_MASK         (0xFU << 8)
#define SPRD_SPI_SCK_REV          BIT13

/* CTL1 */
#define SPRD_SPI_RX_MODE          BIT12
#define SPRD_SPI_TX_MODE          BIT13
#define SPRD_SPI_RTX_MD_MASK      (BIT12 | BIT13)
#define SPRD_SPI_DO_STAY_LASTBIT  (BIT14 | BIT15)

/* CTL2 */
#define SPRD_SPI_DMA_EN           BIT6

/* INT / STS */
#define SPRD_SPI_ALL_INT_CLR      0x33FU
#define SPRD_SPI_TX_END_IRQ       BIT8
#define SPRD_SPI_RX_END_IRQ       BIT9
#define SPRD_SPI_TX_BUSY          BIT8

#define SPRD_SPI_FIFO_SIZE        32U
#define SPRD_SPI_ITVL_NUM         0x09U

STATIC VOID
SpiCsAssert (
  BOOLEAN Assert
  )
{
  UINT32 Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL0);
  if (Assert) {
    Val &= ~SPRD_SPI_CS0_VALID;
  } else {
    Val |= SPRD_SPI_CSN_MASK;
  }
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL0, Val);
}

STATIC VOID
SpiResetFifo (
  VOID
  )
{
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_FIFO_RST, 1U);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_FIFO_RST, 0U);
}

STATIC VOID
SpiSetTxLen (
  UINT32 Len
  )
{
  UINT32 Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL8);
  Val = (Val & ~0xFU) | ((Len >> 16) & 0xFU);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL8, Val);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL9, Len & 0xFFFFU);
}

STATIC VOID
SpiSetRxLen (
  UINT32 Len
  )
{
  UINT32 Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL10);
  Val = (Val & ~0xFU) | ((Len >> 16) & 0xFU);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL10, Val);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL11, Len & 0xFFFFU);
}

STATIC EFI_STATUS
SpiWaitTxEnd (
  VOID
  )
{
  UINT32 Timeout;
  for (Timeout = 0; Timeout < 100000U; Timeout++) {
    if ((MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_RAW_STS) & SPRD_SPI_TX_END_IRQ) != 0) {
      break;
    }
    MicroSecondDelay (1);
  }
  if (Timeout >= 100000U) {
    return EFI_TIMEOUT;
  }
  for (Timeout = 0; Timeout < 100000U; Timeout++) {
    if ((MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_STS2) & SPRD_SPI_TX_BUSY) == 0) {
      break;
    }
    MicroSecondDelay (1);
  }
  if (Timeout >= 100000U) {
    return EFI_TIMEOUT;
  }
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_CLR, SPRD_SPI_TX_END_IRQ | SPRD_SPI_RX_END_IRQ);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
SpiWaitRxEnd (
  VOID
  )
{
  UINT32 Timeout;
  for (Timeout = 0; Timeout < 100000U; Timeout++) {
    if ((MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_RAW_STS) & SPRD_SPI_RX_END_IRQ) != 0) {
      MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_CLR, SPRD_SPI_TX_END_IRQ | SPRD_SPI_RX_END_IRQ);
      return EFI_SUCCESS;
    }
    MicroSecondDelay (1);
  }
  return EFI_TIMEOUT;
}

STATIC VOID
SpiEnterIdle (
  VOID
  )
{
  UINT32 Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL1);
  Val &= ~SPRD_SPI_RTX_MD_MASK;
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL1, Val);
}

EFI_STATUS
SprdSpi3Init (
  VOID
  )
{
  UINT32 ClkDiv;
  UINT32 Val;

  /* Enable SPI3 AP_APB clock gates */
  MmioWrite32 (
    UMS9230_AP_APB_BASE + UMS9230_AP_APB_SET_OFFSET,
    UMS9230_AP_APB_SPI3_EB | UMS9230_AP_APB_SPI3_LFIN_EB
    );
  /* Select ext-26m (parent 0, div 0 -> 26 MHz) for ap_spi3_clk */
  MmioWrite32 (UMS9230_AP_CLK_BASE + UMS9230_AP_CLK_SPI3_CFG, 0U);
  MicroSecondDelay (100);

  /* Disable interrupts & DMA */
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_EN, 0U);
  Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL2);
  Val &= ~SPRD_SPI_DMA_EN;
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL2, Val);

  /* Mode 3 (CPOL=1 -> SCK_REV, CPHA=1 -> NG_RX), 8-bit, CS deasserted */
  Val = SPRD_SPI_SCK_REV | SPRD_SPI_NG_RX | (8U << SPRD_SPI_CHNL_LEN_SHIFT) | SPRD_SPI_CSN_MASK;
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL0, Val);

  /* 4-wire mode, standard interval, FIFO thresholds */
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL5, SPRD_SPI_ITVL_NUM);
  Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL7);
  Val &= ~((0x7U << 3) | BIT15);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL7, Val);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL6, (2U << 8) | 8U);
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL3, (2U << 8) | 8U);

  /* prescale = src_clk / (2 * speed) - 1; 26MHz / (2 * 6.5MHz) - 1 = 1 */
  ClkDiv = (UMS9230_SPI3_SRC_CLK_HZ + (UMS9230_SPI3_SPEED_HZ * 2U) - 1U) /
           (UMS9230_SPI3_SPEED_HZ * 2U);
  if (ClkDiv > 0) {
    ClkDiv--;
  }
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CLKD, ClkDiv);

  SpiResetFifo ();
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_CLR, SPRD_SPI_ALL_INT_CLR);
  SpiEnterIdle ();

  return EFI_SUCCESS;
}

EFI_STATUS
SprdSpi3Write (
  IN CONST UINT8 *TxBuf,
  IN UINTN       Len
  )
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINTN      Offset = 0;
  UINT32     Val;

  if (TxBuf == NULL || Len == 0) {
    return EFI_INVALID_PARAMETER;
  }

  SpiResetFifo ();
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_CLR, SPRD_SPI_ALL_INT_CLR);

  Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL1);
  Val &= ~(SPRD_SPI_RTX_MD_MASK | SPRD_SPI_DO_STAY_LASTBIT);
  Val |= SPRD_SPI_TX_MODE | SPRD_SPI_DO_STAY_LASTBIT;
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL1, Val);

  SpiCsAssert (TRUE);

  while (Offset < Len) {
    UINT32 Chunk = (UINT32)((Len - Offset > SPRD_SPI_FIFO_SIZE) ? SPRD_SPI_FIFO_SIZE : (Len - Offset));
    UINT32 i;

    SpiSetTxLen (Chunk);
    for (i = 0; i < Chunk; i++) {
      MmioWrite8 (UMS9230_SPI3_BASE + SPRD_SPI_TXD, TxBuf[Offset + i]);
    }
    Status = SpiWaitTxEnd ();
    if (EFI_ERROR (Status)) {
      break;
    }
    Offset += Chunk;
  }

  SpiCsAssert (FALSE);
  SpiEnterIdle ();
  return Status;
}

EFI_STATUS
SprdSpi3Read (
  OUT UINT8 *RxBuf,
  IN  UINTN Len
  )
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINTN      Offset = 0;
  UINT32     Val;

  if (RxBuf == NULL || Len == 0) {
    return EFI_INVALID_PARAMETER;
  }

  SpiResetFifo ();
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_INT_CLR, SPRD_SPI_ALL_INT_CLR);

  /* Full-duplex TX+RX clocking out 0xFF dummy bytes (exact match to ovt-tcm-spi.c) */
  Val = MmioRead32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL1);
  Val &= ~(SPRD_SPI_RTX_MD_MASK | SPRD_SPI_DO_STAY_LASTBIT);
  Val |= SPRD_SPI_TX_MODE | SPRD_SPI_RX_MODE | SPRD_SPI_DO_STAY_LASTBIT;
  MmioWrite32 (UMS9230_SPI3_BASE + SPRD_SPI_CTL1, Val);

  SpiCsAssert (TRUE);

  while (Offset < Len) {
    UINT32 Chunk = (UINT32)((Len - Offset > SPRD_SPI_FIFO_SIZE) ? SPRD_SPI_FIFO_SIZE : (Len - Offset));
    UINT32 i;

    SpiSetTxLen (Chunk);
    SpiSetRxLen (Chunk);
    for (i = 0; i < Chunk; i++) {
      MmioWrite8 (UMS9230_SPI3_BASE + SPRD_SPI_TXD, 0xFFU);
    }
    Status = SpiWaitRxEnd ();
    if (EFI_ERROR (Status)) {
      break;
    }
    for (i = 0; i < Chunk; i++) {
      RxBuf[Offset + i] = MmioRead8 (UMS9230_SPI3_BASE + SPRD_SPI_TXD);
    }
    Offset += Chunk;
  }

  SpiCsAssert (FALSE);
  SpiEnterIdle ();
  return Status;
}
