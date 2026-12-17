/** @file
  SprdUfsDxe.c

  UFS host controller support for the Unisoc UMS9230 (T606 / QogirL6), for
  the generic MdeModulePkg UfsPassThruDxe.

  This driver publishes two protocols:

   - EDKII_UFS_HOST_CONTROLLER_PROTOCOL: MMIO access and (non-coherent) DMA
     helpers for the controller at 0x20200000, on a handle that carries a
     memory-mapped device path.

   - EDKII_UFS_HC_PLATFORM_PROTOCOL: the SoC specific parts of controller
     bring-up. They are a straight port of the stock Linux variant driver
     (ufs-sprd_qogirl6.ko, vendor_boot ramdisk of the X669 V562 firmware):

       ufs_sprd_reset_pre / ufs_sprd_reset   -> SprdUfsResetPre / SprdUfsReset
       ufs_sprd_hce_enable_notify (PRE)      -> PreHce  (reset sequence)
       ufs_sprd_hce_enable_notify (POST)     -> PostHce (vendor reg 0xFC)
       ufs_sprd_link_startup_notify (PRE)    -> PreLinkStartup (two DME_SETs)
       fixed HCI version 0x210 (quirk)       -> OverrideHcInfo

  Not ported (not needed to read the disk): HS-gear power mode change,
  hibern8 notifications, device quirks, RPMB/FFU ioctls.

  Status: written from disassembly, NOT yet tested on hardware.

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <PiDxe.h>
#include <Protocol/DevicePath.h>
#include <Protocol/UfsHostController.h>
#include <Protocol/UfsHostControllerPlatform.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "SprdUfsDxe.h"

//
// DMA mapping bookkeeping.
//
typedef struct {
  EDKII_UFS_HOST_CONTROLLER_OPERATION    Operation;
  VOID                                   *HostAddress;
  UINTN                                  NumberOfBytes;
} SPRD_UFS_MAP_INFO;

//
// Device path of the controller: memory mapped register window.
//
#pragma pack(1)
typedef struct {
  MEMMAP_DEVICE_PATH          MemMap;
  EFI_DEVICE_PATH_PROTOCOL    End;
} SPRD_UFS_DEVICE_PATH;
#pragma pack()

STATIC SPRD_UFS_DEVICE_PATH  mDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_MEMMAP_DP,
      { (UINT8)sizeof (MEMMAP_DEVICE_PATH), (UINT8)(sizeof (MEMMAP_DEVICE_PATH) >> 8) }
    },
    EfiMemoryMappedIO,
    UFS_HCI_BASE,
    UFS_HCI_BASE + UFS_HCI_SIZE - 1
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    { (UINT8)sizeof (EFI_DEVICE_PATH_PROTOCOL), (UINT8)(sizeof (EFI_DEVICE_PATH_PROTOCOL) >> 8) }
  }
};

STATIC CONST SPRD_UFS_SYSCON  mAonApbUfsEn      = SYSCON_AON_APB_UFS_EN;
STATIC CONST SPRD_UFS_SYSCON  mApAhbUfsClk      = SYSCON_AP_AHB_UFS_CLK;
STATIC CONST SPRD_UFS_SYSCON  mApApbUfsRst      = SYSCON_AP_APB_UFS_RST;
STATIC CONST SPRD_UFS_SYSCON  mApApbUfsEn       = SYSCON_AP_APB_UFS_EN;
STATIC CONST SPRD_UFS_SYSCON  mUfsRefclkOn      = SYSCON_UFS_REFCLK_ON;
STATIC CONST SPRD_UFS_SYSCON  mAhbUfsLp         = SYSCON_AHB_UFS_LP;
STATIC CONST SPRD_UFS_SYSCON  mAhbUfsForceIsol  = SYSCON_AHB_UFS_FORCE_ISOL;
STATIC CONST SPRD_UFS_SYSCON  mAhbUfsCb         = SYSCON_AHB_UFS_CB;
STATIC CONST SPRD_UFS_SYSCON  mAhbUfsIesEn      = SYSCON_AHB_UFS_IES_EN;
STATIC CONST SPRD_UFS_SYSCON  mAhbUfsCgPclkreq  = SYSCON_AHB_UFS_CG_PCLKREQ;
STATIC CONST SPRD_UFS_SYSCON  mApApbUfsGlbRst   = SYSCON_AP_APB_UFS_GLB_RST;

STATIC EFI_HANDLE  mHcHandle       = NULL;
STATIC EFI_HANDLE  mPlatformHandle = NULL;

/* -------------------------------------------------------------------------
 * Low level helpers
 * ------------------------------------------------------------------------- */

//
// regmap_update_bits (map, reg, mask, mask) / (map, reg, mask, 0)
//
STATIC
VOID
SysconSet (
  IN CONST SPRD_UFS_SYSCON  *Field
  )
{
  MmioOr32 (Field->Base + Field->Reg, Field->Mask);
}

STATIC
VOID
SysconClear (
  IN CONST SPRD_UFS_SYSCON  *Field
  )
{
  MmioAnd32 (Field->Base + Field->Reg, ~Field->Mask);
}

//
// PHY ("ufs_analog_reg") accessors.
//
STATIC
VOID
AnaOr (
  IN UINT32  Offset,
  IN UINT32  Bits
  )
{
  MmioOr32 (UFS_ANALOG_BASE + Offset, Bits);
}

STATIC
VOID
AnaAnd (
  IN UINT32  Offset,
  IN UINT32  Mask
  )
{
  MmioAnd32 (UFS_ANALOG_BASE + Offset, Mask);
}

//
// Replace the bits in FieldMask by Value (bfi / bfxil in the vendor code).
//
STATIC
VOID
AnaInsert (
  IN UINT32  Offset,
  IN UINT32  FieldMask,
  IN UINT32  Value
  )
{
  MmioAndThenOr32 (UFS_ANALOG_BASE + Offset, ~FieldMask, Value & FieldMask);
}

/* -------------------------------------------------------------------------
 * Vendor reset / PHY sequence (ufs-sprd_qogirl6.ko)
 * ------------------------------------------------------------------------- */

/**
  Enable the two AP_APB clock gates the kernel gets through the clock
  framework before touching the controller (ufs_reg_eb, ufs_en).
  The pclk/hclk muxes (AP_CLK) are left as the bootloader configured them.
**/
STATIC
VOID
SprdUfsEnableGates (
  VOID
  )
{
  MmioOr32 (
    AP_APB_BASE + AP_APB_UFS_GATE_OFFSET,
    AP_APB_UFS_EB_MASK | AP_APB_UFS_REG_EB_MASK
    );
}

/**
  ufs_sprd_reset_pre: called once from the variant init in the kernel.
**/
STATIC
VOID
SprdUfsResetPre (
  VOID
  )
{
  SysconSet (&mApAhbUfsClk);
  SysconSet (&mAonApbUfsEn);
  SysconSet (&mAhbUfsLp);
  SysconClear (&mAhbUfsForceIsol);

  //
  // aon_apb_reg + 0xF8 is the SoC version id; any non-zero value enables
  // the IES (input enable) control.
  //
  if (MmioRead32 (AON_APB_BASE + AON_APB_VERSION_ID_OFFSET) != 0) {
    SysconSet (&mAhbUfsIesEn);
  }
}

/**
  ufs_sprd_reset: full controller + PHY reset, run on every HCE enable.
  Order, delays and values are taken from the disassembly.
**/
STATIC
VOID
SprdUfsReset (
  VOID
  )
{
  UINT32  VersionId;

  VersionId = MmioRead32 (AON_APB_BASE + AON_APB_VERSION_ID_OFFSET);
  DEBUG ((DEBUG_INFO, "SprdUfs: hardware reset (version id %u)\n", VersionId));

  //
  // Controller enable / global reset pulse.
  //
  SysconClear (&mApApbUfsEn);
  SysconSet (&mApApbUfsGlbRst);
  MicroSecondDelay (10);
  SysconClear (&mApApbUfsGlbRst);
  SysconSet (&mApApbUfsEn);

  SysconSet (&mApAhbUfsClk);
  SysconSet (&mAonApbUfsEn);
  SysconSet (&mAhbUfsCb);

  //
  // PHY analog setup.
  //
  AnaAnd (0x68, (UINT32)~0x8);
  MicroSecondDelay (1000);
  AnaOr (0x68, 0x8);

  AnaOr (0xC01C, 0x1000000);
  AnaOr (0xC81C, 0x1000000);

  // The vendor code really does read-modify-write 0xC050 twice.
  AnaOr (0xC050, 0x30);
  AnaOr (0xC050, 0xC00);

  AnaInsert (0xC0C4, 0x00FFFFFF, 0x000C0C0C);
  AnaInsert (0xC8C4, 0x00FFFFFF, 0x000C0C0C);
  AnaInsert (0xC0CC, 0x00FFFFFF, 0x000D0D0D);
  AnaInsert (0xC8CC, 0x00FFFFFF, 0x000D0D0D);

  AnaOr (0xC08C, 0x8000);
  AnaOr (0xC88C, 0x8000);
  AnaOr (0xC088, 0x20000);
  AnaOr (0xC888, 0x20000);

  AnaInsert (0xC120, 0x0000FF00, 0x00004B00);
  AnaInsert (0xC920, 0x0000FF00, 0x00004B00);

  // new = 0x800000 | (old & 0xFFFF)
  MmioAndThenOr32 (UFS_ANALOG_BASE + 0xC0F0, 0x0000FFFF, 0x00800000);
  MmioAndThenOr32 (UFS_ANALOG_BASE + 0xC8F0, 0x0000FFFF, 0x00800000);

  //
  // Release isolation / enable clocks and low power controls.
  //
  SysconClear (&mAhbUfsCb);
  SysconSet (&mUfsRefclkOn);
  SysconSet (&mAhbUfsLp);
  SysconClear (&mAhbUfsForceIsol);

  // Controller soft reset pulse.
  SysconSet (&mApApbUfsRst);
  MicroSecondDelay (10);
  SysconClear (&mApApbUfsRst);

  SysconSet (&mAhbUfsIesEn);
  SysconSet (&mAhbUfsCgPclkreq);

  AnaOr (0x40, 0x100);
  MicroSecondDelay (2);
  AnaOr (0xF0, 0x40000);
  MicroSecondDelay (2);
  AnaAnd (0xC038, (UINT32)~0x1000000);
  MicroSecondDelay (2);

  if (VersionId == 1) {
    AnaInsert (0xC048, 0x00FF0000, 0x00D80000);
    AnaOr (0xC04C, 0x2000);
  }
}

/* -------------------------------------------------------------------------
 * EDKII_UFS_HC_PLATFORM_PROTOCOL
 * ------------------------------------------------------------------------- */

STATIC
EFI_STATUS
SprdUfsDmeSet (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Interface,
  IN UINT16                         Attribute,
  IN UINT16                         Selector,
  IN UINT32                         Value
  )
{
  EDKII_UIC_COMMAND  Command;

  Command.Opcode = UFS_UIC_DME_SET;
  Command.Arg1   = ((UINT32)Attribute << 16) | Selector;
  Command.Arg2   = ((UINT32)UFS_ATTR_SET_NOR & 0xFF) << 16;
  Command.Arg3   = Value;

  return Interface->UfsExecUicCommand (Interface, &Command);
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsOverrideHcInfo (
  IN     EFI_HANDLE         ControllerHandle,
  IN OUT EDKII_UFS_HC_INFO  *HcInfo
  )
{
  if (HcInfo == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // The stock driver sets UFSHCD_QUIRK_BROKEN_UFS_HCI_VERSION and returns a
  // fixed 0x210 (UFSHCI 2.1).
  //
  HcInfo->Version = SPRD_UFS_HCI_VERSION;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsCallback (
  IN     EFI_HANDLE                            ControllerHandle,
  IN     EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE  CallbackPhase,
  IN OUT VOID                                  *CallbackData
  )
{
  EFI_STATUS                     Status;
  EDKII_UFS_HC_DRIVER_INTERFACE  *Interface;

  Interface = (EDKII_UFS_HC_DRIVER_INTERFACE *)CallbackData;

  switch (CallbackPhase) {
    case EdkiiUfsHcPreHce:
      //
      // ufs_sprd_hce_enable_notify (PRE_CHANGE). The core writes HCE right
      // after this returns, as the kernel does.
      //
      SprdUfsReset ();
      return EFI_SUCCESS;

    case EdkiiUfsHcPostHce:
      //
      // ufs_sprd_hce_enable_notify (POST_CHANGE).
      //
      MmioWrite32 (UFS_HCI_BASE + UFS_REG_VENDOR_FC_OFFSET, UFS_REG_VENDOR_FC_VALUE);
      return EFI_SUCCESS;

    case EdkiiUfsHcPreLinkStartup:
      //
      // ufs_sprd_link_startup_notify (PRE_CHANGE).
      //
      if ((Interface == NULL) || (Interface->UfsExecUicCommand == NULL)) {
        return EFI_INVALID_PARAMETER;
      }

      Status = SprdUfsDmeSet (
                 Interface,
                 SPRD_UFS_VS_ATTR_D0A0,
                 0,
                 SPRD_UFS_VS_ATTR_D0A0_VAL
                 );
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "SprdUfs: DME_SET 0xD0A0 failed: %r\n", Status));
        return Status;
      }

      //
      // HCI 2.1 means local UniPro 1.6, so the vendor code always disables
      // LCC (only UniPro 1.41 skips this).
      //
      Status = SprdUfsDmeSet (Interface, PA_LOCAL_TX_LCC_ENABLE, 0, 0);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "SprdUfs: DME_SET PA_LOCAL_TX_LCC_ENABLE failed: %r\n", Status));
      }

      return Status;

    case EdkiiUfsHcPostLinkStartup:
      return EFI_SUCCESS;

    default:
      return EFI_INVALID_PARAMETER;
  }
}

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL  mPlatformProtocol = {
  EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION,
  SprdUfsOverrideHcInfo,
  SprdUfsCallback,
  //
  // Do not make UfsPassThru program bRefClkFreq; the bootloader already did.
  //
  EdkiiUfsCardRefClkFreqObsolete
};

/* -------------------------------------------------------------------------
 * EDKII_UFS_HOST_CONTROLLER_PROTOCOL
 * ------------------------------------------------------------------------- */

STATIC
EFI_STATUS
EFIAPI
SprdUfsGetMmioBar (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  OUT UINTN                               *MmioBar
  )
{
  if ((This == NULL) || (MmioBar == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *MmioBar = UFS_HCI_BASE;
  return EFI_SUCCESS;
}

//
// Common buffers (UTRD list, command descriptors) are made write-combined /
// non-cacheable so the CPU and the controller see the same data without
// explicit cache maintenance.
//
STATIC
EFI_STATUS
EFIAPI
SprdUfsAllocateBuffer (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  EFI_ALLOCATE_TYPE                   Type,
  IN  EFI_MEMORY_TYPE                     MemoryType,
  IN  UINTN                               Pages,
  OUT VOID                                **HostAddress,
  IN  UINT64                              Attributes
  )
{
  EFI_STATUS            Status;
  EFI_PHYSICAL_ADDRESS  Address;
  UINTN                 Size;

  if ((This == NULL) || (HostAddress == NULL) || (Pages == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Keep the buffer below 4 GiB so it is reachable whatever the 64-bit
  // addressing capability of the controller is.
  //
  Address = 0xFFFFFFFFULL;
  Status  = gBS->AllocatePages (AllocateMaxAddress, MemoryType, Pages, &Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Size = EFI_PAGES_TO_SIZE (Pages);

  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Address, Size);

  Status = gDS->SetMemorySpaceAttributes (Address, Size, EFI_MEMORY_WC);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "SprdUfs: cannot make DMA buffer non-cacheable: %r\n", Status));
    gBS->FreePages (Address, Pages);
    return Status;
  }

  ZeroMem ((VOID *)(UINTN)Address, Size);
  *HostAddress = (VOID *)(UINTN)Address;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsFreeBuffer (
  IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN UINTN                               Pages,
  IN VOID                                *HostAddress
  )
{
  if ((This == NULL) || (HostAddress == NULL) || (Pages == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  gDS->SetMemorySpaceAttributes (
         (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress,
         EFI_PAGES_TO_SIZE (Pages),
         EFI_MEMORY_WB
         );

  return gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress, Pages);
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsMap (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL   *This,
  IN     EDKII_UFS_HOST_CONTROLLER_OPERATION  Operation,
  IN     VOID                                 *HostAddress,
  IN OUT UINTN                                *NumberOfBytes,
  OUT    EFI_PHYSICAL_ADDRESS                 *DeviceAddress,
  OUT    VOID                                 **Mapping
  )
{
  SPRD_UFS_MAP_INFO  *Info;

  if ((This == NULL) || (HostAddress == NULL) || (NumberOfBytes == NULL) ||
      (DeviceAddress == NULL) || (Mapping == NULL) ||
      (Operation >= EdkiiUfsHcOperationMaximum))
  {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Identity mapped, 32-bit reachable memory only.
  //
  if (((UINTN)HostAddress + *NumberOfBytes) > SIZE_4GB) {
    return EFI_UNSUPPORTED;
  }

  Info = AllocatePool (sizeof (SPRD_UFS_MAP_INFO));
  if (Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Info->Operation     = Operation;
  Info->HostAddress   = HostAddress;
  Info->NumberOfBytes = *NumberOfBytes;

  if (Operation != EdkiiUfsHcOperationBusMasterCommonBuffer) {
    //
    // Make sure no dirty line gets evicted over data the controller writes,
    // and that data the controller reads is in memory.
    //
    WriteBackInvalidateDataCacheRange (HostAddress, *NumberOfBytes);
  }

  *DeviceAddress = (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress;
  *Mapping       = Info;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsUnmap (
  IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN VOID                                *Mapping
  )
{
  SPRD_UFS_MAP_INFO  *Info;

  if ((This == NULL) || (Mapping == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Info = (SPRD_UFS_MAP_INFO *)Mapping;

  if (Info->Operation == EdkiiUfsHcOperationBusMasterWrite) {
    InvalidateDataCacheRange (Info->HostAddress, Info->NumberOfBytes);
  }

  FreePool (Info);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsFlush (
  IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This
  )
{
  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  MemoryFence ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
SprdUfsMmioCheck (
  IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN UINT64                                    Offset,
  IN UINTN                                     Count,
  IN VOID                                      *Buffer,
  OUT UINTN                                    *Size
  )
{
  switch (Width) {
    case EfiUfsHcWidthUint8:
      *Size = 1;
      break;
    case EfiUfsHcWidthUint16:
      *Size = 2;
      break;
    case EfiUfsHcWidthUint32:
      *Size = 4;
      break;
    case EfiUfsHcWidthUint64:
      *Size = 8;
      break;
    default:
      return EFI_INVALID_PARAMETER;
  }

  if ((Buffer == NULL) || (Count == 0) || ((Offset & (*Size - 1)) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Offset >= UFS_HCI_SIZE) || (((UINT64)Count * *Size) > (UFS_HCI_SIZE - Offset))) {
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsMmioRead (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer
  )
{
  EFI_STATUS  Status;
  UINTN       Size;
  UINTN       Index;
  UINTN       Address;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = SprdUfsMmioCheck (Width, Offset, Count, Buffer, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Address = UFS_HCI_BASE + (UINTN)Offset;
  for (Index = 0; Index < Count; Index++, Address += Size) {
    switch (Width) {
      case EfiUfsHcWidthUint8:
        ((UINT8 *)Buffer)[Index] = MmioRead8 (Address);
        break;
      case EfiUfsHcWidthUint16:
        ((UINT16 *)Buffer)[Index] = MmioRead16 (Address);
        break;
      case EfiUfsHcWidthUint32:
        ((UINT32 *)Buffer)[Index] = MmioRead32 (Address);
        break;
      default:
        ((UINT64 *)Buffer)[Index] = MmioRead64 (Address);
        break;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SprdUfsMmioWrite (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer
  )
{
  EFI_STATUS  Status;
  UINTN       Size;
  UINTN       Index;
  UINTN       Address;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = SprdUfsMmioCheck (Width, Offset, Count, Buffer, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Address = UFS_HCI_BASE + (UINTN)Offset;
  for (Index = 0; Index < Count; Index++, Address += Size) {
    switch (Width) {
      case EfiUfsHcWidthUint8:
        MmioWrite8 (Address, ((UINT8 *)Buffer)[Index]);
        break;
      case EfiUfsHcWidthUint16:
        MmioWrite16 (Address, ((UINT16 *)Buffer)[Index]);
        break;
      case EfiUfsHcWidthUint32:
        MmioWrite32 (Address, ((UINT32 *)Buffer)[Index]);
        break;
      default:
        MmioWrite64 (Address, ((UINT64 *)Buffer)[Index]);
        break;
    }
  }

  return EFI_SUCCESS;
}

STATIC EDKII_UFS_HOST_CONTROLLER_PROTOCOL  mHostController = {
  SprdUfsGetMmioBar,
  SprdUfsAllocateBuffer,
  SprdUfsFreeBuffer,
  SprdUfsMap,
  SprdUfsUnmap,
  SprdUfsFlush,
  SprdUfsMmioRead,
  SprdUfsMmioWrite
};

/* -------------------------------------------------------------------------
 * Entry point
 * ------------------------------------------------------------------------- */

EFI_STATUS
EFIAPI
SprdUfsDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  //
  // The controller must be clocked and out of reset before UfsPassThru reads
  // CAP / VER, so do the kernel's probe-time work here: clock gates,
  // reset_pre, then a first reset.
  //
  SprdUfsEnableGates ();
  SprdUfsResetPre ();
  SprdUfsReset ();

  DEBUG ((
    DEBUG_INFO,
    "SprdUfs: CAP=0x%08x VER=0x%08x HCE=0x%x pclk_sel=0x%x hclk_sel=0x%x\n",
    MmioRead32 (UFS_HCI_BASE + 0x00),
    MmioRead32 (UFS_HCI_BASE + 0x08),
    MmioRead32 (UFS_HCI_BASE + UFS_REG_HCE_OFFSET),
    MmioRead32 (AP_CLK_BASE + AP_CLK_UFS_PCLK_SEL_OFFSET) & 0x7,
    MmioRead32 (AP_CLK_BASE + AP_CLK_UFS_HCLK_SEL_OFFSET) & 0x7
    ));

  //
  // Platform hooks first, so they exist when UfsPassThruDxe binds to the
  // controller handle.
  //
  Status = gBS->InstallProtocolInterface (
                  &mPlatformHandle,
                  &gEdkiiUfsHcPlatformProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  &mPlatformProtocol
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "SprdUfs: platform protocol install failed: %r\n", Status));
    return Status;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mHcHandle,
                  &gEfiDevicePathProtocolGuid,
                  &mDevicePath,
                  &gEdkiiUfsHostControllerProtocolGuid,
                  &mHostController,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "SprdUfs: host controller protocol install failed: %r\n", Status));
    gBS->UninstallProtocolInterface (
           mPlatformHandle,
           &gEdkiiUfsHcPlatformProtocolGuid,
           &mPlatformProtocol
           );
  }

  return Status;
}
