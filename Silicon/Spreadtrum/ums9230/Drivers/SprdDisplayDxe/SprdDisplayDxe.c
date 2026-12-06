/** @file
  SprdDisplayDxe.c

  UMS9230 (QogirL6) display handoff driver.
  The Infinix X6525 stock bootloader already initializes the TD4160 panel
  and leaves DPU R5P0 scanning out 0x9E000000 in 720x1612 a8r8g8b8 (32-bit).
  Do not stop or reconfigure DPU/DSI here; simply install the ready protocol.

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Uefi.h>

extern EFI_GUID gSprdDisplayReadyProtocolGuid;

EFI_STATUS
EFIAPI
SprdDisplayDxeInitialize (
  IN EFI_HANDLE           ImageHandle,
  IN EFI_SYSTEM_TABLE     *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle = NULL;
  BOOLEAN     DisplayInitialized = FixedPcdGetBool (PcdMipiDisplayInitialized);

  if (DisplayInitialized) {
    UINT32 FbAddr = FixedPcdGet32 (PcdMipiFrameBufferAddress);
    UINT32 Width  = FixedPcdGet32 (PcdMipiFrameBufferWidth);
    UINT32 Height = FixedPcdGet32 (PcdMipiFrameBufferHeight);

    if (FbAddr == 0 || Width == 0 || Height == 0) {
      return EFI_DEVICE_ERROR;
    }

    DEBUG ((DEBUG_INFO, "SprdDisplayDxe: Reusing stock U-Boot ARGB8888 FB @ 0x%x (%ux%u)\n", FbAddr, Width, Height));
  }

  Status = gBS->InstallProtocolInterface (
                  &Handle,
                  &gSprdDisplayReadyProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  NULL
                  );
  ASSERT_EFI_ERROR (Status);

  return EFI_SUCCESS;
}
