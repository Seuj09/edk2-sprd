/** @file
  X669AndroidBoot - boots the Android image set of one A/B slot straight from
  UEFI on the Infinix HOT 30i (X669), without touching any partition.

  Reads (read-only):
    boot<slot>         Android boot header v4: kernel (plain arm64 Image) + generic ramdisk
    vendor_boot<slot>  header v4: vendor ramdisk(s) + the base device tree
    dtbo<slot>         single overlay applied on top of the base device tree

  Then:
    * concatenates vendor ramdisk (platform + dlkm, no recovery) and the boot ramdisk
    * applies the dtbo overlay, sets /chosen bootargs + initrd range and the memory node
    * saves a short report to the "misc" partition at 768 KiB (read back from Android with
      su -c "dd if=/dev/block/by-name/misc bs=1k skip=768 count=16 2>/dev/null" | strings)
    * ExitBootServices, clean caches, MMU off, jump to the kernel with x0 = DTB

  A 5 second countdown lets any key press cancel and return to the shell.

  The handoff sequence follows Simple Init's linux-boot/arm.c (LGPL-3.0-or-later).
**/

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Protocol/LoadedImage.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#include <comp_libfdt.h>
#include <libufdt.h>
#include <ufdt_overlay.h>

// libufdt logs through simple-init's loggerd; we do not link it, so swallow.
int logger_printf(enum log_level Level, char *Tag, const char *Fmt, ...) { return 0; }

#define SLOT_SUFFIX         "_a"
#define KERNEL_PHYS_BASE    0x80000000ULL
#define DRAM_START          0x80000000ULL
#define PAGE                4096ULL
#define LOG_OFFSET          (768ULL * 1024)
#define LOG_BYTES           0x4000
#define CMDLINE_MAX         2000
#define VENDOR_RD_TYPE_RECOVERY  2

typedef VOID (EFIAPI *KERNEL_ENTRY)(UINT64 Dtb, UINT64 X1, UINT64 X2, UINT64 X3);

typedef VOID (*AARCH64_CACHE_OPERATION)(UINTN);
extern VOID  AArch64DataCacheOperation (IN AARCH64_CACHE_OPERATION DataCacheOperation);
extern VOID EFIAPI  ArmInvalidateDataCacheEntryBySetWay (IN UINTN SetWayFormat);
extern VOID EFIAPI  ArmCleanDataCacheEntryBySetWay (IN UINTN SetWayFormat);

/* Static part of the command line the Unisoc bootloader normally builds (copied from the
   stock /proc/cmdline of this unit; live values like battery, bootcause and timings omitted). */
STATIC CONST CHAR8  mExtraCmdline[] =
  "ignore_loglevel androidboot.verifiedbootstate=orange androidboot.hardware=X669 androidboot.dtbo_idx=0 lcd_id=ID36528 lcd_name=lcd36528@36528 "
  "tp_vendor_id=0x2010 lcd_base=9e000000 lcd_size=1612x720 pixel_clock=153600000 lcm_moden=0 "
  "logo_bpix=24 androidboot.ddrsize=4096M androidboot.ddrsize.range=[4096,5120) "
  "androidboot.lwfq.type=1 androidboot.auto.efuse=T606 androidboot.auto.chipid=UMS9230-AA "
  "androidboot.wdten=e551 androidboot.cm4wdten=e551 androidboot.dswdten=disable "
  "androidboot.bat_soc_ctrl=0 modem=shutdown ltemode=lcsfb rfboard.id=3 rfhw.id=32816 crystal=6 "
  "32k.less=1 marlin.clktype=1 androidboot.pmic.chipid=2730 cpcmdline=end "
  "androidboot.verifiedbootstate=orange androidboot.flash.locked=0 androidboot.itel_boardid=3 "
  "androidboot.vbmeta.device=PARTUUID=1.0 androidboot.vbmeta.avb_version=1.1 "
  "androidboot.vbmeta.device_state=unlocked androidboot.vbmeta.hash_alg=sha256 "
  "androidboot.vbmeta.invalidate_on_error=yes androidboot.veritymode=enforcing "
  "androidboot.slot_suffix=" SLOT_SUFFIX " androidboot.force_normal_boot=1 boot_device_type=ufs "
  "androidboot.boot_devices=soc/soc:ap-apb/20200000.ufs androidboot.vendor.skip.init=0 "
  "sensor_name=mxc4005,stk33562,mmc5603,";

STATIC VOID SaveLogToMisc (VOID);
STATIC CHAR8   *mLog;
STATIC UINTN   mLogLen;

STATIC
VOID
Out (
  IN CONST CHAR8  *Fmt,
  ...
  )
{
  VA_LIST  Args;
  CHAR8    Line[2400];
  UINTN    I;

  VA_START (Args, Fmt);
  AsciiVSPrint (Line, sizeof (Line), Fmt, Args);
  VA_END (Args);

  for (I = 0; Line[I] != 0 && mLogLen < LOG_BYTES - 1; I++) {
    mLog[mLogLen++] = Line[I];
  }

  /* console echo, one character at a time (Print() truncates long strings) */
  for (I = 0; Line[I] != 0; I++) {
    CHAR16  C[2];
    C[0] = Line[I];
    C[1] = 0;
    gST->ConOut->OutputString (gST->ConOut, C);
  }

  /* flush to misc after every line so a hang still leaves a trail */
  SaveLogToMisc ();
}

STATIC
UINT32
Le32 (
  IN CONST UINT8  *P
  )
{
  return ((UINT32)P[3] << 24) | ((UINT32)P[2] << 16) | ((UINT32)P[1] << 8) | P[0];
}

STATIC
UINT32
Be32 (
  IN CONST UINT8  *P
  )
{
  return ((UINT32)P[0] << 24) | ((UINT32)P[1] << 16) | ((UINT32)P[2] << 8) | P[3];
}

STATIC
UINT64
AlignUp (
  IN UINT64  V,
  IN UINT64  A
  )
{
  return (V + A - 1) / A * A;
}

STATIC
EFI_BLOCK_IO_PROTOCOL *
FindPartition (
  IN CONST CHAR8  *Want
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
    CHAR8                        Name[40];
    UINTN                        K;

    if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) ||
        (Bio->Media == NULL) || !Bio->Media->LogicalPartition ||
        EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiPartitionInfoProtocolGuid, (VOID **)&Pi)) ||
        (Pi->Type != PARTITION_TYPE_GPT))
    {
      continue;
    }

    for (K = 0; K + 1 < sizeof (Name) && Pi->Info.Gpt.PartitionName[K] != 0; K++) {
      Name[K] = (CHAR8)Pi->Info.Gpt.PartitionName[K];
    }

    Name[K] = 0;
    if (AsciiStrCmp (Name, Want) == 0) {
      Ret = Bio;
    }
  }

  FreePool (H);
  return Ret;
}

/* Read Bytes (multiple of the block size, block-aligned offset) into Dest, in chunks. */
STATIC
EFI_STATUS
ReadInto (
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN UINT64                 Off,
  OUT VOID                  *Dest,
  IN UINT64                 Bytes
  )
{
  UINT32      Bs    = Bio->Media->BlockSize;
  UINT64      Done  = 0;
  UINTN       Chunk = 1024 * 1024;
  EFI_STATUS  S;

  while (Done < Bytes) {
    UINTN  Len = (UINTN)((Bytes - Done) < Chunk ? (Bytes - Done) : Chunk);

    S = Bio->ReadBlocks (Bio, Bio->Media->MediaId, DivU64x32 (Off + Done, Bs), Len, (UINT8 *)Dest + Done);
    if (EFI_ERROR (S)) {
      return S;
    }

    Done += Len;
  }

  return EFI_SUCCESS;
}

STATIC
VOID *
AllocPages (
  IN  UINT64                 Bytes,
  IN  EFI_ALLOCATE_TYPE      Type,
  IN  EFI_PHYSICAL_ADDRESS   At
  )
{
  EFI_PHYSICAL_ADDRESS  A = At;
  EFI_STATUS            S;

  S = gBS->AllocatePages (Type, EfiLoaderData, (UINTN)(AlignUp (Bytes, PAGE) / PAGE), &A);
  if (EFI_ERROR (S)) {
    return NULL;
  }

  return (VOID *)(UINTN)A;
}

STATIC
VOID
SaveLogToMisc (
  VOID
  )
{
  EFI_BLOCK_IO_PROTOCOL  *Misc = FindPartition ("misc");
  UINT8                  *Buf;
  UINT32                 Bs;

  if ((mLog == NULL) || (Misc == NULL) || Misc->Media->ReadOnly) {
    return;
  }

  Bs = Misc->Media->BlockSize;
  if (MultU64x32 (Misc->Media->LastBlock + 1, Bs) < LOG_OFFSET + LOG_BYTES) {
    return;
  }

  Buf = AllocateZeroPool (LOG_BYTES);
  if (Buf == NULL) {
    return;
  }

  CopyMem (Buf, mLog, mLogLen);
  Misc->WriteBlocks (Misc, Misc->Media->MediaId, DivU64x32 (LOG_OFFSET, Bs), LOG_BYTES, Buf);
  Misc->FlushBlocks (Misc);
  FreePool (Buf);
}


/*
 * After a hung/crashed kernel boot and a manual reset, DRAM usually still holds the
 * kernel's printk ring (static __log_buf inside the Image's bss at 0x80080000+).
 * Find it by the "Booting Linux on physical CPU 0x0000000000 [0x" line, then save the
 * printable text around it to misc at KLOG_OFFSET.
 */
#define CANARY_ADDR  0x80002000ULL
#define KLOG_OFFSET  (784ULL * 1024)
#define KLOG_BYTES   (240 * 1024)
#define SCAN_LO      0x80000000ULL
#define SCAN_HI      0x84000000ULL

STATIC
VOID
ScanPrevKernelLog (
  VOID
  )
{
  CONST CHAR8  *Pat    = "Booting Linux on physical CPU 0x0000000000 [0x";
  UINTN        PatLen  = AsciiStrLen (Pat);
  UINT64       First;
  UINT8        *Hit    = NULL;
  EFI_MEMORY_DESCRIPTOR  *Map = NULL, *D;
  UINTN        Size = 0, Key, DescSize, Pages, Off;
  UINT32       DescVer;
  EFI_STATUS   S;
  EFI_BLOCK_IO_PROTOCOL  *Misc;

  CopyMem (&First, Pat, 8);

  /* breadcrumbs left by the previous attempt (see the patch before the jump) */
  {
    UINT64  *Can = (UINT64 *)(UINTN)CANARY_ADDR;
    UINT64  *Bp  = (UINT64 *)(UINTN)(SCAN_LO + 0x80000 + 45402240ULL + 0x2000);

    Out ("canary: entry=%lx (C0DEC0DEC0DEC0DE = kernel first instruction ran, 1111111111111111 = never) kernel=%lx\r\n", Can[0], Can[1]);
    Out ("canary: bss marker=%lx (BADC0FFEE0DDF00D = kernel never cleared bss, 0 = it did)\r\n", Bp[0]);
  }

  /* is the kernel image we copied last time still sitting there? (proves DRAM survived) */
  {
    UINT8  *K = (UINT8 *)(UINTN)(SCAN_LO + 0x80000);
    Out ("prevlog: Image header at 80080000: %a (ARMd@+0x38)\r\n",
         (CompareMem (K + 0x38, "ARMd", 4) == 0) ? "present" : "absent");
  }

  {
    /* the stock kernel's .bss (zeros in the file) starts at +45402240; non-zero bytes = the kernel ran */
    UINT64  *B   = (UINT64 *)(UINTN)(SCAN_LO + 0x80000 + 45402240ULL);
    UINTN   N, Nz = 0;

    for (N = 0; N < (0x180000 / 8); N++) {
      if (B[N] != 0) {
        Nz++;
      }
    }

    Out ("prevlog: kernel bss non-zero qwords: %u of %u\r\n", (UINT32)Nz, (UINT32)(0x180000 / 8));
  }

  /* raw scan of the kernel region (ignore the UEFI memory map labels) */
  {
    UINT64  P;
    UINT64  Lo = SCAN_LO + 0x80000;
    UINT64  Hi = SCAN_LO + 0x80000 + 0x3000000;   /* 48 MiB: image + bss */

    for (P = Lo; P + 64 <= Hi; P += 4) {
      if ((*(volatile UINT64 *)(UINTN)P == First) && (CompareMem ((VOID *)(UINTN)P, Pat, PatLen) == 0)) {
        Hit = (UINT8 *)(UINTN)P;
      }
    }
  }

  (VOID)Map; (VOID)Size; (VOID)Key; (VOID)DescSize; (VOID)DescVer; (VOID)Pages; (VOID)Off; (VOID)D; (VOID)S;

  if (Hit == NULL) {
    Out ("prevlog: no 'Booting Linux' line; dumping all strings from kernel bss instead\r\n");
    Hit = (UINT8 *)(UINTN)(SCAN_LO + 0x80000 + 45402240ULL + 0x2000);   /* Src = Hit-0x2000 = bss start */
  }

  Out ("prevlog: kernel printk text found at %p\r\n", Hit);

  Misc = FindPartition ("misc");
  if ((Misc != NULL) && !Misc->Media->ReadOnly && (Misc->Media->BlockSize != 0) &&
      (MultU64x32 (Misc->Media->LastBlock + 1, Misc->Media->BlockSize) >= KLOG_OFFSET + KLOG_BYTES))
  {
    UINT8  *Buf = AllocateZeroPool (KLOG_BYTES);
    UINT8  *Src = Hit - 0x2000;
    UINT8  *End = Hit + 0x80000;
    UINTN  Len  = 0, Run = 0;
    UINT8  *P;

    if (Buf != NULL) {
      CopyMem (Buf, "X669KLG1\n", 9);
      Len = 9;
      for (P = Src; P < End && Len < KLOG_BYTES - 2; P++) {
        UINT8  C = *P;
        if (((C >= 0x20) && (C < 0x7F)) || (C == '\t')) {
          Run++;
          if (Run == 4) {
            /* backfill the first 3 chars of this run */
            Buf[Len++] = P[-3];
            Buf[Len++] = P[-2];
            Buf[Len++] = P[-1];
          }

          if (Run >= 4) {
            Buf[Len++] = C;
          }
        } else {
          if (Run >= 4) {
            Buf[Len++] = '\n';
          }

          Run = 0;
        }
      }

      Misc->WriteBlocks (Misc, Misc->Media->MediaId, DivU64x32 (KLOG_OFFSET, Misc->Media->BlockSize), KLOG_BYTES, Buf);
      Misc->FlushBlocks (Misc);
      Out ("prevlog: saved %u bytes of text to misc @784K (dd skip=784 count=240)\r\n", (UINT32)Len);
      FreePool (Buf);
    }
  }
}

/* Append Tok (Len chars) to Cmd unless it starts with one of the dropped prefixes. */
STATIC
VOID
AppendCmdline (
  IN OUT CHAR8       *Cmd,
  IN CONST CHAR8     *Src
  )
{
  CONST CHAR8  *P = Src;

  while (*P != 0) {
    CONST CHAR8  *E;
    UINTN        Len;

    while (*P == ' ') {
      P++;
    }

    if (*P == 0) {
      break;
    }

    E = P;
    while (*E != 0 && *E != ' ') {
      E++;
    }

    Len = E - P;

    /* the bootloader sets this itself, a stale value from the boot header must not win */
    if (!((Len > 30) && (AsciiStrnCmp (P, "androidboot.verifiedbootstate=", 30) == 0)) &&
        (AsciiStrLen (Cmd) + Len + 2 < CMDLINE_MAX))
    {
      if (Cmd[0] != 0) {
        AsciiStrCatS (Cmd, CMDLINE_MAX, " ");
      }

      AsciiStrnCatS (Cmd, CMDLINE_MAX, P, Len);
    }

    P = E;
  }
}

STATIC
VOID
PlatformCleanup (
  VOID
  )
{
  ArmDataSynchronizationBarrier ();
  AArch64DataCacheOperation (ArmCleanDataCacheEntryBySetWay);
  ArmDisableDataCache ();
  ArmDataSynchronizationBarrier ();
  AArch64DataCacheOperation (ArmInvalidateDataCacheEntryBySetWay);
  ArmDisableInstructionCache ();
  ArmInvalidateInstructionCache ();
  ArmDisableMmu ();
}

STATIC
VOID
ExitUefi (
  VOID
  )
{
  EFI_MEMORY_DESCRIPTOR  *Map = NULL;
  UINTN                  Size = 0, Pages = 0, Key, DescSize;
  UINT32                 DescVer;
  EFI_STATUS             S;

  do {
    S = gBS->GetMemoryMap (&Size, Map, &Key, &DescSize, &DescVer);
    if (S == EFI_BUFFER_TOO_SMALL) {
      Pages = EFI_SIZE_TO_PAGES (Size) + 1;
      Map   = AllocatePages (Pages);
      if (Map == NULL) {
        return;
      }

      S = gBS->GetMemoryMap (&Size, Map, &Key, &DescSize, &DescVer);
    }

    if (!EFI_ERROR (S)) {
      S = gBS->ExitBootServices (gImageHandle, Key);
      if (EFI_ERROR (S)) {
        FreePages (Map, Pages);
        Map  = NULL;
        Size = 0;
      }
    }
  } while (EFI_ERROR (S));
}

/* Highest system RAM end according to the UEFI memory map, rounded up to 256 MiB. */
STATIC
UINT64
DramEnd (
  VOID
  )
{
  EFI_MEMORY_DESCRIPTOR  *Map = NULL;
  UINTN                  Size = 0, Key, DescSize;
  UINT32                 DescVer;
  UINT64                 End = 0;
  UINT8                  *P;

  if (gBS->GetMemoryMap (&Size, Map, &Key, &DescSize, &DescVer) != EFI_BUFFER_TOO_SMALL) {
    return 0;
  }

  Size += 4096;
  Map   = AllocatePool (Size);
  if ((Map != NULL) && !EFI_ERROR (gBS->GetMemoryMap (&Size, Map, &Key, &DescSize, &DescVer))) {
    for (P = (UINT8 *)Map; P < (UINT8 *)Map + Size; P += DescSize) {
      EFI_MEMORY_DESCRIPTOR  *D = (EFI_MEMORY_DESCRIPTOR *)P;
      UINT64                 E  = D->PhysicalStart + D->NumberOfPages * PAGE;

      if ((D->Type != EfiMemoryMappedIO) && (D->Type != EfiMemoryMappedIOPortSpace) && (E > End)) {
        End = E;
      }
    }
  }

  if (Map != NULL) {
    FreePool (Map);
  }

  return AlignUp (End, 256ULL * 1024 * 1024);
}

STATIC
BOOLEAN
Countdown (
  VOID
  )
{
  UINTN       I;
  EFI_EVENT   Timer;
  EFI_EVENT   Ev[2];
  UINTN       Index;
  EFI_INPUT_KEY  Key;

  if (EFI_ERROR (gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &Timer))) {
    return TRUE;
  }

  Ev[0] = gST->ConIn->WaitForKey;
  Ev[1] = Timer;

  /* drain stale keys */
  while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
  }

  for (I = 5; I > 0; I--) {
    Print (L"Booting Android in %u s - press any key to cancel\r\n", (UINT32)I);
    gBS->SetTimer (Timer, TimerRelative, 10000000);
    gBS->WaitForEvent (2, Ev, &Index);
    if (Index == 0) {
      gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
      gBS->CloseEvent (Timer);
      return FALSE;
    }
  }

  gBS->CloseEvent (Timer);
  return TRUE;
}

EFI_STATUS
EFIAPI
X669AndroidBootMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_BLOCK_IO_PROTOCOL  *Boot, *Vb, *Dtbo, *Ib;
  UINT8                  *B = NULL, *V = NULL;
  UINT8                  *Kernel = NULL, *Ramdisk = NULL, *Dtb = NULL;
  UINT32                 Ksz, Rsz, VPage, Vrs, Dtbs, Tbl, Hs;
  UINT64                 RdOff, KAlloc, RamdiskTotal = 0, Dest = 0, DtbSize;
  UINT32                 TextOff;
  UINT64                 ImageSize;
  CHAR8                  *Cmd;
  UINT8                  *DtbBlob = NULL, *Dtbo_ = NULL, *DtboTab = NULL;
  UINTN                  I;
  UINT32                 DtbTotal = 0;
  struct fdt_header      *Merged;
  EFI_STATUS             S;

  mLog = AllocateZeroPool (LOG_BYTES);
  if (mLog == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Out ("X669ABT2 Android chain loader (flush-per-line), slot " SLOT_SUFFIX "\r\n");

  ScanPrevKernelLog ();

  if (!Countdown ()) {
    Print (L"Cancelled.\r\n");
    return EFI_ABORTED;
  }

  Boot = FindPartition ("boot" SLOT_SUFFIX);
  Vb   = FindPartition ("vendor_boot" SLOT_SUFFIX);
  Dtbo = FindPartition ("dtbo" SLOT_SUFFIX);
  Ib   = FindPartition ("init_boot" SLOT_SUFFIX);
  if ((Boot == NULL) || (Vb == NULL) || (Dtbo == NULL)) {
    Out ("FAIL: missing partition boot=%p vendor_boot=%p dtbo=%p\r\n", Boot, Vb, Dtbo);
    goto Fail;
  }

  /* ---- boot header + kernel ---- */
  B = AllocatePool (PAGE);
  if ((B == NULL) || EFI_ERROR (ReadInto (Boot, 0, B, PAGE)) || (CompareMem (B, "ANDROID!", 8) != 0) || (Le32 (B + 40) != 4)) {
    Out ("FAIL: boot header is not an Android v4 image\r\n");
    goto Fail;
  }

  Ksz = Le32 (B + 8);
  Rsz = Le32 (B + 12);
  B[44 + 1535] = 0;
  Out ("boot: kernel=%u ramdisk=%u cmdline='%a'\r\n", Ksz, Rsz, (CHAR8 *)(B + 44));
  if ((Ksz == 0) || (Ksz > 0x6000000)) {
    Out ("FAIL: odd kernel size\r\n");
    goto Fail;
  }

  {
    UINT8  *K0 = AllocatePool (PAGE);

    if ((K0 == NULL) || EFI_ERROR (ReadInto (Boot, PAGE, K0, PAGE)) || (CompareMem (K0 + 0x38, "ARMd", 4) != 0)) {
      Out ("FAIL: kernel is not an arm64 Image\r\n");
      goto Fail;
    }

    TextOff   = Le32 (K0 + 8);
    ImageSize = (UINT64)Le32 (K0 + 16) | ((UINT64)Le32 (K0 + 20) << 32);
    FreePool (K0);
  }

  if (ImageSize < Ksz) {
    ImageSize = Ksz;
  }

  KAlloc = AlignUp (ImageSize + 0x200000, PAGE);
  Kernel = AllocPages (KAlloc, AllocateAddress, KERNEL_PHYS_BASE + TextOff);
  if (Kernel == NULL) {
    Out ("FAIL: cannot allocate kernel at 0x%lx (+%lu MiB)\r\n", KERNEL_PHYS_BASE + TextOff, KAlloc >> 20);
    goto Fail;
  }

  S = ReadInto (Boot, PAGE, Kernel, AlignUp (Ksz, PAGE));
  Out ("kernel: text_off=0x%x image_size=%lu loaded at %p -> %r\r\n", TextOff, ImageSize, Kernel, S);
  if (EFI_ERROR (S)) {
    goto Fail;
  }

  /* ---- vendor_boot ---- */
  V = AllocatePool (PAGE);
  if ((V == NULL) || EFI_ERROR (ReadInto (Vb, 0, V, PAGE)) || (CompareMem (V, "VNDRBOOT", 8) != 0)) {
    Out ("FAIL: vendor_boot header not recognised\r\n");
    goto Fail;
  }

  VPage = Le32 (V + 12);
  Vrs   = Le32 (V + 24);
  Hs    = Le32 (V + 2096);
  Dtbs  = Le32 (V + 2100);
  Tbl   = Le32 (V + 2112);
  V[28 + 2047] = 0;
  Out ("vendor_boot: page=%u vendor_ramdisk=%u dtb=%u table=%u cmdline='%a'\r\n", VPage, Vrs, Dtbs, Tbl, (CHAR8 *)(V + 28));
  if ((VPage != PAGE) || (Vrs == 0) || (Vrs > 0x8000000) || (Dtbs == 0) || (Dtbs > 0x400000)) {
    Out ("FAIL: odd vendor_boot header\r\n");
    goto Fail;
  }

  RdOff  = AlignUp (Hs, VPage);
  Dtbs   = Le32 (V + 2100);

  /* ramdisk buffer: vendor section + boot ramdisk (+ init_boot ramdisk if present) */
  {
    UINT64  IbRd = 0;
    UINT8   *Ih  = NULL;

    if (Ib != NULL) {
      Ih = AllocatePool (PAGE);
      if ((Ih != NULL) && !EFI_ERROR (ReadInto (Ib, 0, Ih, PAGE)) && (CompareMem (Ih, "ANDROID!", 8) == 0)) {
        IbRd = Le32 (Ih + 12);
      }

      if (Ih != NULL) {
        FreePool (Ih);
      }
    }

    RamdiskTotal = AlignUp ((UINT64)Vrs, PAGE) + AlignUp (Rsz, PAGE) + AlignUp (IbRd, PAGE) + PAGE;
    Ramdisk      = AllocPages (RamdiskTotal, AllocateAnyPages, 0);
    if (Ramdisk == NULL) {
      Out ("FAIL: cannot allocate ramdisk buffer (%lu MiB)\r\n", RamdiskTotal >> 20);
      goto Fail;
    }

    S = ReadInto (Vb, RdOff, Ramdisk, AlignUp (Vrs, PAGE));
    Out ("vendor ramdisk read -> %r\r\n", S);
    if (EFI_ERROR (S)) {
      goto Fail;
    }

    /* the ramdisk table: skip recovery ramdisks, compact the rest */
    {
      UINT64  TblOff = RdOff + AlignUp (Vrs, VPage) + AlignUp (Dtbs, VPage);
      UINT8   *T     = AllocatePool (PAGE);
      UINT32  Count  = Le32 (V + 2116);
      UINT32  ESz    = Le32 (V + 2120);

      if ((T == NULL) || EFI_ERROR (ReadInto (Vb, TblOff, T, PAGE)) || (ESz < 12) || (Count == 0) || (Count * ESz > PAGE)) {
        Out ("vendor ramdisk table unreadable, using the whole ramdisk section\r\n");
        Dest = Vrs;
      } else {
        for (I = 0; I < Count; I++) {
          UINT8   *E    = T + I * ESz;
          UINT32  Size  = Le32 (E);
          UINT32  Off   = Le32 (E + 4);
          UINT32  Type  = Le32 (E + 8);
          CHAR8   Name[33];

          CopyMem (Name, E + 12, 32);
          Name[32] = 0;
          Out ("  ramdisk[%u] type=%u size=%u off=%u name='%a'\r\n", (UINT32)I, Type, Size, Off, Name);
          if ((Type != VENDOR_RD_TYPE_RECOVERY) && ((UINT64)Off + Size <= Vrs)) {
            CopyMem (Ramdisk + Dest, Ramdisk + Off, Size);
            Dest += Size;
          }
        }
      }

      if (T != NULL) {
        FreePool (T);
      }
    }

    /* boot ramdisk right after the vendor one */
    if (Rsz != 0) {
      UINT8  *Tmp = AllocatePool (AlignUp (Rsz, PAGE));

      S = (Tmp == NULL) ? EFI_OUT_OF_RESOURCES : ReadInto (Boot, PAGE + AlignUp (Ksz, PAGE), Tmp, AlignUp (Rsz, PAGE));
      if (!EFI_ERROR (S)) {
        CopyMem (Ramdisk + Dest, Tmp, Rsz);
        Dest += Rsz;
      }

      Out ("boot ramdisk %u bytes -> %r\r\n", Rsz, S);
      if (Tmp != NULL) {
        FreePool (Tmp);
      }
    }

    if (IbRd != 0) {
      UINT8  *Tmp = AllocatePool (AlignUp (IbRd, PAGE));

      S = (Tmp == NULL) ? EFI_OUT_OF_RESOURCES : ReadInto (Ib, PAGE, Tmp, AlignUp (IbRd, PAGE));
      if (!EFI_ERROR (S)) {
        CopyMem (Ramdisk + Dest, Tmp, IbRd);
        Dest += IbRd;
      }

      Out ("init_boot ramdisk %lu bytes -> %r\r\n", IbRd, S);
      if (Tmp != NULL) {
        FreePool (Tmp);
      }
    }

    Out ("initrd: %lu bytes at %p\r\n", Dest, Ramdisk);
  }

  /* ---- device tree: base from vendor_boot, overlay from dtbo ---- */
  {
    UINT64  DtbOff = RdOff + AlignUp (Vrs, VPage);
    UINT8   *Raw   = AllocatePool (AlignUp (Dtbs, PAGE));

    if ((Raw == NULL) || EFI_ERROR (ReadInto (Vb, DtbOff, Raw, AlignUp (Dtbs, PAGE)))) {
      Out ("FAIL: cannot read vendor_boot dtb\r\n");
      goto Fail;
    }

    for (I = 0; I + 8 < Dtbs && I < 512; I += 4) {
      if (Be32 (Raw + I) == 0xD00DFEED) {
        DtbBlob  = Raw + I;
        DtbTotal = Be32 (Raw + I + 4);
        break;
      }
    }

    if ((DtbBlob == NULL) || (DtbTotal < 64) || (DtbTotal > Dtbs)) {
      Out ("FAIL: no valid base dtb in vendor_boot\r\n");
      goto Fail;
    }

    Out ("base dtb: +0x%x size %u\r\n", (UINT32)(DtbBlob - Raw), DtbTotal);
  }

  DtboTab = AllocatePool (PAGE * 4);
  if ((DtboTab == NULL) || EFI_ERROR (ReadInto (Dtbo, 0, DtboTab, PAGE * 4)) || (Be32 (DtboTab) != 0xD7B7AB1E)) {
    Out ("WARN: dtbo table not recognised, continuing without overlay\r\n");
    Merged = (struct fdt_header *)DtbBlob;
  } else {
    UINT32  Cnt  = Be32 (DtboTab + 16);
    UINT32  Eoff = Be32 (DtboTab + 20);
    UINT32  Esz  = Be32 (DtboTab + 12);
    UINT32  OSz  = 0, OOff = 0;

    UINT32  DtboTotal = Be32 (DtboTab + 4);
    UINT8   *DtboAll  = NULL;

    if ((Cnt >= 1) && (Esz >= 8) && (Eoff + Esz <= PAGE * 4)) {
      OSz  = Be32 (DtboTab + Eoff);
      OOff = Be32 (DtboTab + Eoff + 4);
    }

    Out ("dtbo: %u entries, using #0 size %u off %u (total %u)\r\n", Cnt, OSz, OOff, DtboTotal);
    if ((OSz == 0) || (DtboTotal > 0x800000) || (OOff + OSz > DtboTotal)) {
      Out ("WARN: bad overlay entry, continuing without overlay\r\n");
      Merged = (struct fdt_header *)DtbBlob;
    } else if (((DtboAll = AllocatePool (AlignUp (DtboTotal, PAGE))) == NULL) ||
               EFI_ERROR (ReadInto (Dtbo, 0, DtboAll, AlignUp (DtboTotal, PAGE))))
    {
      Out ("WARN: cannot read whole dtbo, continuing without overlay\r\n");
      Merged = (struct fdt_header *)DtbBlob;
    } else {
      Dtbo_  = DtboAll + OOff;
      Out ("applying overlay...\r\n");
      Merged = ufdt_apply_overlay ((struct fdt_header *)DtbBlob, DtbTotal, Dtbo_, OSz);
      if (Merged == NULL) {
        Out ("WARN: overlay apply failed, using the base dtb\r\n");
        Merged = (struct fdt_header *)DtbBlob;
      } else {
        Out ("overlay applied, merged dtb %u bytes\r\n", fdt_totalsize (Merged));
      }
    }
  }

  DtbSize = AlignUp (fdt_totalsize (Merged) + 0x20000, PAGE);
  Dtb     = AllocPages (DtbSize, AllocateAnyPages, 0);
  if (Dtb == NULL) {
    Out ("FAIL: cannot allocate dtb buffer\r\n");
    goto Fail;
  }

  CopyMem (Dtb, Merged, fdt_totalsize (Merged));
  if (fdt_open_into (Dtb, Dtb, (int)DtbSize) < 0) {
    Out ("FAIL: fdt_open_into\r\n");
    goto Fail;
  }

  /* ---- /chosen, memory node ---- */
  {
    int          Chosen = fdt_path_offset (Dtb, "/chosen");
    int          Len    = 0;
    CONST CHAR8  *Old;
    UINT64       End    = DramEnd ();
    int          Mem;

    if (Chosen < 0) {
      Chosen = fdt_add_subnode (Dtb, 0, "chosen");
    }

    if (Chosen < 0) {
      Out ("FAIL: no /chosen\r\n");
      goto Fail;
    }

    Cmd = AllocateZeroPool (CMDLINE_MAX + 16);
    if (Cmd == NULL) {
      goto Fail;
    }

    Old = fdt_getprop (Dtb, Chosen, "bootargs", &Len);
    if ((Old != NULL) && (Len > 0)) {
      AppendCmdline (Cmd, Old);
    }

    AppendCmdline (Cmd, (CHAR8 *)(B + 44));
    AppendCmdline (Cmd, (CHAR8 *)(V + 28));
    AppendCmdline (Cmd, mExtraCmdline);
    Out ("cmdline (%u chars): %a\r\n", (UINT32)AsciiStrLen (Cmd), Cmd);

    fdt_setprop_string (Dtb, Chosen, "bootargs", Cmd);
    fdt_setprop_u64 (Dtb, Chosen, "linux,initrd-start", (UINT64)(UINTN)Ramdisk);
    fdt_setprop_u64 (Dtb, Chosen, "linux,initrd-end", (UINT64)(UINTN)Ramdisk + Dest);

    Mem = fdt_path_offset (Dtb, "/memory@80000000");
    if ((Mem >= 0) && (End > DRAM_START)) {
      UINT64      Size = End - DRAM_START;
      fdt32_t     Reg[4];

      Reg[0] = cpu_to_fdt32 (0);
      Reg[1] = cpu_to_fdt32 ((UINT32)DRAM_START);
      Reg[2] = cpu_to_fdt32 ((UINT32)(Size >> 32));
      Reg[3] = cpu_to_fdt32 ((UINT32)Size);
      fdt_setprop (Dtb, Mem, "reg", Reg, sizeof (Reg));
      Out ("memory: 0x%lx + 0x%lx\r\n", DRAM_START, Size);
    } else {
      Out ("WARN: memory node not found, leaving it as in the dtb\r\n");
    }

    fdt_pack (Dtb);
    Out ("final dtb at %p (%u bytes)\r\n", Dtb, fdt_totalsize (Dtb));
  }

  {
    UINT64  El = 0, Sctlr = 0;
    __asm__ volatile ("mrs %0, CurrentEL" : "=r" (El));
    UINT64  Hcr = 0;
    __asm__ volatile ("mrs %0, hcr_el2" : "=r" (Hcr));
    __asm__ volatile ("mrs %0, sctlr_el2" : "=r" (Sctlr));
    Out ("CurrentEL=%u HCR_EL2=%lx SCTLR_EL2=%lx\r\n", (UINT32)((El >> 2) & 3), Hcr, Sctlr);
  }

  /* Breadcrumb: patch the kernel's first instruction to branch to a stub that marks "entered". */
  {
    UINT32  *K32  = (UINT32 *)Kernel;
    UINT32  *Stub = (UINT32 *)(UINTN)(CANARY_ADDR + 0x100);
    UINT64  *Can  = (UINT64 *)(UINTN)CANARY_ADDR;
    UINT64  *Bp   = (UINT64 *)(UINTN)(DRAM_START + 0x80000 + 45402240ULL + 0x2000);
    UINT32  W     = K32[0];
    UINT64  Ret   = (UINT64)(UINTN)Kernel + 4;
    UINT32  Copy  = 0xD503201F;
    BOOLEAN Ok    = TRUE;

    Can[0] = 0x1111111111111111ULL;
    Can[1] = (UINT64)(UINTN)Kernel;
    Bp[0]  = 0xBADC0FFEE0DDF00DULL;

    if ((W >> 26) == 0x05) {
      Ret = (UINT64)(UINTN)Kernel + (UINT64)(INT64)(((INT32)(W << 6) >> 6) * 4LL);
    } else if (((W & 0x9F000000) == 0x10000000) || ((W & 0x3B000000) == 0x18000000) || ((W & 0x7E000000) == 0x34000000) || ((W & 0x7E000000) == 0x36000000)) {
      Ok = FALSE;
    } else {
      Copy = W;
    }

    if (Ok) {
      Stub[0]  = 0x58000109;   /* ldr x9,  [lit_addr] */
      Stub[1]  = 0x5800012A;   /* ldr x10, [lit_val]  */
      Stub[2]  = 0xF900012A;   /* str x10, [x9]       */
      Stub[3]  = 0xD5033F9F;   /* dsb sy              */
      Stub[4]  = 0x5800010B;   /* ldr x11, [lit_ret]  */
      Stub[5]  = Copy;         /* displaced instruction (or nop) */
      Stub[6]  = 0xD61F0160;   /* br x11              */
      Stub[7]  = 0xD503201F;
      *(UINT64 *)&Stub[8]  = CANARY_ADDR;
      *(UINT64 *)&Stub[10] = 0xC0DEC0DEC0DEC0DEULL;
      *(UINT64 *)&Stub[12] = Ret;
      K32[0] = 0x14000000 | ((UINT32)(((INT64)((UINT64)(UINTN)Stub - (UINT64)(UINTN)Kernel)) / 4) & 0x03FFFFFF);
      WriteBackInvalidateDataCacheRange (Stub, 64);
      WriteBackInvalidateDataCacheRange (Can, 64);
      WriteBackInvalidateDataCacheRange (Bp, 64);
      Out ("canary: kernel[0] %x patched -> stub at %p, returns to %lx\r\n", W, Stub, Ret);
    } else {
      Out ("canary: first kernel instruction %x is pc-relative, not patched\r\n", W);
    }
  }

  /* Clean+invalidate by VA to the point of coherency: set/way alone may miss outer cache levels. */
  {
    EFI_LOADED_IMAGE_PROTOCOL  *Li = NULL;

    WriteBackInvalidateDataCacheRange (Kernel, (UINTN)ImageSize);
    if (Ramdisk != NULL) {
      WriteBackInvalidateDataCacheRange (Ramdisk, (UINTN)RamdiskTotal);
    }

    WriteBackInvalidateDataCacheRange (Dtb, (UINTN)DtbSize);
    if (!EFI_ERROR (gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Li)) && (Li != NULL)) {
      WriteBackInvalidateDataCacheRange (Li->ImageBase, (UINTN)Li->ImageSize);
    }

    ArmDataSynchronizationBarrier ();
    Out ("cache: flushed kernel/initrd/dtb/loader by VA\r\n");
  }

  Out ("jumping to kernel at %p with x0=%p\r\n", Kernel, Dtb);
  SaveLogToMisc ();

  ExitUefi ();
  __asm__ volatile ("msr daifset, #0xf" ::: "memory");
  PlatformCleanup ();
  ((KERNEL_ENTRY)(UINTN)Kernel)((UINT64)(UINTN)Dtb, 0, 0, 0);

  /* not reached */
  for ( ; ;) {
    CpuDeadLoop ();
  }

Fail:
  Out ("Android boot aborted.\r\n");
  SaveLogToMisc ();
  Print (L"Press the power button / use Reboot Menu to leave.\r\n");
  return EFI_ABORTED;
}
