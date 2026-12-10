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
#define HWRST_STATUS_NORMAL  0x40

STATIC UINTN      mAdiBase = (UINTN)ADI_BASE_PHYS;   /* virtual after SetVirtualAddressMap */
STATIC EFI_EVENT  mVirtualAddressChangeEvent;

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
  AdiWrite (PMIC_RST_STATUS, (UINT16)((V & ~0xFF) | HWRST_STATUS_NORMAL));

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
  return EFI_SUCCESS;
}
