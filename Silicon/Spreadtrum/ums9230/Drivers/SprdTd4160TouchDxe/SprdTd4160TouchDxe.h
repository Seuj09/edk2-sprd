/** @file
  SprdTd4160TouchDxe.h

  OmniVision TD4160 TCM over Spreadtrum SPI3 definitions for UMS9230 / Infinix X6525.

  SPDX-License-Identifier: GPL-2.0-only
**/

#ifndef _SPRD_TD4160_TOUCH_DXE_H_
#define _SPRD_TD4160_TOUCH_DXE_H_

#include <Uefi.h>

/* Hardware bases (verified from live X6525 /proc/device-tree & ums9230-clk.c) */
#define UMS9230_AP_APB_BASE         0x20000000U
#define UMS9230_AP_APB_SET_OFFSET   0x1000U
#define UMS9230_AP_APB_SPI3_EB      BIT8
#define UMS9230_AP_APB_SPI3_LFIN_EB BIT21

#define UMS9230_AP_CLK_BASE         0x20010000U
#define UMS9230_AP_CLK_SPI3_CFG     0x58U      /* parent 0 = ext-26m, div = 0 -> 26 MHz */

#define UMS9230_SPI3_BASE           0x20150000U
#define UMS9230_SPI3_SRC_CLK_HZ     26000000U
#define UMS9230_SPI3_SPEED_HZ       6500000U   /* <= 8 MHz (ubl-max-freq 0x7a1200) */

#define UMS9230_AON_APB_BASE        0x64000000U
#define UMS9230_AON_APB_SET_OFFSET  0x1000U
#define UMS9230_AON_APB_EB1         0x04U
#define UMS9230_AON_APB_EB2         0x08U
#define UMS9230_AON_APB_RTC_EB0     0x18U
#define UMS9230_AON_GPIO_EB         BIT1
#define UMS9230_AON_EIC_EB          BIT10
#define UMS9230_AON_EIC_RTC_EB      BIT5
#define UMS9230_AON_EIC_RTCDV5_EB   BIT6

/* Reset: AP GPIO 145 (0x91), active-LOW */
#define UMS9230_AP_GPIO_BASE        0x641B0000U
#define TD4160_RESET_GPIO           145U

/* IRQ/ATTN: EIC_ASYNC 16 -> Bank 2 (0x641200A0), bit 0, DATA reg +0x1C, active-LOW */
#define TD4160_EIC_ASYNC_BANK2_BASE 0x641200A0U
#define SPRD_EIC_ASYNC_DATA_OFFSET  0x1CU
#define TD4160_EIC_ASYNC_BIT        BIT0

/* Embedded HDL firmware (HdlFirmware01.c) */
extern CONST UINT8 gTd4160HdlFirmware[];
extern CONST UINTN gTd4160HdlFirmwareSize;

/* SPI3 API (SprdSpi3.c) */
EFI_STATUS SprdSpi3Init (VOID);
EFI_STATUS SprdSpi3Write (IN CONST UINT8 *TxBuf, IN UINTN Len);
EFI_STATUS SprdSpi3Read  (OUT UINT8 *RxBuf, IN UINTN Len);

#endif
