/** @file
  SprdGpioDxe.c

  GPIO / AP EIC / ADI / SC2730 PMIC EIC driver for Spreadtrum UMS9230 (QogirL6).

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Library/TimerLib.h>

#include "SprdAdi.h"
#include <Protocol/SprdGpioProtocol.h>

/* AP GPIO (DTS: /soc/aon/gpio@641b0000) */
#define AP_GPIO_BASE        0x641B0000
#define GPIO_GROUP_NR       16
#define REG_DATA            0x00
#define REG_DMSK            0x04
#define REG_DIR             0x08
#define REG_INEN            0x28
#define GPIO_GROUP_OFFSET   0x80

/* AP EIC Debounce (DTS: /soc/aon/gpio@64100000, 6 banks) */
#define EIC_PER_BANK_NR     8
#define EIC_BANK_NUM        6
#define EIC_DBNC_DATA       0x0
#define EIC_DBNC_DMSK       0x4

/* SC2730 PMIC EIC (DTS: /soc/aon/spi@64200000/pmic@0/gpio@280) */
#define PMIC_EIC_BASE       0x280
#define PMIC_EIC_ALL_MASK   0xFFFFU
#define PMIC_EIC_CTRL0      0x40U
#define PMIC_EIC_CTRL4      (PMIC_EIC_CTRL0 + (4U * 4U))

/* AON APB Gates (DTS: /soc/syscon@64000000) */
#define AON_APB_BASE        0x64000000U
#define AON_APB_SET_OFFSET  0x1000U
#define AON_APB_EB2         0x0008U
#define AON_APB_RTC_EB0     0x0018U
#define AON_EIC_EB          BIT10
#define AON_ADI_EB          BIT9
#define AON_EIC_RTC_EB      BIT5
#define AON_EIC_RTCDV5_EB   BIT6

/* Virtual GPIO ranges */
#define GPIO_AP_START       0x000
#define GPIO_AP_END         0x0FF
#define GPIO_EIC_START      0x120
#define GPIO_EIC_END        0x13F
#define GPIO_PMIC_EIC_START 0x140
#define GPIO_PMIC_EIC_END   0x14F

STATIC CONST UINT32 mEicBankBase[EIC_BANK_NUM] = {
  0x64100000,
  0x64110000,
  0x64120000,
  0x64130000,
  0x64140000,
  0x64150000
};

STATIC UINT32 ApGpioAddr (UINT32 Gpio, UINT32 Reg) {
  return AP_GPIO_BASE + (Gpio / GPIO_GROUP_NR) * GPIO_GROUP_OFFSET + Reg;
}

STATIC EFI_STATUS ApGpioRequest (UINT32 Gpio) {
  UINT32 Bit = 1U << (Gpio % GPIO_GROUP_NR);
  MmioOr32 (ApGpioAddr (Gpio, REG_DMSK), Bit);
  return EFI_SUCCESS;
}

STATIC BOOLEAN ApGpioGet (UINT32 Gpio) {
  ApGpioRequest (Gpio);
  UINT32 Val = MmioRead32 (ApGpioAddr (Gpio, REG_DATA));
  return (BOOLEAN)((Val >> (Gpio % GPIO_GROUP_NR)) & 1);
}

STATIC EFI_STATUS ApGpioSet (UINT32 Gpio, BOOLEAN Level) {
  UINT32 Bit = 1U << (Gpio % GPIO_GROUP_NR);
  if (Level) {
    MmioOr32 (ApGpioAddr (Gpio, REG_DATA), Bit);
  } else {
    MmioAnd32 (ApGpioAddr (Gpio, REG_DATA), ~Bit);
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS ApGpioDirectionInput (UINT32 Gpio) {
  UINT32 Bit = 1U << (Gpio % GPIO_GROUP_NR);
  ApGpioRequest (Gpio);
  MmioAnd32 (ApGpioAddr (Gpio, REG_DIR), ~Bit);
  MmioOr32 (ApGpioAddr (Gpio, REG_INEN), Bit);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS ApGpioDirectionOutput (UINT32 Gpio, BOOLEAN Level) {
  UINT32 Bit = 1U << (Gpio % GPIO_GROUP_NR);
  ApGpioRequest (Gpio);
  ApGpioSet (Gpio, Level);
  MmioAnd32 (ApGpioAddr (Gpio, REG_INEN), ~Bit);
  MmioOr32 (ApGpioAddr (Gpio, REG_DIR), Bit);
  return EFI_SUCCESS;
}

STATIC UINT32 ApEicAddr (UINT32 EicId) {
  UINT32 Bank = EicId / EIC_PER_BANK_NR;
  if (Bank >= EIC_BANK_NUM) return 0;
  return mEicBankBase[Bank];
}

STATIC EFI_STATUS ApEicRequest (UINT32 EicId) {
  UINT32 Base = ApEicAddr (EicId);
  if (Base == 0) return EFI_INVALID_PARAMETER;
  MmioOr32 (Base + EIC_DBNC_DMSK, 1U << (EicId % EIC_PER_BANK_NR));
  return EFI_SUCCESS;
}

STATIC BOOLEAN ApEicGet (UINT32 EicId) {
  UINT32 Base = ApEicAddr (EicId);
  if (Base == 0) return FALSE;
  ApEicRequest (EicId);
  UINT32 Val = MmioRead32 (Base + EIC_DBNC_DATA);
  return (BOOLEAN)((Val >> (EicId % EIC_PER_BANK_NR)) & 1);
}

STATIC EFI_STATUS ApEicDirectionInput (UINT32 EicId) {
  return ApEicRequest (EicId);
}

STATIC EFI_STATUS PmicEicRequest (UINT32 Eic) {
  UINT16 Mask;
  if (Eic >= 16) return EFI_INVALID_PARAMETER;
  Mask = AdiRead (PMIC_EIC_BASE + REG_DMSK);
  Mask |= (UINT16)(1U << Eic);
  AdiWrite (PMIC_EIC_BASE + REG_DMSK, Mask);
  return EFI_SUCCESS;
}

STATIC BOOLEAN PmicEicGet (UINT32 Eic) {
  UINT16 Data;
  if (Eic >= 16) return FALSE;
  PmicEicRequest (Eic);
  MicroSecondDelay (20);
  Data = AdiRead (PMIC_EIC_BASE + REG_DATA);
  MicroSecondDelay (20);
  Data = AdiRead (PMIC_EIC_BASE + REG_DATA);
  return (BOOLEAN)((Data >> Eic) & 1);
}

STATIC EFI_STATUS PmicEicDirectionInput (UINT32 Eic) {
  return PmicEicRequest (Eic);
}

/* SC2730 PMIC Watchdog (disarm bootloader-armed watchdog) */
#define PMIC_WDG_CTRL       0x08U
#define PMIC_WDG_LOCK       0x20U
#define PMIC_WDG_UNLOCK_KEY 0xE551U
#define PMIC_WDG_ARMED_MASK (BIT1 | BIT3)

STATIC VOID SprdDisarmPmicWatchdog (VOID) {
  STATIC CONST UINT16 WdgBases[2] = { 0x40U, 0x80U };
  UINTN i;

  for (i = 0; i < 2; i++) {
    UINT16 Ctrl = AdiRead ((UINT16)(WdgBases[i] + PMIC_WDG_CTRL));
    if (Ctrl & PMIC_WDG_ARMED_MASK) {
      AdiWrite ((UINT16)(WdgBases[i] + PMIC_WDG_LOCK), PMIC_WDG_UNLOCK_KEY);
      AdiWrite ((UINT16)(WdgBases[i] + PMIC_WDG_CTRL), (UINT16)(Ctrl & ~PMIC_WDG_ARMED_MASK));
      AdiWrite ((UINT16)(WdgBases[i] + PMIC_WDG_LOCK), (UINT16)(~PMIC_WDG_UNLOCK_KEY));
      DEBUG ((DEBUG_INFO, "[SprdGpioDxe] Disarmed SC2730 PMIC watchdog @0x%02x (was 0x%04x)\n", WdgBases[i], Ctrl));
    }
  }
}

STATIC VOID SprdGpioInit (VOID) {
  UINT32 Index;
  UINT16 Mask, NewMask;

  MmioWrite32 (AON_APB_BASE + AON_APB_EB2 + AON_APB_SET_OFFSET, AON_ADI_EB | AON_EIC_EB);
  MmioWrite32 (AON_APB_BASE + AON_APB_RTC_EB0 + AON_APB_SET_OFFSET, AON_EIC_RTC_EB | AON_EIC_RTCDV5_EB);

  SprdDisarmPmicWatchdog ();

  for (Index = 0; Index < EIC_BANK_NUM; Index++) {
    MmioOr32 (mEicBankBase[Index] + EIC_DBNC_DMSK, 0xFFU);
  }

  Mask = AdiRead (PMIC_EIC_BASE + REG_DMSK);
  NewMask = (UINT16)(Mask | PMIC_EIC_ALL_MASK);
  if (NewMask != Mask) {
    AdiWrite (PMIC_EIC_BASE + REG_DMSK, NewMask);
  }
  AdiWrite (PMIC_EIC_BASE + PMIC_EIC_CTRL4, 2U);
}

STATIC EFI_STATUS EFIAPI SprdSet (UINT32 Gpio, BOOLEAN Value) {
  if (Gpio >= GPIO_AP_START && Gpio <= GPIO_AP_END) return ApGpioSet (Gpio, Value);
  return EFI_UNSUPPORTED;
}

STATIC BOOLEAN EFIAPI SprdGet (UINT32 Gpio) {
  if (Gpio >= GPIO_AP_START && Gpio <= GPIO_AP_END) return ApGpioGet (Gpio);
  if (Gpio >= GPIO_EIC_START && Gpio <= GPIO_EIC_END) return ApEicGet (Gpio - GPIO_EIC_START);
  if (Gpio >= GPIO_PMIC_EIC_START && Gpio <= GPIO_PMIC_EIC_END) return PmicEicGet (Gpio - GPIO_PMIC_EIC_START);
  return FALSE;
}

STATIC EFI_STATUS EFIAPI SprdDirectionInput (UINT32 Gpio) {
  if (Gpio >= GPIO_AP_START && Gpio <= GPIO_AP_END) return ApGpioDirectionInput (Gpio);
  if (Gpio >= GPIO_EIC_START && Gpio <= GPIO_EIC_END) return ApEicDirectionInput (Gpio - GPIO_EIC_START);
  if (Gpio >= GPIO_PMIC_EIC_START && Gpio <= GPIO_PMIC_EIC_END) return PmicEicDirectionInput (Gpio - GPIO_PMIC_EIC_START);
  return EFI_UNSUPPORTED;
}

STATIC EFI_STATUS EFIAPI SprdDirectionOutput (UINT32 Gpio, BOOLEAN Value) {
  if (Gpio >= GPIO_AP_START && Gpio <= GPIO_AP_END) return ApGpioDirectionOutput (Gpio, Value);
  return EFI_INVALID_PARAMETER;
}

STATIC SPRD_GPIO_PROTOCOL mSprdGpio = {
  SPRD_GPIO_PROTOCOL_REVISION,
  SprdDirectionInput,
  SprdDirectionOutput,
  SprdGet,
  SprdSet
};

EFI_STATUS EFIAPI
SprdGpioEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HANDLE Handle = NULL;
  EFI_STATUS Status;

  SprdGpioInit ();

  Status = gBS->InstallProtocolInterface (
                  &Handle,
                  &gSprdGpioProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  &mSprdGpio
                  );
  DEBUG ((DEBUG_ERROR, "[SprdGpioDxe] Loaded (UMS9230)\n"));
  return Status;
}
