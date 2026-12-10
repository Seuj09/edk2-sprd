/** @file
  SwitchSlotsApp.c - flips the active A/B slot in the AOSP bootloader_control
  (BCAB) block at offset 0x800 of the "misc" partition (same as
  "bootctl set-active-boot-slot"), then cold-resets.
**/

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>

#define BCAB_OFFSET  0x800
#define BCAB_MAGIC   0x42414342
#define BCAB_CRC_AT  28

STATIC
UINT32
SlotCrc32 (
  IN CONST UINT8  *D,
  IN UINTN        N
  )
{
  UINT32  C = 0xFFFFFFFF;
  UINTN   K;

  while (N--) {
    C ^= *D++;
    for (K = 0; K < 8; K++) {
      C = (C >> 1) ^ (0xEDB88320 & (0 - (C & 1)));
    }
  }

  return ~C;
}

STATIC
EFI_BLOCK_IO_PROTOCOL *
FindMisc (
  VOID
  )
{
  UINTN                  N = 0;
  UINTN                  I;
  EFI_HANDLE             *H = NULL;
  EFI_BLOCK_IO_PROTOCOL  *Ret = NULL;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &N, &H))) {
    return NULL;
  }

  for (I = 0; I < N && Ret == NULL; I++) {
    EFI_BLOCK_IO_PROTOCOL        *Bio = NULL;
    EFI_PARTITION_INFO_PROTOCOL  *Pi  = NULL;

    if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) || !Bio->Media->LogicalPartition) {
      continue;
    }

    if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiPartitionInfoProtocolGuid, (VOID **)&Pi)) || (Pi->Type != PARTITION_TYPE_GPT)) {
      continue;
    }

    if (StrCmp (Pi->Info.Gpt.PartitionName, L"misc") == 0) {
      Ret = Bio;
    }
  }

  FreePool (H);
  return Ret;
}

EFI_STATUS
EFIAPI
SwitchSlotsMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_BLOCK_IO_PROTOCOL  *Bio;
  UINT8                  *Buf;
  UINT8                  *B;
  UINT32                 Bs;
  UINT32                 Crc;
  UINT32                 Stored;
  UINT32                 Want = 0;
  UINTN                  Off;
  UINTN                  I;
  INTN                   Variant = -1;
  UINTN                  Cur;
  UINTN                  Target;
  EFI_STATUS             St;

  Print (L"Reboot to other slot\n");
  Bio = FindMisc ();
  if (Bio == NULL) {
    Print (L"misc partition not found\n");
    goto Fail;
  }

  Bs = Bio->Media->BlockSize;
  if ((Bs == 0) || (Bs > 65536)) {
    Print (L"bad misc block size\n");
    goto Fail;
  }

  Off = BCAB_OFFSET % Bs;
  Buf = AllocateZeroPool (Bs);
  if (Buf == NULL) {
    goto Fail;
  }

  St = Bio->ReadBlocks (Bio, Bio->Media->MediaId, BCAB_OFFSET / Bs, Bs, Buf);
  if (EFI_ERROR (St)) {
    Print (L"read misc failed: %r\n", St);
    goto Fail;
  }

  B = Buf + Off;
  if (ReadUnaligned32 ((CONST UINT32 *)(B + 4)) != BCAB_MAGIC) {
    Print (L"misc has no BCAB bootloader_control\n");
    goto Fail;
  }

  Stored = ReadUnaligned32 ((CONST UINT32 *)(B + BCAB_CRC_AT));
  Crc    = SlotCrc32 (B, BCAB_CRC_AT);
  if (Stored == Crc) {
    Variant = 0;
  } else if (Stored == ~Crc) {
    Variant = 1;
  } else if (Stored == SwapBytes32 (Crc)) {
    Variant = 2;
  } else if (Stored == SwapBytes32 (~Crc)) {
    Variant = 3;
  }

  if (Variant < 0) {
    Print (L"BCAB crc mismatch (%08x vs %08x), not touching misc\n", Stored, Crc);
    goto Fail;
  }

  Cur    = (B[1] == 'b') ? 1 : 0;
  Target = 1 - Cur;
  Print (L"active slot _%c -> _%c\n", Cur ? L'b' : L'a', Target ? L'b' : L'a');

  for (I = 0; I < 2; I++) {
    UINT8  *Si = B + 12 + I * 2;
    if (I == Target) {
      Si[0] = (UINT8)((7 << 4) | 15);
      Si[1] = 0;
    } else if ((Si[0] & 0x0F) > 14) {
      Si[0] = (UINT8)((Si[0] & 0xF0) | 14);
    }
  }

  B[0] = '_';
  B[1] = Target ? 'b' : 'a';
  B[2] = 0;
  B[3] = 0;
  Crc  = SlotCrc32 (B, BCAB_CRC_AT);
  switch (Variant) {
    case 0:  Want = Crc; break;
    case 1:  Want = ~Crc; break;
    case 2:  Want = SwapBytes32 (Crc); break;
    default: Want = SwapBytes32 (~Crc); break;
  }

  WriteUnaligned32 ((UINT32 *)(B + BCAB_CRC_AT), Want);
  St = Bio->WriteBlocks (Bio, Bio->Media->MediaId, BCAB_OFFSET / Bs, Bs, Buf);
  if (EFI_ERROR (St)) {
    Print (L"write misc failed: %r\n", St);
    goto Fail;
  }

  if (Bio->FlushBlocks != NULL) {
    Bio->FlushBlocks (Bio);
  }

  Print (L"done, rebooting...\n");
  gBS->Stall (1500000);
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_SUCCESS;

Fail:
  gBS->Stall (4000000);
  return EFI_ABORTED;
}
