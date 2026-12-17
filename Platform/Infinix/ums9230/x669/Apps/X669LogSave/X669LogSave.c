/** @file
  X669LogSave - storage diagnostic for the Infinix HOT 30i (X669) port.

  Walks every EFI_BLOCK_IO_PROTOCOL instance, records what the UFS stack
  found (size, GPT presence, partition names), dumps the UFS host controller
  registers, prints the report on screen and saves it as plain text into a
  scratch area inside the "boot_a"/"boot_b" partitions so it can be read back
  from Android:

    su -c "dd if=/dev/block/by-name/boot_a bs=1M skip=48 count=1 of=/sdcard/uefi_log_a.txt"

  The scratch area is at 48 MiB. The stock boot image uses only the first
  ~41 MiB of the 64 MiB partition and the AVB footer sits at the very end, so
  this area is unused padding in both the stock and the UEFI image.
  Writes go through the partition's own BlockIo, which is bounds-checked.
**/

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>
#include <Library/PrintLib.h>
#include <Library/IoLib.h>

#define LOG_OFFSET_BYTES   (48ULL * 1024 * 1024)
#define LOG_MAX_BYTES      0x10000
#define UFS_HCI_BASE       0x20200000ULL

STATIC CHAR8  *mLog;
STATIC UINTN  mLogLen;

STATIC
VOID
Out (
  IN CONST CHAR8  *Fmt,
  ...
  )
{
  VA_LIST  Args;

  if (mLogLen >= LOG_MAX_BYTES - 256) {
    return;
  }

  VA_START (Args, Fmt);
  mLogLen += AsciiVSPrint (mLog + mLogLen, LOG_MAX_BYTES - mLogLen, Fmt, Args);
  VA_END (Args);
}

STATIC
VOID
NameToAscii (
  IN  CONST CHAR16  *In,
  OUT CHAR8         *Out,
  IN  UINTN         OutSize
  )
{
  UINTN  I;

  for (I = 0; I + 1 < OutSize && In[I] != 0; I++) {
    Out[I] = (In[I] < 0x80) ? (CHAR8)In[I] : '?';
  }

  Out[I] = 0;
}

STATIC
VOID
ShowLog (
  VOID
  )
{
  CHAR16  Chunk[96];
  UINTN   I;
  UINTN   K = 0;

  // Print() truncates long strings, so push the log to the console in chunks.
  for (I = 0; I < mLogLen; I++) {
    Chunk[K++] = (CHAR16)(UINT8)mLog[I];
    if (K == ARRAY_SIZE (Chunk) - 1) {
      Chunk[K] = 0;
      gST->ConOut->OutputString (gST->ConOut, Chunk);
      K = 0;
    }
  }

  Chunk[K] = 0;
  gST->ConOut->OutputString (gST->ConOut, Chunk);
}

STATIC
BOOLEAN
IsBootName (
  IN CONST CHAR8  *N
  )
{
  return (AsciiStrCmp (N, "boot_a") == 0) || (AsciiStrCmp (N, "boot_b") == 0);
}

STATIC
VOID
SaveToBootPartition (
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN CONST CHAR8            *Name
  )
{
  EFI_STATUS  Status;
  UINT32      Bs   = Bio->Media->BlockSize;
  UINT64      Size = MultU64x32 (Bio->Media->LastBlock + 1, Bs);
  UINTN       Bytes;
  UINT8       *Buf;
  UINT8       *Chk;

  if (Size < LOG_OFFSET_BYTES + LOG_MAX_BYTES || Bio->Media->ReadOnly) {
    Print (L"  %a: too small or read-only, skipped\r\n", Name);
    return;
  }

  Bytes = (mLogLen + Bs - 1) / Bs * Bs;
  Buf   = AllocateZeroPool (Bytes);
  Chk   = AllocatePool (Bytes);
  if (Buf == NULL || Chk == NULL) {
    return;
  }

  CopyMem (Buf, mLog, mLogLen);

  Status = Bio->WriteBlocks (Bio, Bio->Media->MediaId, DivU64x32 (LOG_OFFSET_BYTES, Bs), Bytes, Buf);
  if (!EFI_ERROR (Status)) {
    Status = Bio->FlushBlocks (Bio);
  }

  if (!EFI_ERROR (Status)) {
    Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, DivU64x32 (LOG_OFFSET_BYTES, Bs), Bytes, Chk);
    if (!EFI_ERROR (Status) && CompareMem (Buf, Chk, Bytes) != 0) {
      Status = EFI_CRC_ERROR;
    }
  }

  Print (L"  %a: saved %u bytes at 48MiB -> %r\r\n", Name, (UINT32)mLogLen, Status);
  FreePool (Buf);
  FreePool (Chk);
}

EFI_STATUS
EFIAPI
X669LogSaveMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINTN       N = 0;
  UINTN       I;
  EFI_HANDLE  *H = NULL;
  EFI_STATUS  Status;
  UINT32      Hcs;

  mLog = AllocateZeroPool (LOG_MAX_BYTES);
  if (mLog == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Out ("X669LOG1\r\n");
  Out ("== UFS host controller (0x%lx) ==\r\n", UFS_HCI_BASE);
  Out ("CAP=%08x VER=%08x IS=%08x HCS=%08x HCE=%08x\r\n",
       MmioRead32 (UFS_HCI_BASE + 0x00), MmioRead32 (UFS_HCI_BASE + 0x08),
       MmioRead32 (UFS_HCI_BASE + 0x20), (Hcs = MmioRead32 (UFS_HCI_BASE + 0x30)),
       MmioRead32 (UFS_HCI_BASE + 0x34));
  Out ("HCS: DP(device present)=%u UTRLRDY=%u UTMRLRDY=%u UCRDY=%u\r\n",
       Hcs & 1, (Hcs >> 1) & 1, (Hcs >> 2) & 1, (Hcs >> 3) & 1);

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &N, &H);
  Out ("== BlockIo handles: %u (%r) ==\r\n", (UINT32)N, Status);

  for (I = 0; !EFI_ERROR (Status) && I < N; I++) {
    EFI_BLOCK_IO_PROTOCOL        *Bio = NULL;
    EFI_PARTITION_INFO_PROTOCOL  *Pi  = NULL;
    CHAR8                        PName[40];

    if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) || (Bio->Media == NULL)) {
      continue;
    }

    PName[0] = 0;
    if (!EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiPartitionInfoProtocolGuid, (VOID **)&Pi)) &&
        (Pi->Type == PARTITION_TYPE_GPT))
    {
      NameToAscii (Pi->Info.Gpt.PartitionName, PName, sizeof (PName));
    }

    Out ("[%02u] present=%u logical=%u ro=%u bs=%u last=0x%lx (%lu MiB) name='%a'\r\n",
         (UINT32)I, Bio->Media->MediaPresent, Bio->Media->LogicalPartition, Bio->Media->ReadOnly,
         Bio->Media->BlockSize, Bio->Media->LastBlock,
         RShiftU64 (MultU64x32 (Bio->Media->LastBlock + 1, Bio->Media->BlockSize), 20), PName);

    if (Bio->Media->MediaPresent && !Bio->Media->LogicalPartition && (Bio->Media->BlockSize >= 512)) {
      UINT8       *B = AllocatePool (Bio->Media->BlockSize);
      EFI_STATUS  S;

      if (B != NULL) {
        S = Bio->ReadBlocks (Bio, Bio->Media->MediaId, 1, Bio->Media->BlockSize, B);
        if (EFI_ERROR (S)) {
          Out ("     read LBA1 -> %r\r\n", S);
        } else {
          Out ("     LBA1 sig='%c%c%c%c%c%c%c%c' %a\r\n",
               B[0] >= 32 && B[0] < 127 ? B[0] : '.', B[1] >= 32 && B[1] < 127 ? B[1] : '.',
               B[2] >= 32 && B[2] < 127 ? B[2] : '.', B[3] >= 32 && B[3] < 127 ? B[3] : '.',
               B[4] >= 32 && B[4] < 127 ? B[4] : '.', B[5] >= 32 && B[5] < 127 ? B[5] : '.',
               B[6] >= 32 && B[6] < 127 ? B[6] : '.', B[7] >= 32 && B[7] < 127 ? B[7] : '.',
               (CompareMem (B, "EFI PART", 8) == 0) ? "<== GPT HEADER FOUND" : "(no GPT here)");
        }

        FreePool (B);
      }
    }
  }

  ShowLog ();
  Print (L"Saving log to boot_a / boot_b @48MiB...\r\n");

  for (I = 0; !EFI_ERROR (Status) && I < N; I++) {
    EFI_BLOCK_IO_PROTOCOL        *Bio = NULL;
    EFI_PARTITION_INFO_PROTOCOL  *Pi  = NULL;
    CHAR8                        PName[40];

    if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) ||
        (Bio->Media == NULL) || !Bio->Media->LogicalPartition ||
        EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiPartitionInfoProtocolGuid, (VOID **)&Pi)) ||
        (Pi->Type != PARTITION_TYPE_GPT))
    {
      continue;
    }

    NameToAscii (Pi->Info.Gpt.PartitionName, PName, sizeof (PName));
    if (IsBootName (PName)) {
      SaveToBootPartition (Bio, PName);
    }
  }

  Print (L"Done.\r\n");
  return EFI_SUCCESS;
}
