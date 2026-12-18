/** @file
  X669LogSave - storage/boot diagnostic for the Infinix HOT 30i (X669) port.

  Walks every EFI_BLOCK_IO_PROTOCOL instance, records what the UFS stack
  found (size, GPT presence, partition names), dumps the UFS host controller
  registers and the PMIC reboot-reason register, prints everything on screen
  and appends it to a small log ring stored inside the "misc" partition so it
  survives re-flashing boot, and can be read back from Android with root:

    su -c "dd if=/dev/block/by-name/misc bs=1k skip=512 count=128 2>/dev/null" | strings > /sdcard/uefi_log.txt

  Layout (offsets inside "misc", which is 1 MiB; Android only uses its first
  ~32 KiB):
    512 KiB          header block: "X669LGH1" + UINT32 boot counter
    512 KiB + 4 KiB  7 entries x 16 KiB, entry = counter % 7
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

#define LOG_BASE_BYTES     (512ULL * 1024)
#define LOG_ENTRY_BYTES    0x4000
#define LOG_ENTRIES        7
#define LOG_MAX_BYTES      LOG_ENTRY_BYTES
#define UFS_HCI_BASE       0x20200000ULL

#define ADI_BASE_PHYS      0x64200000ULL
#define ADI_RD_CMD         0x28
#define ADI_RD_DATA        0x2C
#define ADI_SLAVE_PHYS     0x64220000ULL
#define PMIC_RST_STATUS    0x1BAC
#define PMIC_SWRST_CTRL0   0x1BF8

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
UINT16
AdiRead (
  IN UINT32  Reg
  )
{
  UINT32  Val;
  UINTN   Spin = 200000;

  MmioWrite32 (ADI_BASE_PHYS + ADI_RD_CMD, (UINT32)ADI_SLAVE_PHYS + Reg);
  do {
    Val = MmioRead32 (ADI_BASE_PHYS + ADI_RD_DATA);
  } while (((Val & BIT31) != 0) && (--Spin != 0));

  return (UINT16)(Val & 0xFFFF);
}

STATIC
EFI_STATUS
RawIo (
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN BOOLEAN                Write,
  IN UINT64                 ByteOffset,
  IN OUT VOID               *Buf,
  IN UINTN                  Bytes
  )
{
  UINT32      Bs = Bio->Media->BlockSize;
  EFI_STATUS  Status;

  if (Write) {
    Status = Bio->WriteBlocks (Bio, Bio->Media->MediaId, DivU64x32 (ByteOffset, Bs), Bytes, Buf);
    if (!EFI_ERROR (Status)) {
      Status = Bio->FlushBlocks (Bio);
    }

    return Status;
  }

  return Bio->ReadBlocks (Bio, Bio->Media->MediaId, DivU64x32 (ByteOffset, Bs), Bytes, Buf);
}

STATIC
VOID
SaveToMisc (
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN UINT32                 BootNo
  )
{
  EFI_STATUS  Status;
  UINT32      Bs = Bio->Media->BlockSize;
  UINT8       *Hdr;
  UINT8       *Buf;
  UINT8       *Chk;
  UINTN       Bytes;
  UINT64      Off;
  UINT32      Count = 0;

  if (Bio->Media->ReadOnly ||
      (MultU64x32 (Bio->Media->LastBlock + 1, Bs) < LOG_BASE_BYTES + 4096 + (UINT64)LOG_ENTRIES * LOG_ENTRY_BYTES))
  {
    Print (L"  misc: too small or read-only, skipped\r\n");
    return;
  }

  Hdr = AllocateZeroPool (Bs);
  Bytes = (mLogLen + Bs - 1) / Bs * Bs;
  Buf = AllocateZeroPool (Bytes);
  Chk = AllocatePool (Bytes);
  if (Hdr == NULL || Buf == NULL || Chk == NULL) {
    return;
  }

  /* boot counter lives in the header block */
  if (!EFI_ERROR (RawIo (Bio, FALSE, LOG_BASE_BYTES, Hdr, Bs)) && (CompareMem (Hdr, "X669LGH1", 8) == 0)) {
    CopyMem (&Count, Hdr + 8, sizeof (Count));
  }

  Count++;
  ZeroMem (Hdr, Bs);
  CopyMem (Hdr, "X669LGH1", 8);
  CopyMem (Hdr + 8, &Count, sizeof (Count));

  /* put the entry number into the text, then write the entry */
  (VOID)BootNo;
  CopyMem (Buf, mLog, mLogLen);
  Off = LOG_BASE_BYTES + 4096 + (UINT64)(Count % LOG_ENTRIES) * LOG_ENTRY_BYTES;

  /* clear the entry slot first so stale text from a longer old entry is gone */
  {
    UINT8  *Zero = AllocateZeroPool (LOG_ENTRY_BYTES);
    if (Zero != NULL) {
      RawIo (Bio, TRUE, Off, Zero, LOG_ENTRY_BYTES);
      FreePool (Zero);
    }
  }

  Status = RawIo (Bio, TRUE, Off, Buf, Bytes);
  if (!EFI_ERROR (Status)) {
    Status = RawIo (Bio, FALSE, Off, Chk, Bytes);
    if (!EFI_ERROR (Status) && (CompareMem (Buf, Chk, Bytes) != 0)) {
      Status = EFI_CRC_ERROR;
    }
  }

  Print (L"  misc: entry %u saved (%u bytes) -> %r\r\n", Count, (UINT32)mLogLen, Status);
  if (!EFI_ERROR (Status)) {
    RawIo (Bio, TRUE, LOG_BASE_BYTES, Hdr, Bs);
  }

  FreePool (Hdr);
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

  Out ("== PMIC reboot reason ==\r\n");
  Out ("RST_STATUS=%04x (low byte: 20=recovery 30=bootloader 40=normal a0=autodl) SWRST_CTRL0=%04x\r\n",
       AdiRead (PMIC_RST_STATUS), AdiRead (PMIC_SWRST_CTRL0));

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
  Print (L"Saving log into the misc partition...\r\n");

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
    if (AsciiStrCmp (PName, "misc") == 0) {
      SaveToMisc (Bio, 0);
    }
  }

  Print (L"Done.\r\n");
  return EFI_SUCCESS;
}
