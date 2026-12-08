/** @file

  Patches NTOSKRNL to not cause a SError when reading/writing ACTLR_EL1
  Patches NTOSKRNL to not cause a bugcheck when attempting to use
  PSCI_MEMPROTECT Due to an issue in QHEE

  Based on https://github.com/SamuelTulach/rainbow

  Copyright (c) 2021 Samuel Tulach
  Copyright (c) 2022 DuoWoA authors

  SPDX-License-Identifier: MIT

**/
#include "KernelErrataPatcher.h"

#define SILENT 1

STATIC BL_ARCH_SWITCH_CONTEXT BlpArchSwitchContext = NULL;
STATIC EFI_EXIT_BOOT_SERVICES EfiExitBootServices  = NULL;

// Low-RAM (< 0xFEFFFFFF) PSCI CPU_ON/CPU_SUSPEND trampoline for Unisoc EL3 (SML),
// whose plat_validate_ns_entrypoint() rejects physical entrypoints in
// 0xFF000000..0x87FFFFFFF (including RAM >= 4 GiB) with PSCI_E_INVALID_ADDRESS (-9).
STATIC EFI_PHYSICAL_ADDRESS gPsciTrampolinePa      = 0;
STATIC EFI_PHYSICAL_ADDRESS gPsciSlotPa            = 0;
STATIC VOID                *gPsciSlotVa            = NULL;
STATIC EFI_PHYSICAL_ADDRESS gPsciSlotVaLiteralPa   = 0;
STATIC EFI_EVENT            gVirtualAddrChangeEvt  = NULL;

STATIC VOID
PsciPatchFlushCache (
    EFI_PHYSICAL_ADDRESS Address,
    UINTN                Length)
{
  EFI_PHYSICAL_ADDRESS Line = Address & ~63ULL;
  EFI_PHYSICAL_ADDRESS End  = Address + Length;

  while (Line < End) {
    __asm__ volatile ("dc cvau, %0" :: "r"(Line) : "memory");
    Line += 64;
  }
  __asm__ volatile ("dsb ish" ::: "memory");

  Line = Address & ~63ULL;
  while (Line < End) {
    __asm__ volatile ("ic ivau, %0" :: "r"(Line) : "memory");
    Line += 64;
  }
  __asm__ volatile ("dsb ish\n\tisb" ::: "memory");
}

STATIC EFI_PHYSICAL_ADDRESS
PsciPatchVaToPa (
    EFI_PHYSICAL_ADDRESS Va)
{
  UINT64 Par = 0;

  __asm__ volatile (
    "at s1e1r, %1\n\t"
    "isb\n\t"
    "mrs %0, par_el1\n\t"
    : "=r"(Par)
    : "r"(Va)
    : "memory"
  );

  if ((Par & 1ULL) != 0) {
    return 0;
  }

  return (Par & 0x0000FFFFFFFFF000ULL) | (Va & 0xFFFULL);
}

STATIC EFI_PHYSICAL_ADDRESS
KernelErrataPatcherApplyPsciLowRamTrampolinePatches (
    EFI_PHYSICAL_ADDRESS Base,
    UINTN                Size,
    EFI_PHYSICAL_ADDRESS TrampolinePa)
{
  if (TrampolinePa == 0 || Base == 0 || Size < 0x1000) {
    return 0;
  }

  // Locate HalpPsciInvokeSmc ("HVC #0; RET; [RET;] SMC #0; RET")
  EFI_PHYSICAL_ADDRESS SmcSite = 0;
  EFI_PHYSICAL_ADDRESS Match   = FindPattern(
      Base, Size,
      "02 00 00 D4 C0 03 5F D6 C0 03 5F D6 03 00 00 D4 C0 03 5F D6");
  if (Match != 0) {
    SmcSite = Match + 12;
  }
  else {
    Match = FindPattern(
        Base, Size,
        "02 00 00 D4 C0 03 5F D6 03 00 00 D4 C0 03 5F D6");
    if (Match != 0) {
      SmcSite = Match + 8;
    }
  }

  if (SmcSite == 0 || *(volatile UINT32 *)(UINTN)SmcSite != 0xD4000003U) {
    return 0;
  }

  // Parse PE headers to find zero-padding slack at the end of the executable
  // section containing SmcSite (within +/-128 MiB for an ARM64 B instruction).
  if (*(volatile UINT16 *)(UINTN)Base != 0x5A4DU) {
    return 0;
  }

  UINT32 PeOff = *(volatile UINT32 *)(UINTN)(Base + 0x3C);
  if (PeOff + 0x18 >= Size ||
      *(volatile UINT32 *)(UINTN)(Base + PeOff) != 0x00004550U) {
    return 0;
  }

  UINT16 NumSections = *(volatile UINT16 *)(UINTN)(Base + PeOff + 6);
  UINT16 OptHdrSize  = *(volatile UINT16 *)(UINTN)(Base + PeOff + 20);
  UINT64 SmcRva      = (UINT64)(SmcSite - Base);

  EFI_PHYSICAL_ADDRESS CodeCaveVa = 0;
  for (UINT16 i = 0; i < NumSections; i++) {
    EFI_PHYSICAL_ADDRESS Sec = Base + PeOff + 24 + OptHdrSize + (UINTN)i * 40;
    UINT32 SecVSize          = *(volatile UINT32 *)(UINTN)(Sec + 8);
    UINT32 SecVA             = *(volatile UINT32 *)(UINTN)(Sec + 12);
    UINT32 SecChars          = *(volatile UINT32 *)(UINTN)(Sec + 36);

    if ((SecChars & 0x20000000U) != 0 &&
        SmcRva >= SecVA && SmcRva < (UINT64)SecVA + SecVSize) {
      UINT64 PageEnd = ((UINT64)SecVA + SecVSize + 0xFFFULL) & ~0xFFFULL;
      if (PageEnd - ((UINT64)SecVA + SecVSize) >= 0x80ULL) {
        CodeCaveVa = Base + PageEnd - 0x80ULL;
      }
      break;
    }
  }

  if (CodeCaveVa == 0) {
    return 0;
  }

  // Ensure the slack region is clean zeros before writing our code cave
  for (UINTN i = 0; i < 0x50; i += 4) {
    if (*(volatile UINT32 *)(UINTN)(CodeCaveVa + i) != 0) {
      return 0;
    }
  }

  INT64 Delta = (INT64)(CodeCaveVa - SmcSite);
  if (Delta < -0x08000000LL || Delta >= 0x08000000LL || (Delta & 3) != 0) {
    return 0;
  }

  // Translate the SlotVa literal address inside CodeCave to physical memory so
  // SetVirtualAddressMap() can populate it with the kernel VA of gPsciSlotPa.
  EFI_PHYSICAL_ADDRESS SlotVaLiteralPa = PsciPatchVaToPa(CodeCaveVa + 0x40);
  if (SlotVaLiteralPa == 0) {
    return 0;
  }

  // Emit PSCI SMC hook: intercepts PSCI_0_2_FN64_CPU_ON (0xC4000003) and
  // PSCI_0_2_FN64_CPU_SUSPEND (0xC4000001), stores the real Windows entrypoint
  // PA into the runtime data slot (cleaned to PoC), and substitutes X2 with our
  // low-RAM trampoline PA (< 0xFEFFFFFF) before issuing SMC #0.
  UINT32 Cave[20];
  Cave[0]  = 0x180001D0U; // +0x00: LDR  W16, [PC, #0x38] (0xC4000003)
  Cave[1]  = 0x6B10001FU; // +0x04: CMP  W0, W16
  Cave[2]  = 0x54000080U; // +0x08: B.EQ +0x10 (+0x18)
  Cave[3]  = 0x18000190U; // +0x0C: LDR  W16, [PC, #0x30] (0xC4000001)
  Cave[4]  = 0x6B10001FU; // +0x10: CMP  W0, W16
  Cave[5]  = 0x540000E1U; // +0x14: B.NE +0x1C (+0x30 = DoSmc)
  Cave[6]  = 0x58000150U; // +0x18: LDR  X16, [PC, #0x28] (+0x40 = SlotVa)
  Cave[7]  = 0xB40000B0U; // +0x1C: CBZ  X16, +0x14 (+0x30 = DoSmc)
  Cave[8]  = 0xF9000202U; // +0x20: STR  X2, [X16]
  Cave[9]  = 0xD50B7A30U; // +0x24: DC   CVAC, X16
  Cave[10] = 0xD5033F9FU; // +0x28: DSB  SY
  Cave[11] = 0x580000E2U; // +0x2C: LDR  X2, [PC, #0x1C] (+0x48 = TrampolinePa)
  Cave[12] = 0xD4000003U; // +0x30: SMC  #0
  Cave[13] = 0xD65F03C0U; // +0x34: RET
  Cave[14] = 0xC4000003U; // +0x38: PSCI_0_2_FN64_CPU_ON
  Cave[15] = 0xC4000001U; // +0x3C: PSCI_0_2_FN64_CPU_SUSPEND
  Cave[16] = 0;           // +0x40: SlotVa low  (filled at SetVirtualAddressMap)
  Cave[17] = 0;           // +0x44: SlotVa high
  Cave[18] = (UINT32)(TrampolinePa & 0xFFFFFFFFULL);        // +0x48
  Cave[19] = (UINT32)((TrampolinePa >> 32) & 0xFFFFFFFFULL); // +0x4C

  CopyMemory(CodeCaveVa, (EFI_PHYSICAL_ADDRESS)(UINTN)Cave, sizeof(Cave));
  PsciPatchFlushCache(CodeCaveVa, sizeof(Cave));

  UINT32 BranchInsn = 0x14000000U | (((UINT32)(Delta >> 2)) & 0x03FFFFFFU);
  CopyMemory(SmcSite, (EFI_PHYSICAL_ADDRESS)(UINTN)&BranchInsn, sizeof(BranchInsn));
  PsciPatchFlushCache(SmcSite, sizeof(BranchInsn));

  return SlotVaLiteralPa;
}

STATIC VOID
EFIAPI
KernelErrataPatcherVirtualAddressChange (
    IN EFI_EVENT Event,
    IN VOID     *Context)
{
  if (gPsciSlotVa != NULL) {
    gRT->ConvertPointer(0, &gPsciSlotVa);
    if (gPsciSlotVaLiteralPa != 0) {
      *(volatile UINT64 *)(UINTN)gPsciSlotVaLiteralPa = (UINT64)(UINTN)gPsciSlotVa;
      WriteBackDataCacheRange(
          (VOID *)(UINTN)gPsciSlotVaLiteralPa, sizeof(UINT64));
    }
  }
}

#if SILENT == 0
#define FirmwarePrint(x, ...) Print(x, __VA_ARGS__);
#define ContextPrint(x, ...)                                                   \
  BlpArchSwitchContext(FirmwareContext);                                       \
  FirmwarePrint(x, __VA_ARGS__);                                               \
  BlpArchSwitchContext(ApplicationContext);
#else
#define FirmwarePrint(x, ...)
#define ContextPrint(x, ...)
#endif

VOID KernelErrataPatcherApplyReadACTLREL1Patches(
    EFI_PHYSICAL_ADDRESS Base, UINTN Size, BOOLEAN IsInFirmwareContext)
{
  // Fix up #0 (28 10 38 D5 -> 08 00 80 D2) (ACTRL_EL1 Register Read)
  UINT8                FixedInstruction0[] = {0x08, 0x00, 0x80, 0xD2};
  EFI_PHYSICAL_ADDRESS IllegalInstruction0 =
      FindPattern(Base, Size, "28 10 38 D5");
  UINT8 PatchCounter = 0;

  while (IllegalInstruction0 != 0) {
    if (IsInFirmwareContext) {
      FirmwarePrint(
          L"mrs x8, actlr_el1         -> (phys) 0x%p\n", IllegalInstruction0);
    }
    else {
      ContextPrint(
          L"mrs x8, actlr_el1         -> (virt) 0x%p\n", IllegalInstruction0);
    }

    CopyMemory(
        IllegalInstruction0, (EFI_PHYSICAL_ADDRESS)FixedInstruction0,
        sizeof(FixedInstruction0));

    // Commenting out for boot speed optimization purposes, as there's only
    // two (3 for VB) read occurences really in the kernel and one in winload

    // IllegalInstruction0 = FindPattern(Base, Size, "28 10 38 D5");
    if (IsInFirmwareContext) {
      IllegalInstruction0 = 0;
    }
    else {
      PatchCounter++;
      if (PatchCounter != 3) {
        IllegalInstruction0 = FindPattern(Base, Size, "28 10 38 D5");
      }
      else {
        IllegalInstruction0 = 0;
      }
    }
  }
}

VOID KernelErrataPatcherApplyWriteACTLREL1Patches(
    EFI_PHYSICAL_ADDRESS Base, UINTN Size, BOOLEAN IsInFirmwareContext)
{
  // Fix up #1 (29 10 18 D5 -> 1F 20 03 D5) (ACTRL_EL1 Register Write)
  UINT8                FixedInstruction1[] = {0x1F, 0x20, 0x03, 0xD5};
  EFI_PHYSICAL_ADDRESS IllegalInstruction1 =
      FindPattern(Base, Size, "29 10 18 D5");

  while (IllegalInstruction1 != 0) {
    if (IsInFirmwareContext) {
      FirmwarePrint(
          L"msr actlr_el1, x9         -> (phys) 0x%p\n", IllegalInstruction1);
    }
    else {
      ContextPrint(
          L"msr actlr_el1, x9         -> (virt) 0x%p\n", IllegalInstruction1);
    }

    CopyMemory(
        IllegalInstruction1, (EFI_PHYSICAL_ADDRESS)FixedInstruction1,
        sizeof(FixedInstruction1));

    // Commenting out for boot speed optimization purposes, as there's only
    // one write occurence really in the kernel

    // IllegalInstruction1 = FindPattern(Base, Size, "29 10 18 D5");
    IllegalInstruction1 = 0;
  }
}

VOID KernelErrataPatcherApplyIncoherentCacheConfigurationPatches(
    EFI_PHYSICAL_ADDRESS Base, UINTN Size, BOOLEAN IsInFirmwareContext)
{
  // Fix up #3 (KiCacheInitialize (Bugcheck call (first)) -> 1F 20 03 D5)
  // (KiCacheInitialize (Bugcheck call (first)) -> NOP)
  UINT8 NopInstruction[] = {0x1F, 0x20, 0x03, 0xD5, 0x1F, 0x20, 0x03, 0xD5,
                            0x1F, 0x20, 0x03, 0xD5, 0x1F, 0x20, 0x03, 0xD5};
  EFI_PHYSICAL_ADDRESS KiCacheInitializeBC1 =
      FindPattern(Base, Size, "04 00 80 D2 03 00 80 D2 C0 07 80 52");

  if (KiCacheInitializeBC1 != 0) {
    if (IsInFirmwareContext) {
      FirmwarePrint(
          L"KiCacheInitialize/BC#1    -> (phys) 0x%p\n", KiCacheInitializeBC1);
    }
    else {
      ContextPrint(
          L"KiCacheInitialize/BC#1    -> (virt) 0x%p\n", KiCacheInitializeBC1);
    }

    CopyMemory(
        KiCacheInitializeBC1, (EFI_PHYSICAL_ADDRESS)NopInstruction,
        sizeof(NopInstruction));
  }
}

VOID KernelErrataPatcherApplyPsciMemoryProtectionPatches(
    EFI_PHYSICAL_ADDRESS Base, UINTN Size, BOOLEAN IsInFirmwareContext)
{
  // Fix up #0 (PsciMemProtect -> C0 03 5F D6) (PsciMemProtect -> RET)
  UINT8                RetInstruction[] = {0xC0, 0x03, 0x5F, 0xD6};
  EFI_PHYSICAL_ADDRESS PatternMatch     = FindPattern(
          Base, Size, "D5 02 00 18 03 00 80 D2 02 00 80 D2 01 00 80 D2");
  EFI_PHYSICAL_ADDRESS PsciMemProtect =
      PatternMatch - ARM64_TOTAL_INSTRUCTION_LENGTH(8);

  if (PatternMatch != 0) {
    if (IsInFirmwareContext) {
      FirmwarePrint(
          L"PsciMemProtect            -> (phys) 0x%p\n", PsciMemProtect);
    }
    else {
      ContextPrint(
          L"PsciMemProtect            -> (virt) 0x%p\n", PsciMemProtect);
    }

    CopyMemory(
        PsciMemProtect, (EFI_PHYSICAL_ADDRESS)RetInstruction,
        sizeof(RetInstruction));
  }
}

EFI_STATUS
EFIAPI
KernelErrataPatcherExitBootServices(
    IN EFI_HANDLE ImageHandle, IN UINTN MapKey,
    IN PLOADER_PARAMETER_BLOCK loaderBlockX19,
    IN PLOADER_PARAMETER_BLOCK loaderBlockX20,
    IN EFI_PHYSICAL_ADDRESS    returnAddress)
{
  // Might be called multiple times by winload in a loop failing few times
  gBS->ExitBootServices = EfiExitBootServices;

  PLOADER_PARAMETER_BLOCK loaderBlock = loaderBlockX19;

  if (loaderBlock == NULL ||
      ((EFI_PHYSICAL_ADDRESS)loaderBlock & 0xFFFFFFF000000000) == 0) {
    loaderBlock = loaderBlockX20;
  }

  if (loaderBlock == NULL ||
      ((EFI_PHYSICAL_ADDRESS)loaderBlock & 0xFFFFFFF000000000) == 0) {
    FirmwarePrint(
        L"Failed to find OslLoaderBlock! loaderBlock -> 0x%p\n", loaderBlock);
    goto exit;
  }

  EFI_PHYSICAL_ADDRESS PatternMatch = FindPattern(
      returnAddress, SCAN_MAX,
      "1F 04 00 71 33 11 88 9A 28 00 40 B9 1F 01 00 6B");

  // BlpArchSwitchContext
  BlpArchSwitchContext =
      (BL_ARCH_SWITCH_CONTEXT)(PatternMatch - ARM64_TOTAL_INSTRUCTION_LENGTH(9));

  if (PatternMatch == 0 || (PatternMatch & 0xFFFFFFF000000000) != 0) {
    FirmwarePrint(
        L"Failed to find BlpArchSwitchContext! BlpArchSwitchContext -> 0x%p\n",
        BlpArchSwitchContext);
    goto exit;
  }

  FirmwarePrint(L"OslFwpKernelSetupPhase1   -> (phys) 0x%p\n", returnAddress);
  FirmwarePrint(L"OslLoaderBlock            -> (virt) 0x%p\n", loaderBlock);
  FirmwarePrint(
      L"BlpArchSwitchContext      -> (phys) 0x%p\n", BlpArchSwitchContext);

  // Fix up winload.efi
  // This fixes Boot Debugger
  FirmwarePrint(
      L"Patching OsLoader         -> (phys) 0x%p (size) 0x%p\n", returnAddress,
      SCAN_MAX);

  KernelErrataPatcherApplyReadACTLREL1Patches(returnAddress, SCAN_MAX, TRUE);

  EFI_PHYSICAL_ADDRESS TrampolinePaLocal    = gPsciTrampolinePa;
  EFI_PHYSICAL_ADDRESS SlotVaLiteralPaLocal = 0;

  /*
   * Switch context to (as defined by winload) application context
   * Within this context only the virtual addresses are valid
   * Real/physical addressing is not used
   * We can not use any EFI services unless we switch back!
   * To print on screen use ContextPrint define
   */
  BlpArchSwitchContext(ApplicationContext);

  UINT32 OsMajorVersion = loaderBlock->OsMajorVersion;
  UINT32 OsMinorVersion = loaderBlock->OsMinorVersion;
  UINT32 Size           = loaderBlock->Size;

  ContextPrint(
      L"LOADER_PARAMETER_BLOCK    -> OsMajorVersion: %d OsMinorVersion: %d "
      L"Size: %d\n",
      OsMajorVersion, OsMinorVersion, Size);

  if (OsMajorVersion != 10 || OsMinorVersion != 0 || Size == 0) {
    ContextPrint(
        L"Incompatible!           -> OsMajorVersion: %d OsMinorVersion: %d "
        L"Size: %d\n",
        OsMajorVersion, OsMinorVersion, Size);

    goto exitToFirmware;
  }

  KLDR_DATA_TABLE_ENTRY kernelModule =
      *GetModule(&loaderBlock->LoadOrderListHead, NT_OS_KERNEL_IMAGE_NAME);

  if (kernelModule.DllBase == NULL) {
    ContextPrint(
        L"Failed to find ntoskrnl.exe in OslLoaderBlock(0x%p)!\n",
        kernelModule.DllBase);

    goto exitToFirmware;
  }

  EFI_PHYSICAL_ADDRESS kernelBase = (EFI_PHYSICAL_ADDRESS)kernelModule.DllBase;
  UINTN                kernelSize = kernelModule.SizeOfImage;

  ContextPrint(L"OsKernel                  -> (virt) 0x%p\n", kernelBase);

  if (kernelBase != 0 && kernelSize != 0) {
    ContextPrint(
        L"Patching OsKernel         -> (virt) 0x%p (size) 0x%p\n", kernelBase,
        kernelSize);

    // Fix up ntoskrnl.exe
    KernelErrataPatcherApplyReadACTLREL1Patches(kernelBase, kernelSize, FALSE);
    KernelErrataPatcherApplyWriteACTLREL1Patches(kernelBase, kernelSize, FALSE);
    KernelErrataPatcherApplyIncoherentCacheConfigurationPatches(
        kernelBase, kernelSize, FALSE);
    KernelErrataPatcherApplyPsciMemoryProtectionPatches(
        kernelBase, kernelSize, FALSE);
    SlotVaLiteralPaLocal = KernelErrataPatcherApplyPsciLowRamTrampolinePatches(
        kernelBase, kernelSize, TrampolinePaLocal);
  }

exitToFirmware:
  // Switch back to firmware context before calling real ExitBootServices
  BlpArchSwitchContext(FirmwareContext);

  if (SlotVaLiteralPaLocal != 0) {
    gPsciSlotVaLiteralPa = SlotVaLiteralPaLocal;
  }

exit:
  FirmwarePrint(L"OslFwpKernelSetupPhase1   <- (phys) 0x%p\n", returnAddress);

  // Call the original
  return gBS->ExitBootServices(ImageHandle, MapKey);
}

EFI_STATUS
EFIAPI
KernelErrataPatcherEntryPoint(
    IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS           Status;
  EFI_PHYSICAL_ADDRESS TrampPa = 0xFEFF0000ULL;
  EFI_PHYSICAL_ADDRESS SlotPa  = 0xFEFF0000ULL;

  // Allocate a low-RAM (< 0xFEFFFFFF) runtime code trampoline and runtime data
  // slot so secondary cores wake inside Unisoc SML's accepted entrypoint range
  // even when Windows runs with full 4 GiB / 8 GiB RAM.
  Status = gBS->AllocatePages(
      AllocateMaxAddress, EfiRuntimeServicesCode, 1, &TrampPa);
  if (!EFI_ERROR(Status) && TrampPa >= 0x80000000ULL &&
      TrampPa <= 0xFEFFF000ULL) {
    Status = gBS->AllocatePages(
        AllocateMaxAddress, EfiRuntimeServicesData, 1, &SlotPa);
    if (!EFI_ERROR(Status)) {
      UINT32 *Tramp = (UINT32 *)(UINTN)TrampPa;
      Tramp[0]      = 0x58000090U; // +0x00: LDR X16, [PC, #0x10] (SlotPa)
      Tramp[1]      = 0xF9400210U; // +0x04: LDR X16, [X16]       (RealEntryPa)
      Tramp[2]      = 0xD61F0200U; // +0x08: BR  X16              (X0 = ContextId)
      Tramp[3]      = 0xD503201FU; // +0x0C: NOP
      *(volatile UINT64 *)(UINTN)(TrampPa + 0x10) = SlotPa;
      WriteBackInvalidateDataCacheRange((VOID *)(UINTN)TrampPa, 0x20);
      InvalidateInstructionCacheRange((VOID *)(UINTN)TrampPa, 0x20);

      *(volatile UINT64 *)(UINTN)SlotPa = 0;
      WriteBackDataCacheRange((VOID *)(UINTN)SlotPa, sizeof(UINT64));

      gPsciTrampolinePa = TrampPa;
      gPsciSlotPa       = SlotPa;
      gPsciSlotVa       = (VOID *)(UINTN)SlotPa;

      gBS->CreateEventEx(
          EVT_NOTIFY_SIGNAL, TPL_NOTIFY, KernelErrataPatcherVirtualAddressChange,
          NULL, &gEfiEventVirtualAddressChangeGuid, &gVirtualAddrChangeEvt);
    }
  }

  EfiExitBootServices   = gBS->ExitBootServices;
  gBS->ExitBootServices = ExitBootServicesWrapper;

  return EFI_SUCCESS;
}