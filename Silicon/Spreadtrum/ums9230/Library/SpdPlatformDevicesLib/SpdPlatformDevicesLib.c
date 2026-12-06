/** @file
  UMS9230 platform setup.
**/

#include <Uefi.h>
#include <Protocol/EFIChipInfo.h>
#include <Protocol/EFIClock.h>
#include <Library/AslUpdateLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define UMS9230_CPU_COUNT       8U

STATIC VOID
SetupSprdCpuPerfLevels (VOID)
{
  EFI_CLOCK_PROTOCOL *Clock;
  EFI_STATUS Status;
  UINT32 Cpu;
  UINT32 PerfLevel;
  UINT32 FrequencyHz;

  Status = gBS->LocateProtocol (&gEfiClockProtocolGuid, NULL, (VOID **)&Clock);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "SPRD: Clock protocol unavailable: %r\n", Status));
    return;
  }
  for (Cpu = 0; Cpu < UMS9230_CPU_COUNT; Cpu++) {
    Status = Clock->GetMaxPerfLevel (Clock, Cpu, &PerfLevel);
    if (Status == EFI_UNSUPPORTED) {
      DEBUG ((DEBUG_INFO, "SPRD: CPU DVFS backend is unavailable; retaining boot frequency\n"));
      return;
    }
    if (EFI_ERROR (Status)) continue;
    Status = Clock->SetCpuPerfLevel (Clock, Cpu, PerfLevel, &FrequencyHz);
    DEBUG ((EFI_ERROR (Status) ? DEBUG_WARN : DEBUG_INFO,
      "SPRD: CPU%u perf level %u: %r, %u Hz\n", Cpu, PerfLevel, Status, FrequencyHz));
  }
}

VOID EFIAPI PlatformSetup (VOID) {
  SetupSprdCpuPerfLevels ();
}
