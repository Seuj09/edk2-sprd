/*
 * SprdAgdspDxe: loads the audio DSP (AGDSP) firmware from the l_agdsp partition into the
 * audiodsp reserved region and releases the DSP from reset, the same sequence the Android
 * sprd_audcp_boot driver runs with dsp-reboot-mode = 1 (register layout from the M5A live DT).
 * Runs once at ReadyToBoot so UFS and the partition drivers are already up.
 * Result is logged with DEBUG and stored in the NV variable SprdAgdspStatus.
 */
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Guid/EventGroup.h>

#define AGDSP_LOAD_ADDR     0x89000000ULL
#define AGDSP_LOAD_SIZE     0x00600000ULL

#define GLB_AON_BASE        0x64000000ULL
#define GLB_PMU_BASE        0x64020000ULL

#define REG_BOOTPROTECT     (GLB_AON_BASE + 0x078)
#define REG_BOOTVECTOR      (GLB_AON_BASE + 0x140)
#define REG_BOOTADDR_SEL    (GLB_AON_BASE + 0x144)

#define REG_SYS_SHUTDOWN    (GLB_PMU_BASE + 0x3D0)
#define REG_CORE_SHUTDOWN   (GLB_PMU_BASE + 0x3D4)
#define REG_STATUS          (GLB_PMU_BASE + 0x544)
#define REG_DEEPSLEEP       (GLB_PMU_BASE + 0x818)
#define REG_CORE_RESET      (GLB_PMU_BASE + 0xB88)
#define REG_SYS_RESET       (GLB_PMU_BASE + 0xB98)
#define REG_RESET_SEL       (GLB_PMU_BASE + 0xBA8)

#define MASK_RESET          0x00400000
#define MASK_SHUTDOWN       0x03000000
#define MASK_DEEPSLEEP      0x00000008
#define MASK_BOOTPROT       0x0000FFFF
#define MASK_BOOTVEC        0x0000FFFF
#define MASK_BOOTADDR       0x00000001
#define MASK_SYS_STATUS     0x00001F00
#define MASK_CORE_STATUS    0x001F0000

#define BOOTPROTECT_KEY     0x9620
#define BOOTVECTOR_ANDROID  0x2300

#define SMSG_AREA_BASE      0x94380000ULL
#define SMSG_AREA_SIZE      0x4000

typedef struct {
  UINT32 Magic;
  UINT32 LoadedBytes;
  UINT32 LoadStatus;
  UINT32 BootVector;
  UINT32 StatusBefore;
  UINT32 StatusAfter;
  UINT32 Running;
} AGDSP_RESULT;

STATIC EFI_GUID mAgdspVarGuid = { 0x3b4f2a60, 0x7c1d, 0x4a35, { 0x9e, 0x20, 0x61, 0xd8, 0x4c, 0x0b, 0x7a, 0x11 } };
STATIC EFI_EVENT mReadyEvent;
STATIC BOOLEAN   mDone;

STATIC VOID
Upd (UINT64 Addr, UINT32 Mask, UINT32 Val)
{
  MmioAndThenOr32 ((UINTN)Addr, ~Mask, Val & Mask);
}

STATIC EFI_STATUS
LoadFirmware (OUT UINT32 *Loaded)
{
  EFI_HANDLE                 *H;
  UINTN                      N, I, J;
  EFI_STATUS                 St;
  EFI_BLOCK_IO_PROTOCOL      *Bio;
  EFI_PARTITION_INFO_PROTOCOL *Pi;
  EFI_BLOCK_IO_PROTOCOL      *Found = NULL;
  STATIC CONST CHAR16        *Names[] = { L"l_agdsp_a", L"l_agdsp_b", L"l_agdsp" };
  UINT64                     Bytes, Done;
  UINTN                      Chunk;
  VOID                       *Buf;

  *Loaded = 0;
  St = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &N, &H);
  if (EFI_ERROR (St)) {
    return St;
  }

  for (J = 0; J < ARRAY_SIZE (Names) && Found == NULL; J++) {
    for (I = 0; I < N; I++) {
      if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) || !Bio->Media->LogicalPartition) {
        continue;
      }
      if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiPartitionInfoProtocolGuid, (VOID **)&Pi)) || (Pi->Type != PARTITION_TYPE_GPT)) {
        continue;
      }
      if (StrCmp (Pi->Info.Gpt.PartitionName, Names[J]) == 0) {
        Found = Bio;
        break;
      }
    }
  }
  FreePool (H);
  if (Found == NULL) {
    return EFI_NOT_FOUND;
  }

  Bytes = MultU64x32 (Found->Media->LastBlock + 1, Found->Media->BlockSize);
  if (Bytes > AGDSP_LOAD_SIZE) {
    Bytes = AGDSP_LOAD_SIZE;
  }

  Chunk = 0x100000;
  Buf = AllocatePool (Chunk);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Done = 0; Done < Bytes; Done += Chunk) {
    UINTN Len = (UINTN)((Bytes - Done) < Chunk ? (Bytes - Done) : Chunk);
    EFI_LBA Lba = DivU64x32 (Done, Found->Media->BlockSize);
    St = Found->ReadBlocks (Found, Found->Media->MediaId, Lba, Len, Buf);
    if (EFI_ERROR (St)) {
      FreePool (Buf);
      return St;
    }
    CopyMem ((VOID *)(UINTN)(AGDSP_LOAD_ADDR + Done), Buf, Len);
  }
  FreePool (Buf);
  *Loaded = (UINT32)Bytes;
  return EFI_SUCCESS;
}

STATIC VOID
StartDsp (VOID)
{
  /* clear the SMSG/command areas like the kernel does in reboot mode */
  SetMem ((VOID *)(UINTN)SMSG_AREA_BASE, SMSG_AREA_SIZE, 0);

  Upd (REG_RESET_SEL,     MASK_RESET,    0);
  Upd (REG_CORE_RESET,    MASK_RESET,    MASK_RESET);
  Upd (REG_SYS_RESET,     MASK_RESET,    MASK_RESET);
  Upd (REG_SYS_SHUTDOWN,  MASK_SHUTDOWN, 0);
  Upd (REG_CORE_SHUTDOWN, MASK_SHUTDOWN, 0);
  Upd (REG_DEEPSLEEP,     MASK_DEEPSLEEP, 0);
  Upd (REG_BOOTPROTECT,   MASK_BOOTPROT, BOOTPROTECT_KEY);
  if ((MmioRead32 ((UINTN)REG_BOOTVECTOR) & MASK_BOOTVEC) == 0) {
    Upd (REG_BOOTVECTOR,  MASK_BOOTVEC,  BOOTVECTOR_ANDROID);
  }
  Upd (REG_BOOTADDR_SEL,  MASK_BOOTADDR, MASK_BOOTADDR);
  Upd (REG_CORE_RESET,    MASK_RESET,    0);
  Upd (REG_SYS_RESET,     MASK_RESET,    0);
}

STATIC VOID EFIAPI
OnReadyToBoot (EFI_EVENT Event, VOID *Context)
{
  AGDSP_RESULT R;
  UINT32       St;
  UINTN        T;

  if (mDone) {
    return;
  }

  ZeroMem (&R, sizeof (R));
  R.Magic        = 0x50534441;
  R.StatusBefore = MmioRead32 ((UINTN)REG_STATUS);
  R.LoadStatus   = (UINT32)LoadFirmware (&R.LoadedBytes);
  if ((EFI_STATUS)R.LoadStatus == EFI_NOT_FOUND && Context == NULL) {
    return;
  }
  mDone = TRUE;
  if (R.LoadStatus == 0) {
    StartDsp ();
    for (T = 0; T < 2000; T++) {
      St = MmioRead32 ((UINTN)REG_STATUS);
      if (((St & MASK_SYS_STATUS) >> 8) == 7 && ((St & MASK_CORE_STATUS) >> 16) == 7) {
        R.Running = 1;
        break;
      }
      gBS->Stall (1000);
    }
  }
  R.BootVector  = MmioRead32 ((UINTN)REG_BOOTVECTOR);
  R.StatusAfter = MmioRead32 ((UINTN)REG_STATUS);

  DEBUG ((DEBUG_ERROR, "AGDSP: load=%r bytes=0x%x vec=0x%08x status 0x%08x -> 0x%08x running=%d\n",
          (EFI_STATUS)R.LoadStatus, R.LoadedBytes, R.BootVector, R.StatusBefore, R.StatusAfter, R.Running));

  gRT->SetVariable (L"SprdAgdspStatus", &mAgdspVarGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                    sizeof (R), &R);
}

EFI_STATUS
EFIAPI
SprdAgdspEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   PartEvent;
  VOID        *Reg;

  /* final fallback: runs and reports at ReadyToBoot even if the partition never showed up */
  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnReadyToBoot, (VOID *)1,
                               &gEfiEventReadyToBootGuid, &mReadyEvent);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  /* normal path: run as soon as the GPT partitions appear (before the boot menu) */
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnReadyToBoot, NULL, &PartEvent);
  if (!EFI_ERROR (Status)) {
    gBS->RegisterProtocolNotify (&gEfiPartitionInfoProtocolGuid, PartEvent, &Reg);
  }
  return EFI_SUCCESS;
}
