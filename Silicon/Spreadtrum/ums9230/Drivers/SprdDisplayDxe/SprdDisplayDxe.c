/** @file
  SprdDisplayDxe.c

  Reconfigures DPU R5P0 Layer0 (UMS9230 / QogirL6) to ARGB8888
  and DSI DPI packet format to 24-bit RGB888.
  DPU base : 0x31000000 (sprd,qogirl6-dpu / dpu_r5p0)
  DSI base : 0x31100000 (sprd,qogirl6-dsi-host / dsi_ctrl_r1p0)

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/FrameBufferSerialPortLib.h>
#include <Uefi.h>

extern EFI_GUID gSprdDisplayReadyProtocolGuid;

#define DPU_BASE                  0x31000000UL
#define DPU_REG32(offset)         (*((volatile UINT32 *)(UINTN)(DPU_BASE + (offset))))

#define REG_DPU_CTRL              DPU_REG32(0x004)
#define REG_DPU_CFG0              DPU_REG32(0x008)
#define REG_PANEL_SIZE            DPU_REG32(0x020)
#define REG_BLEND_SIZE            DPU_REG32(0x024)
#define REG_BG_COLOR              DPU_REG32(0x02C)

#define LAYER_BASE(i)             (0x030 + (i) * 0x030)
#define REG_LAYER_ADDR0(i)        DPU_REG32(LAYER_BASE(i) + 0x000)
#define REG_LAYER_CTRL(i)         DPU_REG32(LAYER_BASE(i) + 0x010)
#define REG_LAYER_SIZE(i)         DPU_REG32(LAYER_BASE(i) + 0x014)
#define REG_LAYER_PITCH(i)        DPU_REG32(LAYER_BASE(i) + 0x018)
#define REG_LAYER_POS(i)          DPU_REG32(LAYER_BASE(i) + 0x01C)
#define REG_LAYER_ALPHA(i)        DPU_REG32(LAYER_BASE(i) + 0x020)
#define REG_LAYER_CROP_START(i)   DPU_REG32(LAYER_BASE(i) + 0x02C)

#define REG_DPU_INT_EN            DPU_REG32(0x1E0)
#define REG_DPU_INT_CLR           DPU_REG32(0x1E4)
#define REG_DPU_INT_RAW           DPU_REG32(0x1EC)

#define INT_DONE_MASK             (1U << 0)
#define INT_UPDATE_DONE_MASK      (1U << 4)
#define DPU_FMT_ARGB8888          3U
#define LAYER_CTRL_ARGB8888_NOBLEND  ((1U << 0) | (DPU_FMT_ARGB8888 << 4) | (1U << 2))

#define DSI_BASE                  0x31100000UL
#define DSI_DPI_COLOR_CODING      0x10
#define COLOR_CODE_24BIT          5

STATIC
BOOLEAN
DpuPollBit (
  IN volatile UINT32 *Reg,
  IN UINT32           Mask,
  IN UINT32           TimeoutMs
  )
{
  while (TimeoutMs--) {
    if ((*Reg) & Mask)
      return TRUE;
    gBS->Stall (1000);
  }
  return FALSE;
}

STATIC
VOID
ConfigureDisplay (
  IN UINT32 FbAddr,
  IN UINT32 Width,
  IN UINT32 Height
  )
{
  UINT32 PanelSize;
  UINT32 i;

  DEBUG ((DEBUG_INFO, "SprdDisplayDxe: Configuring UMS9230 DPU R5P0/DSI for ARGB8888 %ux%u\n", Width, Height));

  REG_DPU_INT_EN = 0;
  REG_DPU_INT_CLR = 0xFFFFFFFF;
  REG_DPU_CTRL |= (1U << 1);   // BIT_DPU_STOP
  DpuPollBit ((volatile UINT32 *)(UINTN)(DPU_BASE + 0x1EC), INT_DONE_MASK, 200);
  REG_DPU_INT_CLR = INT_DONE_MASK;

  MmioWrite32 (DSI_BASE + DSI_DPI_COLOR_CODING, COLOR_CODE_24BIT);

  for (i = 0; i < 8; i++) {
    REG_LAYER_CTRL (i) = 0;
  }

  PanelSize = ((Height & 0xFFFF) << 16) | (Width & 0xFFFF);
  REG_LAYER_ADDR0 (0)      = FbAddr;
  REG_LAYER_SIZE  (0)      = PanelSize;
  REG_LAYER_PITCH (0)      = Width;
  REG_LAYER_POS   (0)      = 0;
  REG_LAYER_CROP_START (0) = 0;
  REG_LAYER_ALPHA (0)      = 0xFF;
  REG_LAYER_CTRL  (0)      = LAYER_CTRL_ARGB8888_NOBLEND;

  REG_PANEL_SIZE = PanelSize;
  REG_BLEND_SIZE = PanelSize;
  REG_BG_COLOR   = 0;

  REG_DPU_CTRL |= (1U << 0);   // BIT_DPU_RUN
  gBS->Stall (50000);
  if (DpuPollBit ((volatile UINT32 *)(UINTN)(DPU_BASE + 0x1EC), INT_UPDATE_DONE_MASK, 100)) {
    REG_DPU_INT_CLR = INT_UPDATE_DONE_MASK;
  }
  DEBUG ((DEBUG_INFO, "SprdDisplayDxe: DPU R5P0 running in ARGB8888 mode\n"));
}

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

  if (!DisplayInitialized) {
    Status = gBS->InstallProtocolInterface (
                    &Handle,
                    &gSprdDisplayReadyProtocolGuid,
                    EFI_NATIVE_INTERFACE,
                    NULL
                    );
    ASSERT_EFI_ERROR (Status);
    return EFI_SUCCESS;
  }

  UINT32 FbAddr = FixedPcdGet32 (PcdMipiFrameBufferAddress);
  UINT32 Width  = FixedPcdGet32 (PcdMipiFrameBufferWidth);
  UINT32 Height = FixedPcdGet32 (PcdMipiFrameBufferHeight);
  UINT32 FbSize;

  if (FbAddr == 0 || Width == 0 || Height == 0) {
    return EFI_DEVICE_ERROR;
  }

  FbSize = Width * Height * 4;
  ZeroMem ((VOID *)(UINTN)FbAddr, FbSize);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)FbAddr, FbSize);

  ConfigureDisplay (FbAddr, Width, Height);

  Status = gBS->InstallProtocolInterface (
                  &Handle,
                  &gSprdDisplayReadyProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  NULL
                  );
  ASSERT_EFI_ERROR (Status);

  return EFI_SUCCESS;
}
