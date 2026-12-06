/** @file
  SprdTd4160TouchDxe.c

  OmniVision TD4160 TCM SPI3 touchscreen DXE driver for Infinix Smart 8 (X6525 / UMS9230).
  Performs ROM-boot Host Download (HDL) using embedded hdl_firmware_01.img and
  exposes EFI_ABSOLUTE_POINTER_PROTOCOL for SimpleInit / UEFI.

  Ported from confirmed-working ovt-tcm-spi.c for X6525.

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/DevicePath.h>
#include <Guid/EventGroup.h>
#include "SprdTd4160TouchDxe.h"

/* TCM framing */
#define MSG_HEADER_SIZE               4U
#define MSG_MARKER                    0xA5U
#define MSG_PADDING                   0x5AU
#define MIN_READ_LEN                  9U
#define RD_CHUNK_SIZE                 256U
#define WR_CHUNK_SIZE                 256U

/* TCM commands */
#define CMD_CONTINUE_WRITE            0x01U
#define CMD_IDENTIFY                  0x02U
#define CMD_GET_APPLICATION_INFO      0x20U
#define CMD_GET_TOUCH_REPORT_CONFIG   0x25U
#define CMD_SET_TOUCH_REPORT_CONFIG   0x26U
#define CMD_DOWNLOAD_CONFIG           0x30U
#define CMD_ROMBOOT_RUN_BOOTLOADER_FW 0x42U
#define CMD_ROMBOOT_DOWNLOAD          0x45U

/* TCM status / report codes */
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

/* Touch report layout codes */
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

/* HDL image constants */
#define IMAGE_FILE_MAGIC              0x4818472BU
#define FLASH_AREA_MAGIC              0x7C05E516U
#define ROMBOOT_HDR_BYTES             14U
#define HDL_TOUCH_CONFIG              1U
#define HDL_DISPLAY_CONFIG            2U
#define HDL_OPEN_SHORT_CONFIG         3U

#define TD4160_POLL_PERIOD_100NS      100000U  /* 10 ms */
#define TD4160_MAX_OBJECTS            16U

#pragma pack(1)
typedef struct {
  UINT32 Magic;
  CHAR8  Id[16];
  UINT32 Flags;
  UINT32 FlashAddrWords;
  UINT32 Length;
  UINT32 Checksum;
} HDL_AREA_DESC;

typedef struct {
  UINT8  Version;
  UINT8  Mode;
  UINT8  PartNumber[16];
  UINT32 BuildId;
  UINT16 MaxWriteSize;
} TCM_IDENTIFY;

typedef struct {
  UINT16 Version;
  UINT16 Status;
  UINT16 StaticConfigSize;
  UINT16 DynamicConfigSize;
  UINT16 AppConfigStartWriteBlock;
  UINT16 AppConfigSize;
  UINT16 MaxTouchReportConfigSize;
  UINT16 MaxTouchReportPayloadSize;
  UINT8  CustomerConfigId[16];
  UINT16 MaxX;
  UINT16 MaxY;
  UINT16 MaxObjects;
  UINT16 NumOfButtons;
  UINT16 NumOfImageRows;
  UINT16 NumOfImageCols;
  UINT16 HasHybridData;
  UINT16 NumOfForceElecs;
} TCM_APP_INFO;

typedef struct {
  VENDOR_DEVICE_PATH       Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} TD4160_DEVICE_PATH;
#pragma pack()

typedef struct {
  CONST UINT8 *Data;
  UINT32      Size;
} FW_AREA;

typedef struct {
  UINT8  Status;
  UINT32 X;
  UINT32 Y;
} TOUCH_OBJ;

typedef struct {
  EFI_HANDLE                    Handle;
  EFI_ABSOLUTE_POINTER_PROTOCOL AbsPtr;
  EFI_ABSOLUTE_POINTER_MODE     Mode;
  EFI_ABSOLUTE_POINTER_STATE    State;
  EFI_EVENT                     PollTimer;
  EFI_EVENT                     ExitBootServices;

  BOOLEAN                       StateChanged;
  BOOLEAN                       LastActive;
  UINT32                        LastX;
  UINT32                        LastY;
  BOOLEAN                       PollInProgress;
  BOOLEAN                       Exiting;

  TCM_IDENTIFY                  Id;
  UINT32                        WrChunk;
  UINT16                        FwStatus;
  FW_AREA                       AppCode;
  FW_AREA                       AppCfg;
  FW_AREA                       DispCfg;
  FW_AREA                       OsCfg;

  UINT32                        MaxX;
  UINT32                        MaxY;
  UINT32                        MaxObjects;
  UINT8                         *ReportCfg;
  UINTN                         ReportCfgLen;
  TOUCH_OBJ                     Objs[TD4160_MAX_OBJECTS];
} TD4160_CTX;

STATIC TD4160_CTX *mCtx = NULL;

STATIC TD4160_DEVICE_PATH mTouchDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      { (UINT8)sizeof (VENDOR_DEVICE_PATH), (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8) }
    },
    { 0x41609230, 0x6525, 0x4c8d, { 0xa2, 0xb1, 0x7f, 0x1e, 0x65, 0x25, 0x41, 0x60 } }
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    { (UINT8)sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 }
  }
};

/* ---------- AP GPIO 145 (Reset) & EIC_ASYNC 16 (IRQ) ---------- */

STATIC VOID
ApGpioSetOutput (
  IN UINT32  Gpio,
  IN BOOLEAN High
  )
{
  UINT32 GroupBase = UMS9230_AP_GPIO_BASE + (Gpio / 16U) * 0x80U;
  UINT32 Bit       = 1U << (Gpio % 16U);

  MmioOr32 (GroupBase + 0x04U, Bit);   /* DMSK */
  if (High) {
    MmioOr32 (GroupBase + 0x00U, Bit); /* DATA */
  } else {
    MmioAnd32 (GroupBase + 0x00U, ~Bit);
  }
  MmioAnd32 (GroupBase + 0x28U, ~Bit); /* INEN off */
  MmioOr32 (GroupBase + 0x08U, Bit);   /* DIR = output */
}

STATIC VOID
Td4160GpioInit (
  VOID
  )
{
  MmioWrite32 (UMS9230_AON_APB_BASE + UMS9230_AON_APB_EB1 + UMS9230_AON_APB_SET_OFFSET, UMS9230_AON_GPIO_EB);
  MmioWrite32 (UMS9230_AON_APB_BASE + UMS9230_AON_APB_EB2 + UMS9230_AON_APB_SET_OFFSET, UMS9230_AON_EIC_EB);
  MmioWrite32 (
    UMS9230_AON_APB_BASE + UMS9230_AON_APB_RTC_EB0 + UMS9230_AON_APB_SET_OFFSET,
    UMS9230_AON_EIC_RTC_EB | UMS9230_AON_EIC_RTCDV5_EB
    );
}

STATIC BOOLEAN
Td4160IrqAsserted (
  VOID
  )
{
  UINT32 Data = MmioRead32 (TD4160_EIC_ASYNC_BANK2_BASE + SPRD_EIC_ASYNC_DATA_OFFSET);
  /* EIC_ASYNC 16 is active-LOW */
  return (BOOLEAN)((Data & TD4160_EIC_ASYNC_BIT) == 0U);
}

STATIC VOID
Td4160HwReset (
  VOID
  )
{
  /* Reset GPIO 145 is active-LOW: assert low 20 ms, release high, wait 200 ms */
  ApGpioSetOutput (TD4160_RESET_GPIO, FALSE);
  MicroSecondDelay (20000);
  ApGpioSetOutput (TD4160_RESET_GPIO, TRUE);
  MicroSecondDelay (200000);
}

STATIC BOOLEAN
Td4160WaitIrq (
  IN UINT32 TimeoutMs
  )
{
  UINT32 ElapsedUs = 0;
  UINT32 LimitUs   = TimeoutMs * 1000U;

  while (ElapsedUs < LimitUs) {
    if (Td4160IrqAsserted ()) {
      return TRUE;
    }
    MicroSecondDelay (100);
    ElapsedUs += 100;
  }
  return FALSE;
}

/* ---------- TCM SPI Framing ---------- */

STATIC EFI_STATUS
TcmReadMessage (
  IN  TD4160_CTX *Ctx,
  OUT UINT8      *Code,
  OUT UINT8      **Payload,
  OUT UINTN      *PayloadLen
  )
{
  UINT8      First[MIN_READ_LEN];
  UINT8      *Msg = NULL;
  UINT8      *Tmp = NULL;
  UINTN      Len, Total, Off, ChunkSpace, Remaining, Xfer;
  BOOLEAN    Retry = TRUE;
  EFI_STATUS Status;

  *Payload    = NULL;
  *PayloadLen = 0;

RetryRead:
  Status = SprdSpi3Read (First, MIN_READ_LEN);
  if (!EFI_ERROR (Status) && First[0] != MSG_MARKER) {
    Status = EFI_NOT_FOUND;
  }
  if (EFI_ERROR (Status)) {
    if (Retry) {
      Retry = FALSE;
      MicroSecondDelay (5000);
      goto RetryRead;
    }
    return Status;
  }

  *Code = First[1];
  Len   = (UINTN)First[2] | ((UINTN)First[3] << 8);

  if (*Code == STATUS_IDLE || *Code == STATUS_BUSY || *Code == STATUS_CONTINUED_READ) {
    return EFI_SUCCESS;
  }
  if (*Code == STATUS_INVALID && Retry) {
    Retry = FALSE;
    MicroSecondDelay (5000);
    goto RetryRead;
  }

  Total = MSG_HEADER_SIZE + Len + 1U;
  Msg = AllocateZeroPool (Total + 2U);
  if (Msg == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  CopyMem (Msg, First, (Total < MIN_READ_LEN) ? Total : MIN_READ_LEN);

  if (Total > MIN_READ_LEN) {
    if (Total - 1U == MIN_READ_LEN) {
      Msg[Total - 1U] = MSG_PADDING;
    } else {
      Remaining  = Total - MIN_READ_LEN;
      ChunkSpace = (Ctx->Id.Mode == MODE_ROMBOOTLOADER) ? Remaining : (RD_CHUNK_SIZE - 2U);
      Off        = MIN_READ_LEN;

      Tmp = AllocateZeroPool (ChunkSpace + 2U);
      if (Tmp == NULL) {
        FreePool (Msg);
        return EFI_OUT_OF_RESOURCES;
      }

      while (Remaining > 0) {
        Xfer = (Remaining < ChunkSpace) ? Remaining : ChunkSpace;
        if (Xfer == 1U) {
          Msg[Off++] = MSG_PADDING;
          Remaining--;
          continue;
        }
        Status = SprdSpi3Read (Tmp, Xfer + 2U);
        if (EFI_ERROR (Status) || Tmp[0] != MSG_MARKER || Tmp[1] != STATUS_CONTINUED_READ) {
          FreePool (Tmp);
          FreePool (Msg);
          return EFI_DEVICE_ERROR;
        }
        CopyMem (&Msg[Off], &Tmp[2], Xfer);
        Off       += Xfer;
        Remaining -= Xfer;
      }
      FreePool (Tmp);
    }
  }

  if (Msg[Total - 1U] != MSG_PADDING) {
    FreePool (Msg);
    return EFI_PROTOCOL_ERROR;
  }

  CopyMem (Msg, Msg + MSG_HEADER_SIZE, Len);
  *Payload    = Msg;
  *PayloadLen = Len;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
TcmWriteCommand (
  IN TD4160_CTX  *Ctx,
  IN UINT8       Cmd,
  IN CONST UINT8 *Payload OPTIONAL,
  IN UINTN       Len
  )
{
  UINTN      Remaining = Len + 2U;
  UINTN      ChunkSpace;
  UINTN      Idx = 0;
  UINTN      i;
  UINT8      *Buf;
  EFI_STATUS Status = EFI_SUCCESS;

  ChunkSpace = (Ctx->WrChunk >= 4U && Cmd != CMD_ROMBOOT_DOWNLOAD) ? (Ctx->WrChunk - 1U) : Remaining;
  Buf = AllocatePool (ChunkSpace + 1U);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (i = 0; Remaining > 0; i++) {
    UINTN Xfer = (Remaining < ChunkSpace) ? Remaining : ChunkSpace;
    if (i == 0) {
      Buf[0] = Cmd;
      Buf[1] = (UINT8)(Len & 0xFFU);
      Buf[2] = (UINT8)((Len >> 8) & 0xFFU);
      if (Xfer > 2U && Payload != NULL) {
        CopyMem (&Buf[3], Payload, Xfer - 2U);
      }
      Idx = (Xfer > 2U) ? (Xfer - 2U) : 0U;
    } else {
      Buf[0] = CMD_CONTINUE_WRITE;
      CopyMem (&Buf[1], Payload + Idx, Xfer);
      Idx += Xfer;
    }
    Status = SprdSpi3Write (Buf, Xfer + 1U);
    if (EFI_ERROR (Status)) {
      break;
    }
    Remaining -= Xfer;
    if (Remaining > 0) {
      MicroSecondDelay (600);
    }
  }

  FreePool (Buf);
  return Status;
}

STATIC EFI_STATUS
TcmCommand (
  IN  TD4160_CTX  *Ctx,
  IN  UINT8       Cmd,
  IN  CONST UINT8 *Payload OPTIONAL,
  IN  UINTN       Len,
  OUT UINT8       **Resp OPTIONAL,
  OUT UINTN       *RespLen OPTIONAL,
  IN  UINT32      TimeoutMs
  )
{
  EFI_STATUS Status;
  UINT32     Elapsed = 0;

  if (Resp != NULL) {
    *Resp = NULL;
  }
  if (RespLen != NULL) {
    *RespLen = 0;
  }

  Status = TcmWriteCommand (Ctx, Cmd, Payload, Len);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  while (Elapsed < TimeoutMs) {
    UINT8 *Msg = NULL;
    UINTN MsgLen = 0;
    UINT8 Code = 0;

    if (!Td4160WaitIrq (50)) {
      Elapsed += 50;
      /* Also probe SPI directly every 100ms in case IRQ edge/level was missed */
      if ((Elapsed % 100U) != 0) {
        continue;
      }
    }

    Status = TcmReadMessage (Ctx, &Code, &Msg, &MsgLen);
    if (EFI_ERROR (Status)) {
      MicroSecondDelay (5000);
      Elapsed += 5;
      continue;
    }
    if (Code == STATUS_IDLE || Code == STATUS_BUSY || Code == STATUS_CONTINUED_READ) {
      if (Msg != NULL) FreePool (Msg);
      MicroSecondDelay (2000);
      Elapsed += 2;
      continue;
    }

    if (Code == REPORT_IDENTIFY) {
      if (MsgLen >= 2U) {
        ZeroMem (&Ctx->Id, sizeof (Ctx->Id));
        CopyMem (&Ctx->Id, Msg, (MsgLen < sizeof (Ctx->Id)) ? MsgLen : sizeof (Ctx->Id));
      }
      if (Cmd == CMD_IDENTIFY || Cmd == CMD_ROMBOOT_RUN_BOOTLOADER_FW) {
        if (Resp != NULL) {
          *Resp = Msg;
          if (RespLen != NULL) *RespLen = MsgLen;
        } else if (Msg != NULL) {
          FreePool (Msg);
        }
        return EFI_SUCCESS;
      }
      if (Msg != NULL) FreePool (Msg);
      continue;
    }

    if (Code == REPORT_STATUS) {
      if (MsgLen >= 2U) {
        CopyMem (&Ctx->FwStatus, Msg, 2U);
      }
      if (Msg != NULL) FreePool (Msg);
      continue;
    }

    if (Code < REPORT_IDENTIFY) {
      if (Code == STATUS_OK) {
        if (Resp != NULL) {
          *Resp = Msg;
          if (RespLen != NULL) *RespLen = MsgLen;
        } else if (Msg != NULL) {
          FreePool (Msg);
        }
        return EFI_SUCCESS;
      }
      if (Msg != NULL) FreePool (Msg);
      DEBUG ((DEBUG_ERROR, "[TD4160] cmd 0x%02x failed code=0x%02x\n", Cmd, Code));
      return EFI_DEVICE_ERROR;
    }

    if (Msg != NULL) FreePool (Msg);
  }

  DEBUG ((DEBUG_ERROR, "[TD4160] cmd 0x%02x timed out\n", Cmd));
  return EFI_TIMEOUT;
}

/* ---------- HDL Firmware Parsing & Download ---------- */

STATIC EFI_STATUS
TcmParseHdlImage (
  IN OUT TD4160_CTX *Ctx
  )
{
  CONST UINT8 *Img  = gTd4160HdlFirmware;
  UINTN       Size  = gTd4160HdlFirmwareSize;
  UINT32      Magic, Areas, i;

  if (Size < 8U) {
    return EFI_INVALID_PARAMETER;
  }
  CopyMem (&Magic, Img, 4U);
  if (Magic != IMAGE_FILE_MAGIC) {
    return EFI_INVALID_PARAMETER;
  }
  CopyMem (&Areas, Img + 4U, 4U);
  if (Areas > (Size - 8U) / 4U) {
    return EFI_INVALID_PARAMETER;
  }

  for (i = 0; i < Areas; i++) {
    UINT32              Addr;
    CONST HDL_AREA_DESC *Desc;
    FW_AREA             *Dst = NULL;

    CopyMem (&Addr, Img + 8U + 4U * i, 4U);
    if (Addr > Size || (Size - Addr) < sizeof (HDL_AREA_DESC)) {
      return EFI_INVALID_PARAMETER;
    }
    Desc = (CONST HDL_AREA_DESC *)(Img + Addr);
    if (Desc->Magic != FLASH_AREA_MAGIC) {
      continue;
    }
    if (Desc->Length > (Size - Addr - sizeof (HDL_AREA_DESC))) {
      return EFI_INVALID_PARAMETER;
    }

    if (CompareMem (Desc->Id, "ROMBOOT_APP_CODE", 16) == 0) {
      Dst = &Ctx->AppCode;
    } else if (CompareMem (Desc->Id, "APP_CONFIG", 10) == 0) {
      Dst = &Ctx->AppCfg;
    } else if (CompareMem (Desc->Id, "DISPLAY", 7) == 0) {
      Dst = &Ctx->DispCfg;
    } else if (CompareMem (Desc->Id, "OPENSHORT", 9) == 0) {
      Dst = &Ctx->OsCfg;
    } else {
      continue;
    }
    Dst->Data = (CONST UINT8 *)(Desc + 1);
    Dst->Size = Desc->Length;
  }

  if (Ctx->AppCode.Size == 0 || Ctx->AppCfg.Size == 0) {
    return EFI_NOT_FOUND;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
TcmSendConfig (
  IN TD4160_CTX    *Ctx,
  IN UINT8         Type,
  IN CONST FW_AREA *Area
  )
{
  UINTN      Pad = 0;
  UINTN      Len;
  UINT8      *Buf;
  UINT8      *Resp = NULL;
  UINTN      RespLen = 0;
  EFI_STATUS Status;

  if (Area->Size == 0) {
    return EFI_INVALID_PARAMETER;
  }
  if (Type == HDL_TOUCH_CONFIG) {
    Pad = ((Area->Size + 7U) & ~7U) - Area->Size;
  }
  Len = Area->Size + 2U + Pad;
  Buf = AllocateZeroPool (Len);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Buf[0] = (((Ctx->FwStatus >> 3) & 0xFU) == 2U) ? 2U : 1U;
  Buf[1] = Type;
  CopyMem (&Buf[2], Area->Data, Area->Size);

  Status = TcmCommand (Ctx, CMD_DOWNLOAD_CONFIG, Buf, Len, &Resp, &RespLen, 3000);
  FreePool (Buf);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Resp != NULL) {
    if (RespLen >= 2U) {
      CopyMem (&Ctx->FwStatus, Resp, 2U);
    }
    FreePool (Resp);
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
TcmPerformHdl (
  IN OUT TD4160_CTX *Ctx
  )
{
  EFI_STATUS Status;
  UINT8      *Buf;
  UINTN      TotalLen;
  UINT32     WaitMs;
  UINTN      Guard;

  Status = TcmParseHdlImage (Ctx);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "[TD4160] HDL image parse failed: %r\n", Status));
    return Status;
  }

  TotalLen = Ctx->AppCode.Size + ROMBOOT_HDR_BYTES;
  Buf = AllocateZeroPool (TotalLen);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Buf[0] = (UINT8)(Ctx->AppCode.Size >> 16);
  CopyMem (Buf + ROMBOOT_HDR_BYTES, Ctx->AppCode.Data, Ctx->AppCode.Size);

  Ctx->WrChunk = 0;
  Status = TcmCommand (Ctx, CMD_ROMBOOT_DOWNLOAD, Buf, TotalLen, NULL, NULL, 5000);
  FreePool (Buf);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "[TD4160] ROMBOOT_DOWNLOAD failed: %r\n", Status));
    return Status;
  }

  Ctx->FwStatus = 0;
  Status = TcmCommand (Ctx, CMD_ROMBOOT_RUN_BOOTLOADER_FW, NULL, 0, NULL, NULL, 3000);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "[TD4160] RUN_BOOTLOADER_FW failed: %r\n", Status));
    return Status;
  }

  /* Wait for REPORT_STATUS requesting configs */
  for (WaitMs = 0; WaitMs < 2000U && Ctx->FwStatus == 0; WaitMs += 20U) {
    UINT8 *Msg = NULL;
    UINTN MsgLen = 0;
    UINT8 Code = 0;

    if (!Td4160WaitIrq (20)) {
      continue;
    }
    if (!EFI_ERROR (TcmReadMessage (Ctx, &Code, &Msg, &MsgLen))) {
      if (Code == REPORT_STATUS && MsgLen >= 2U) {
        CopyMem (&Ctx->FwStatus, Msg, 2U);
      }
      if (Msg != NULL) FreePool (Msg);
    }
  }

  /* Download requested config areas (need_app_config=BIT2, need_disp_config=BIT1, need_open_short=BIT7) */
  for (Guard = 0; Guard < 10U; Guard++) {
    BOOLEAN NeedDisp = (Ctx->FwStatus & BIT1) != 0;
    BOOLEAN NeedApp  = (Ctx->FwStatus & BIT2) != 0;
    BOOLEAN NeedOs   = ((Ctx->FwStatus & BIT7) != 0) && (Ctx->OsCfg.Size > 0);

    if (!NeedApp && !NeedDisp && !NeedOs) {
      break;
    }
    if (NeedApp) {
      Status = TcmSendConfig (Ctx, HDL_TOUCH_CONFIG, &Ctx->AppCfg);
    } else if (NeedDisp) {
      Status = TcmSendConfig (Ctx, HDL_DISPLAY_CONFIG, &Ctx->DispCfg);
    } else {
      Status = TcmSendConfig (Ctx, HDL_OPEN_SHORT_CONFIG, &Ctx->OsCfg);
    }
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "[TD4160] DOWNLOAD_CONFIG failed: %r\n", Status));
      return Status;
    }
  }

  return EFI_SUCCESS;
}

/* ---------- Touch Report Parsing ---------- */

STATIC BOOLEAN
ReadBits (
  IN  CONST UINT8 *Rep,
  IN  UINTN       RepLen,
  IN  UINTN       Offset,
  IN  UINTN       Bits,
  OUT UINT32      *Out
  )
{
  UINTN  BitOff  = Offset % 8U;
  UINTN  ByteOff = Offset / 8U;
  UINTN  Left    = Bits;
  UINT32 Val     = 0;

  if (Bits == 0 || Bits > 32U) {
    return FALSE;
  }
  if (Offset + Bits > RepLen * 8U) {
    *Out = 0;
    return TRUE;
  }
  while (Left > 0) {
    UINTN n = ((8U - BitOff) < Left) ? (8U - BitOff) : Left;
    UINT8 b = (UINT8)((Rep[ByteOff] >> BitOff) & (0xFFU >> (8U - n)));
    Val |= ((UINT32)b) << (Bits - Left);
    BitOff = 0;
    ByteOff++;
    Left -= n;
  }
  *Out = Val;
  return TRUE;
}

STATIC VOID
ParseTouchReport (
  IN  TD4160_CTX  *Ctx,
  IN  CONST UINT8 *Rep,
  IN  UINTN       Len,
  OUT BOOLEAN     *Active,
  OUT UINT32      *OutX,
  OUT UINT32      *OutY
  )
{
  CONST UINT8 *Cfg = Ctx->ReportCfg;
  UINTN       Idx = 0, Offset = 0, Obj = 0, Next = 0, LoopStart = 0;
  BOOLEAN     ActiveOnly = FALSE;
  UINT32      Data = 0;
  UINTN       i;

  *Active = FALSE;
  *OutX   = Ctx->LastX;
  *OutY   = Ctx->LastY;

  if (Cfg == NULL || Ctx->ReportCfgLen == 0) {
    return;
  }

  ZeroMem (Ctx->Objs, sizeof (Ctx->Objs));

  while (Idx < Ctx->ReportCfgLen) {
    UINT8 Code = Cfg[Idx++];
    UINTN Bits;

    switch (Code) {
      case TOUCH_END:
        goto Done;
      case TOUCH_FOREACH_ACTIVE_OBJECT:
        Obj        = 0;
        Next       = Idx;
        LoopStart  = Offset;
        ActiveOnly = TRUE;
        break;
      case TOUCH_FOREACH_OBJECT:
        Obj        = 0;
        Next       = Idx;
        ActiveOnly = FALSE;
        break;
      case TOUCH_FOREACH_END:
        if (ActiveOnly) {
          if (Offset < Len * 8U && Offset > LoopStart) {
            LoopStart = Offset;
            Idx       = Next;
          }
        } else {
          Obj++;
          if (Obj < Ctx->MaxObjects) {
            Idx = Next;
          }
        }
        break;
      case TOUCH_PAD_TO_NEXT_BYTE:
        Offset = (Offset + 7U) & ~7U;
        break;
      case TOUCH_TIMESTAMP:
      case TOUCH_OBJECT_N_INDEX:
      case TOUCH_OBJECT_N_CLASSIFICATION:
      case TOUCH_OBJECT_N_X_POSITION:
      case TOUCH_OBJECT_N_Y_POSITION:
      case TOUCH_OBJECT_N_Z:
      case TOUCH_OBJECT_N_X_WIDTH:
      case TOUCH_OBJECT_N_Y_WIDTH:
        if (Idx >= Ctx->ReportCfgLen) goto Done;
        Bits = Cfg[Idx++];
        if (!ReadBits (Rep, Len, Offset, Bits, &Data)) goto Done;
        Offset += Bits;
        if (Code == TOUCH_OBJECT_N_INDEX) {
          Obj = Data;
        } else if (Obj < TD4160_MAX_OBJECTS) {
          if (Code == TOUCH_OBJECT_N_CLASSIFICATION) Ctx->Objs[Obj].Status = (UINT8)Data;
          else if (Code == TOUCH_OBJECT_N_X_POSITION) Ctx->Objs[Obj].X = Data;
          else if (Code == TOUCH_OBJECT_N_Y_POSITION) Ctx->Objs[Obj].Y = Data;
        }
        break;
      default:
        if (Idx >= Ctx->ReportCfgLen) goto Done;
        Offset += Cfg[Idx++];
        break;
    }
  }

Done:
  for (i = 0; i < Ctx->MaxObjects && i < TD4160_MAX_OBJECTS; i++) {
    if (Ctx->Objs[i].Status == 1U || Ctx->Objs[i].Status == 2U) {
      *Active = TRUE;
      *OutX   = (Ctx->Objs[i].X <= Ctx->MaxX) ? Ctx->Objs[i].X : Ctx->MaxX;
      *OutY   = (Ctx->Objs[i].Y <= Ctx->MaxY) ? Ctx->Objs[i].Y : Ctx->MaxY;
      break;
    }
  }
}

/* ---------- Bring-up & AbsolutePointer Protocol ---------- */

STATIC EFI_STATUS
TcmBringUpTouch (
  IN OUT TD4160_CTX *Ctx
  )
{
  STATIC CONST UINT8 Layout[] = {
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
  EFI_STATUS   Status;
  UINT8        *Resp = NULL;
  UINTN        RespLen = 0;
  TCM_APP_INFO App;
  UINTN        Tries;
  UINT8        *CfgBuf;

  Status = TcmCommand (Ctx, CMD_IDENTIFY, NULL, 0, &Resp, &RespLen, 2000);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Resp != NULL) {
    CopyMem (&Ctx->Id, Resp, (RespLen < sizeof (Ctx->Id)) ? RespLen : sizeof (Ctx->Id));
    FreePool (Resp);
  }
  Ctx->WrChunk = (Ctx->Id.MaxWriteSize < WR_CHUNK_SIZE) ? Ctx->Id.MaxWriteSize : WR_CHUNK_SIZE;

  if (Ctx->Id.Mode != MODE_APPLICATION_FIRMWARE && Ctx->Id.Mode != MODE_HOSTDOWNLOAD_FIRMWARE) {
    DEBUG ((DEBUG_ERROR, "[TD4160] unexpected mode 0x%02x after HDL\n", Ctx->Id.Mode));
    return EFI_DEVICE_ERROR;
  }

  ZeroMem (&App, sizeof (App));
  for (Tries = 0; Tries < 20U; Tries++) {
    Resp = NULL;
    Status = TcmCommand (Ctx, CMD_GET_APPLICATION_INFO, NULL, 0, &Resp, &RespLen, 2000);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    ZeroMem (&App, sizeof (App));
    if (Resp != NULL) {
      CopyMem (&App, Resp, (RespLen < sizeof (App)) ? RespLen : sizeof (App));
      FreePool (Resp);
    }
    if (App.Status != 0x01U && App.Status != 0x02U) {
      break;
    }
    MicroSecondDelay (100000);
  }
  if (App.Status != APP_STATUS_OK || App.MaxX == 0 || App.MaxY == 0 || App.MaxObjects == 0) {
    return EFI_DEVICE_ERROR;
  }

  Ctx->MaxX       = App.MaxX;
  Ctx->MaxY       = App.MaxY;
  Ctx->MaxObjects = (App.MaxObjects < TD4160_MAX_OBJECTS) ? App.MaxObjects : TD4160_MAX_OBJECTS;

  /* Request 16-bit X/Y report layout so 5759x12895 coordinates never wrap at 4096 */
  if (App.MaxTouchReportConfigSize >= 128U) {
    CfgBuf = AllocateZeroPool (App.MaxTouchReportConfigSize);
    if (CfgBuf != NULL) {
      CopyMem (CfgBuf, Layout, sizeof (Layout));
      (VOID)TcmCommand (Ctx, CMD_SET_TOUCH_REPORT_CONFIG, CfgBuf, App.MaxTouchReportConfigSize, NULL, NULL, 2000);
      FreePool (CfgBuf);
    }
  }

  Resp = NULL;
  Status = TcmCommand (Ctx, CMD_GET_TOUCH_REPORT_CONFIG, NULL, 0, &Resp, &RespLen, 2000);
  if (EFI_ERROR (Status) || Resp == NULL || RespLen == 0) {
    if (Resp != NULL) FreePool (Resp);
    return EFI_DEVICE_ERROR;
  }

  Ctx->ReportCfg    = Resp;
  Ctx->ReportCfgLen = RespLen;

  DEBUG ((DEBUG_INFO, "[TD4160] Ready: %ux%u max_obj=%u cfg_len=%u\n",
          Ctx->MaxX, Ctx->MaxY, Ctx->MaxObjects, (UINT32)Ctx->ReportCfgLen));
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
Td4160Reset (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL *This,
  IN BOOLEAN                       ExtendedVerification
  )
{
  TD4160_CTX *Ctx = mCtx;
  if (Ctx == NULL) return EFI_DEVICE_ERROR;
  Ctx->StateChanged        = FALSE;
  Ctx->State.ActiveButtons = 0;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
Td4160GetState (
  IN  EFI_ABSOLUTE_POINTER_PROTOCOL *This,
  OUT EFI_ABSOLUTE_POINTER_STATE    *State
  )
{
  TD4160_CTX *Ctx = mCtx;
  if (Ctx == NULL || State == NULL) return EFI_INVALID_PARAMETER;
  if (!Ctx->StateChanged) return EFI_NOT_READY;
  CopyMem (State, &Ctx->State, sizeof (EFI_ABSOLUTE_POINTER_STATE));
  Ctx->StateChanged = FALSE;
  return EFI_SUCCESS;
}

STATIC VOID EFIAPI
Td4160WaitForInput (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  TD4160_CTX *Ctx = (TD4160_CTX *)Context;
  if (Ctx != NULL && Ctx->StateChanged) {
    gBS->SignalEvent (Event);
  }
}

STATIC VOID EFIAPI
Td4160PollCallback (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  TD4160_CTX *Ctx = (TD4160_CTX *)Context;
  UINT8      *Msg = NULL;
  UINTN      MsgLen = 0;
  UINT8      Code = 0;
  BOOLEAN    Active = FALSE;
  UINT32     X = 0, Y = 0;
  BOOLEAN    Changed;

  if (Ctx == NULL || Ctx->Exiting || Ctx->PollInProgress) {
    return;
  }
  if (!Td4160IrqAsserted ()) {
    return;
  }

  Ctx->PollInProgress = TRUE;
  if (!EFI_ERROR (TcmReadMessage (Ctx, &Code, &Msg, &MsgLen))) {
    if (Code == REPORT_TOUCH && Msg != NULL && MsgLen > 0) {
      ParseTouchReport (Ctx, Msg, MsgLen, &Active, &X, &Y);
      Changed = (Active != Ctx->LastActive) || (Active && (X != Ctx->LastX || Y != Ctx->LastY));
      if (Active) {
        Ctx->LastX = X;
        Ctx->LastY = Y;
      }
      if (Changed) {
        Ctx->State.CurrentX      = Active ? X : Ctx->LastX;
        Ctx->State.CurrentY      = Active ? Y : Ctx->LastY;
        Ctx->State.CurrentZ      = 0;
        Ctx->State.ActiveButtons = Active ? EFI_ABSP_TouchActive : 0U;
        Ctx->StateChanged        = TRUE;
        if (Ctx->AbsPtr.WaitForInput != NULL) {
          gBS->SignalEvent (Ctx->AbsPtr.WaitForInput);
        }
      }
      Ctx->LastActive = Active;
    }
    if (Msg != NULL) {
      FreePool (Msg);
    }
  }
  Ctx->PollInProgress = FALSE;
}

STATIC VOID EFIAPI
Td4160ExitBootServices (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  TD4160_CTX *Ctx = (TD4160_CTX *)Context;
  if (Ctx == NULL) return;
  Ctx->Exiting = TRUE;
  if (Ctx->PollTimer != NULL) {
    gBS->SetTimer (Ctx->PollTimer, TimerCancel, 0);
  }
}

EFI_STATUS EFIAPI
SprdTd4160TouchDxeInitialize (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  EFI_STATUS Status;
  TD4160_CTX *Ctx;
  UINT8      *Msg = NULL;
  UINTN      MsgLen = 0;
  UINT8      Code = 0;

  Ctx = AllocateZeroPool (sizeof (TD4160_CTX));
  if (Ctx == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Td4160GpioInit ();
  Status = SprdSpi3Init ();
  if (EFI_ERROR (Status)) {
    goto FailSoft;
  }

  Td4160HwReset ();

  /* Read initial IDENTIFY report after reset (or send CMD_IDENTIFY if missed) */
  if (!EFI_ERROR (TcmReadMessage (Ctx, &Code, &Msg, &MsgLen)) && Code == REPORT_IDENTIFY && MsgLen >= 2U) {
    CopyMem (&Ctx->Id, Msg, (MsgLen < sizeof (Ctx->Id)) ? MsgLen : sizeof (Ctx->Id));
    FreePool (Msg);
  } else {
    if (Msg != NULL) FreePool (Msg);
    Status = TcmCommand (Ctx, CMD_IDENTIFY, NULL, 0, &Msg, &MsgLen, 1000);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "[TD4160] No identify response: %r\n", Status));
      goto FailSoft;
    }
    if (Msg != NULL) {
      CopyMem (&Ctx->Id, Msg, (MsgLen < sizeof (Ctx->Id)) ? MsgLen : sizeof (Ctx->Id));
      FreePool (Msg);
    }
  }

  if (Ctx->Id.Mode == MODE_ROMBOOTLOADER) {
    Status = TcmPerformHdl (Ctx);
    if (EFI_ERROR (Status)) {
      goto FailSoft;
    }
  }

  Status = TcmBringUpTouch (Ctx);
  if (EFI_ERROR (Status)) {
    goto FailSoft;
  }

  Ctx->Mode.AbsoluteMinX = 0;
  Ctx->Mode.AbsoluteMinY = 0;
  Ctx->Mode.AbsoluteMinZ = 0;
  Ctx->Mode.AbsoluteMaxX = Ctx->MaxX;
  Ctx->Mode.AbsoluteMaxY = Ctx->MaxY;
  Ctx->Mode.AbsoluteMaxZ = 0;
  Ctx->Mode.Attributes   = 0;

  Ctx->AbsPtr.Reset    = Td4160Reset;
  Ctx->AbsPtr.GetState = Td4160GetState;
  Ctx->AbsPtr.Mode     = &Ctx->Mode;

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT, TPL_NOTIFY, Td4160WaitForInput,
                  Ctx, &Ctx->AbsPtr.WaitForInput
                  );
  if (EFI_ERROR (Status)) {
    goto FailSoft;
  }

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, Td4160PollCallback,
                  Ctx, &Ctx->PollTimer
                  );
  if (EFI_ERROR (Status)) {
    goto FailSoft;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL, TPL_CALLBACK, Td4160ExitBootServices,
                  Ctx, &gEfiEventExitBootServicesGuid, &Ctx->ExitBootServices
                  );
  if (EFI_ERROR (Status)) {
    goto FailSoft;
  }

  mCtx = Ctx;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Ctx->Handle,
                  &gEfiDevicePathProtocolGuid, &mTouchDevicePath,
                  &gEfiAbsolutePointerProtocolGuid, &Ctx->AbsPtr,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    mCtx = NULL;
    goto FailSoft;
  }

  gBS->SetTimer (Ctx->PollTimer, TimerPeriodic, TD4160_POLL_PERIOD_100NS);
  return EFI_SUCCESS;

FailSoft:
  DEBUG ((DEBUG_ERROR, "[TD4160] Touch init skipped (%r); continuing without touch\n", Status));
  if (Ctx->ReportCfg != NULL) FreePool (Ctx->ReportCfg);
  if (Ctx->PollTimer != NULL) gBS->CloseEvent (Ctx->PollTimer);
  if (Ctx->ExitBootServices != NULL) gBS->CloseEvent (Ctx->ExitBootServices);
  if (Ctx->AbsPtr.WaitForInput != NULL) gBS->CloseEvent (Ctx->AbsPtr.WaitForInput);
  FreePool (Ctx);
  return EFI_SUCCESS;
}
