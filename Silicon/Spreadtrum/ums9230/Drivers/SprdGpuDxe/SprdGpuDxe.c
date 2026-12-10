/** @file
  SprdGpuDxe.c - Power on the UMS9230 (QogirL6) Arm Mali-G57 GPU domain and
  enable GPU APB clocks before booting Windows.

  Register map verified directly against live Infinix Smart 8 (X6525) DTB
  (/soc/mm/gpu@23100000, /soc/gpu-clk) and Linux ums9230-clk.c /
  mali_kbase_config_qogirl6.c:
    - PMU_APB (0x64020000) + 0x2C4 BIT25 : PD_GPU_TOP_FORCE_SHUTDOWN (0 = power on)
    - PMU_APB (0x64020000) + 0x500 [20:16]: PD_GPU_TOP_STATE (0 = powered on)
    - AON_APB (0x64000000) + 0x000 BIT11 : GPU_EB (set alias at +0x1000)
    - GPU_APB (0x23000000) + 0x004 BIT0  : gpu_core_gate
    - GPU_APB (0x23000000) + 0x008 BIT0  : gpu_mem_gate
    - GPU_APB (0x23000000) + 0x00C BIT0  : gpu_sys_gate
    - GPU     (0x23100000) + 0x000       : Mali GPU_ID (expected 0x90910001)
**/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiDriverEntryPoint.h>

#define PMU_APB_BASE               0x64020000ULL
#define PMU_PD_GPU_TOP_CFG         (PMU_APB_BASE + 0x02C4ULL)
#define PMU_PD_GPU_TOP_FORCE_SHDN  BIT25
#define PMU_PWR_STATUS             (PMU_APB_BASE + 0x0500ULL)
#define PMU_GPU_TOP_STATE_MASK     0x001F0000U

#define AON_APB_BASE               0x64000000ULL
#define AON_APB_EB0_SET            (AON_APB_BASE + 0x1000ULL)
#define AON_APB_GPU_EB             BIT11

#define GPU_APB_BASE               0x23000000ULL
#define GPU_CORE_CLK_REG           (GPU_APB_BASE + 0x0004ULL)
#define GPU_MEM_CLK_REG            (GPU_APB_BASE + 0x0008ULL)
#define GPU_SYS_CLK_REG            (GPU_APB_BASE + 0x000CULL)
#define GPU_CLK_GATE_EB            BIT0

#define MALI_GPU_BASE              0x23100000ULL
#define MALI_GPU_ID_REG            (MALI_GPU_BASE + 0x0000ULL)

STATIC
BOOLEAN
WaitGpuTopPowerOn (
  VOID
  )
{
  UINTN  Stable = 0;
  UINTN  Iter;

  for (Iter = 0; Iter < 400; Iter++) {
    if ((MmioRead32 (PMU_PWR_STATUS) & PMU_GPU_TOP_STATE_MASK) == 0) {
      if (++Stable >= 5) {
        return TRUE;
      }
    } else {
      Stable = 0;
      MicroSecondDelay (50);
    }
  }

  return FALSE;
}

EFI_STATUS
EFIAPI
SprdGpuEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32  GpuId;

  /* 1. Release PD_GPU_TOP force shutdown */
  MmioAnd32 (PMU_PD_GPU_TOP_CFG, ~PMU_PD_GPU_TOP_FORCE_SHDN);
  MicroSecondDelay (100);

  if (!WaitGpuTopPowerOn ()) {
    DEBUG ((DEBUG_WARN, "SprdGpuDxe: PD_GPU_TOP power-on timeout (PMU_PWR_STATUS=0x%08x)\n",
      MmioRead32 (PMU_PWR_STATUS)));
    return EFI_SUCCESS;
  }

  /* 2. Enable AON APB GPU bus clock (GPU_EB) */
  MmioWrite32 (AON_APB_EB0_SET, AON_APB_GPU_EB);

  /* 3. Enable GPU core, memory, and sys clock gates */
  MmioOr32 (GPU_CORE_CLK_REG, GPU_CLK_GATE_EB);
  MmioOr32 (GPU_MEM_CLK_REG, GPU_CLK_GATE_EB);
  MmioOr32 (GPU_SYS_CLK_REG, GPU_CLK_GATE_EB);
  MicroSecondDelay (200);

  if (!WaitGpuTopPowerOn ()) {
    DEBUG ((DEBUG_WARN, "SprdGpuDxe: PD_GPU_TOP dropped after clock enable (0x%08x)\n",
      MmioRead32 (PMU_PWR_STATUS)));
    return EFI_SUCCESS;
  }

  /* 4. Read Mali GPU_ID to verify the bus is live */
  GpuId = MmioRead32 (MALI_GPU_ID_REG);
  DEBUG ((DEBUG_INFO, "SprdGpuDxe: Mali-G57 powered on, GPU_ID=0x%08x\n", GpuId));

  return EFI_SUCCESS;
}
