/** @file
  ResetSystemLib for UMS9230 that resets / powers off through the SC2730 PMIC
  over ADI, the way the stock Linux kernel does it (spi-sprd-adi restart
  handler and sc27xx-poweroff).

  The generic ArmSmcPsciResetSystemLib sends PSCI SYSTEM_RESET / SYSTEM_OFF
  to the Unisoc SML firmware, which does not implement them: UEFI and Windows
  just hang with a black screen. PSCI is only kept here as a last fallback.

  Works at runtime: the ADI MMIO range is marked EFI_MEMORY_RUNTIME and the
  base pointer is converted on SetVirtualAddressMap, so Windows can reboot
  and shut down through the UEFI runtime services.

  Based on SprdPmicResetSystemLib by Kyros70 (Kyros70/edk2_m5a, 20b2035b).
  Difference: ADI reads use the physical slave address (0x64220000 + Reg),
  like SprdAdi.c in SprdGpioDxe, instead of the bare register number.
**/

#include <PiDxe.h>

#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/ResetSystemLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include <Guid/EventGroup.h>
#include <Protocol/Reset.h>
#include <IndustryStandard/ArmStdSmc.h>

#define ADI_BASE_PHYS        0x64200000ULL
#define ADI_SIZE             0x100000ULL
#define ADI_CHANNEL_OFFSET   0x20000
#define ADI_SLAVE_PHYS       (ADI_BASE_PHYS + ADI_CHANNEL_OFFSET)  /* value the RD_CMD register expects */
#define ADI_RD_CMD           0x28
#define ADI_RD_DATA          0x2C
#define ADI_RD_BUSY          BIT31

/* SC2730 registers (kernel: spi-sprd-adi.c and sc27xx-poweroff.c) */
#define PMIC_PWR_PD_HW       0x1820
#define PMIC_SOFT_RST_HW     0x1824
#define PMIC_SLP_CTRL        0x1A48
#define PMIC_RST_STATUS      0x1BAC
#define PMIC_SWRST_CTRL0     0x1BF8
#define REG_RST_EN           BIT4
#define REG_SOFT_RST         BIT0
#define PWR_OFF_EN           BIT0
#define SLP_LDO_XTL_EN       BIT2
#define SLP_LDO_PD_EN        BIT0
#define HWRST_STATUS_RECOVERY     0x20   /* "recovery"    */
#define HWRST_STATUS_FASTBOOT     0x30   /* "bootloader"  */
#define HWRST_STATUS_NORMAL       0x40
#define HWRST_STATUS_AUTODLOADER  0xA0   /* "autodloader" (download / EDL) */

/*
  Reboot-reason codes the Unisoc bootloader reads back from PMIC RST_STATUS
  (same values the stock kernel's sprd-adi restart handler writes).
  Simple Init passes them like Qualcomm's ResetSystem data:
    recovery   -> ResetCold, data = L"RESET_PARAM"[12] + UINT8 1
    bootloader -> ResetCold, data = L"RESET_PARAM"[12] + UINT8 2
    EDL        -> ResetPlatformSpecific, data = L"EDL"
*/
#define RESET_PARAM_CHARS    12
#define RESET_PARAM_BDATA_OFFSET  (RESET_PARAM_CHARS * sizeof (CHAR16))
#define BDATA_RECOVERY       1
#define BDATA_FASTBOOT       2

STATIC UINTN             mAdiBase = (UINTN)ADI_BASE_PHYS;   /* virtual after SetVirtualAddressMap */
STATIC EFI_EVENT         mVirtualAddressChangeEvent;
STATIC UINT8             mRebootMode = HWRST_STATUS_NORMAL;
STATIC EFI_RESET_SYSTEM  mOrigResetSystem;
STATIC EFI_EVENT         mResetArchEvent;
STATIC VOID              *mResetArchReg;

STATIC
UINT16
AdiRead (
  IN UINT32  Reg
  )
{
  UINT32  Val;
  UINTN   Spin;

  MmioWrite32 (mAdiBase + ADI_RD_CMD, (UINT32)ADI_SLAVE_PHYS + Reg);
  Spin = 200000;
  do {
    Val = MmioRead32 (mAdiBase + ADI_RD_DATA);
  } while (((Val & ADI_RD_BUSY) != 0) && (--Spin != 0));

  return (UINT16)(Val & 0xFFFF);
}

STATIC
VOID
AdiWrite (
  IN UINT32  Reg,
  IN UINT16  Value
  )
{
  MmioWrite32 (mAdiBase + ADI_CHANNEL_OFFSET + Reg, Value);
  (VOID)AdiRead (PMIC_RST_STATUS);   /* read back: waits until the write went through ADI */
}

STATIC
VOID
SpinWait (
  VOID
  )
{
  UINTN  I;

  /* roughly a second or two of MMIO reads, no timer needed at runtime */
  for (I = 0; I < 3000000; I++) {
    (VOID)MmioRead32 (mAdiBase + ADI_RD_DATA);
  }
}

STATIC
VOID
PmicReboot (
  VOID
  )
{
  UINT16  V;

  V = AdiRead (PMIC_RST_STATUS);
  AdiWrite (PMIC_RST_STATUS, (UINT16)((V & ~0xFF) | mRebootMode));

  V = AdiRead (PMIC_SWRST_CTRL0);
  AdiWrite (PMIC_SWRST_CTRL0, (UINT16)(V | REG_RST_EN));

  V = AdiRead (PMIC_SOFT_RST_HW);
  AdiWrite (PMIC_SOFT_RST_HW, (UINT16)(V | REG_SOFT_RST));

  SpinWait ();
}

STATIC
VOID
PmicPowerOff (
  VOID
  )
{
  UINT16  V;

  V = AdiRead (PMIC_SLP_CTRL);
  AdiWrite (PMIC_SLP_CTRL, (UINT16)(V & ~SLP_LDO_XTL_EN));
  V = AdiRead (PMIC_SLP_CTRL);
  AdiWrite (PMIC_SLP_CTRL, (UINT16)(V & ~SLP_LDO_PD_EN));

  AdiWrite (PMIC_PWR_PD_HW, PWR_OFF_EN);

  SpinWait ();
}

/* Pick the PMIC reboot-reason code out of a ResetSystem() ResetData blob. */
STATIC
VOID
ParseResetData (
  IN UINTN  DataSize,
  IN VOID   *ResetData
  )
{
  CONST CHAR16  *W = ResetData;
  CONST UINT8   *B = ResetData;
  UINTN         I;
  STATIC CONST CHAR16  Param[] = L"RESET_PARAM";
  STATIC CONST CHAR16  Edl[]   = L"EDL";

  if ((ResetData == NULL) || (DataSize < sizeof (Edl) - sizeof (CHAR16))) {
    return;
  }

  /* Qualcomm style: L"RESET_PARAM" + UINT8 reason */
  if (DataSize > RESET_PARAM_BDATA_OFFSET) {
    for (I = 0; I < ARRAY_SIZE (Param) - 1; I++) {
      if (W[I] != Param[I]) {
        break;
      }
    }

    if (I == ARRAY_SIZE (Param) - 1) {
      if (B[RESET_PARAM_BDATA_OFFSET] == BDATA_RECOVERY) {
        mRebootMode = HWRST_STATUS_RECOVERY;
      } else if (B[RESET_PARAM_BDATA_OFFSET] == BDATA_FASTBOOT) {
        mRebootMode = HWRST_STATUS_FASTBOOT;
      }

      return;
    }
  }

  /* L"EDL" (no terminator required) */
  if ((DataSize >= 3 * sizeof (CHAR16)) && (W[0] == L'E') && (W[1] == L'D') && (W[2] == L'L')) {
    mRebootMode = HWRST_STATUS_AUTODLOADER;
  }
}

/*
  The generic ResetSystemRuntimeDxe drops ResetData for Cold/Warm resets, so
  wrap gRT->ResetSystem once the reset arch protocol exists to see it.
*/
STATIC
VOID
EFIAPI
ResetSystemHook (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  if ((ResetType != EfiResetShutdown) && (ResetData != NULL)) {
    ParseResetData (DataSize, ResetData);
  }

  mOrigResetSystem (ResetType, ResetStatus, DataSize, ResetData);
}

STATIC
VOID
EFIAPI
ResetArchNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VOID  *Unused;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiResetArchProtocolGuid, NULL, &Unused)) ||
      (mOrigResetSystem != NULL) || (gRT->ResetSystem == ResetSystemHook))
  {
    return;
  }

  mOrigResetSystem  = gRT->ResetSystem;
  gRT->ResetSystem  = ResetSystemHook;
  gRT->Hdr.CRC32    = 0;
  gBS->CalculateCrc32 (gRT, gRT->Hdr.HeaderSize, &gRT->Hdr.CRC32);
  gBS->CloseEvent (Event);
}

VOID
EFIAPI
ResetCold (
  VOID
  )
{
  PmicReboot ();
  ArmCallSmc0 (ARM_SMC_ID_PSCI_SYSTEM_RESET, NULL, NULL, NULL);
  CpuDeadLoop ();
}

VOID
EFIAPI
ResetWarm (
  VOID
  )
{
  ResetCold ();
}

VOID
EFIAPI
ResetShutdown (
  VOID
  )
{
  PmicPowerOff ();
  ArmCallSmc0 (ARM_SMC_ID_PSCI_SYSTEM_OFF, NULL, NULL, NULL);
  CpuDeadLoop ();
}

VOID
EFIAPI
ResetPlatformSpecific (
  IN UINTN  DataSize,
  IN VOID   *ResetData
  )
{
  ParseResetData (DataSize, ResetData);
  ResetCold ();
}

STATIC
VOID
EFIAPI
VirtualAddressChangeCallback (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  gRT->ConvertPointer (0, (VOID **)&mAdiBase);
  if (mOrigResetSystem != NULL) {
    gRT->ConvertPointer (0, (VOID **)&mOrigResetSystem);
  }
}

EFI_STATUS
EFIAPI
SprdPmicResetLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;

  /* Make the ADI registers reachable after ExitBootServices (Windows runtime calls) */
  Status = gDS->GetMemorySpaceDescriptor (ADI_BASE_PHYS, &Desc);
  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (
                    ADI_BASE_PHYS,
                    ADI_SIZE,
                    Desc.Attributes | EFI_MEMORY_RUNTIME
                    );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "SprdPmicReset: cannot mark ADI runtime: %r\n", Status));
    }
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  VirtualAddressChangeCallback,
                  NULL,
                  &gEfiEventVirtualAddressChangeGuid,
                  &mVirtualAddressChangeEvent
                  );
  ASSERT_EFI_ERROR (Status);

  /* Capture ResetData (recovery / bootloader / EDL) once ResetSystem is installed */
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, ResetArchNotify, NULL, &mResetArchEvent);
  if (!EFI_ERROR (Status)) {
    Status = gBS->RegisterProtocolNotify (&gEfiResetArchProtocolGuid, mResetArchEvent, &mResetArchReg);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "SprdPmicReset: reboot reason hook not installed: %r\n", Status));
  }

  return EFI_SUCCESS;
}
