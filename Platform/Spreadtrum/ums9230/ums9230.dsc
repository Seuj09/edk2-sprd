[Defines]
  SOC_PLATFORM            = ums9230
  USE_PHYSICAL_TIMER      = TRUE

!include Silicon/Spreadtrum/SprdPkg/SprdCommonDsc.inc

[PcdsFixedAtBuild.common]
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000         # Starting address
  gArmTokenSpaceGuid.PcdSystemMemorySize|0xFFFFE000         # 4GiB LPDDR4X boundary

  gArmTokenSpaceGuid.PcdCpuVectorBaseAddress|0x9ff8c000
  gArmTokenSpaceGuid.PcdArmArchTimerFreqInHz|26000000
  gArmTokenSpaceGuid.PcdArmArchTimerSecIntrNum|29
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|30
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x10000000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x10040000

  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemRevision|0x00000923
  gEmbeddedTokenSpaceGuid.PcdPrePiStackBase|0x9FF90000      # UEFI Stack
  gEmbeddedTokenSpaceGuid.PcdPrePiStackSize|0x00040000      # 256K stack
  gEmbeddedTokenSpaceGuid.PcdPrePiCpuIoSize|44

  # DXE Heap placed above SML (0xB0000000) + TOS (0xB0060000..0xB5FFFFFF) + sh-mem (0xB6000000)
  gSprdTokenSpaceGuid.PcdUefiMemPoolBase|0xB8000000
  gSprdTokenSpaceGuid.PcdUefiMemPoolSize|0x16000000
  gSprdTokenSpaceGuid.PcdMipiFrameBufferAddress|0x9E000000

  gArmPlatformTokenSpaceGuid.PcdCoreCount|8
  gArmPlatformTokenSpaceGuid.PcdClusterCount|2

  gSprdTokenSpaceGuid.UsbMassStorage|FALSE

  # SimpleInit
  gSimpleInitTokenSpaceGuid.PcdDeviceTreeStore|0x84150000
  gSimpleInitTokenSpaceGuid.PcdLoggerdUseConsole|FALSE

  # UART1 console (ttyS1 @ 0x200b0000)
  gSprdTokenSpaceGuid.PcdDebugUartPortBase|0x200B0000

  # UMS9230 (QogirL6) SoC MMIO base overrides (SprdPkg.dec defaults are UMS512)
  gSprdTokenSpaceGuid.PcdDpuBaseAddress|0x31000000
  gSprdTokenSpaceGuid.PcdDsiBaseAddress|0x31100000
  gSprdTokenSpaceGuid.PcdApAhbBaseAddress|0x20400000
  gSprdTokenSpaceGuid.PcdApClkBaseAddress|0x20010000
  gSprdTokenSpaceGuid.PcdPmuApbBaseAddress|0x64020000
  gSprdTokenSpaceGuid.PcdApGpioBaseAddress|0x641B0000
  gSprdTokenSpaceGuid.PcdBootShimInfo1|0x9FFFF000

  gSprdTokenSpaceGuid.PcdMipiFrameBufferPixelBpp|32
  gSprdTokenSpaceGuid.PcdSprdUsbOtgEnable|FALSE

[LibraryClasses.common]
  # Reset/shutdown through the SC2730 PMIC. The Unisoc SML firmware does not implement
  # PSCI SYSTEM_RESET/SYSTEM_OFF, so the generic PSCI lib leaves a black screen.
  ResetSystemLib|Silicon/Spreadtrum/ums9230/Library/SprdPmicResetSystemLib/SprdPmicResetSystemLib.inf

  AslUpdateLib|Silicon/Spreadtrum/SprdPkg/Library/DxeAslUpdateLib/DxeAslUpdateLib.inf

  PlatformMemoryMapLib|Silicon/Spreadtrum/ums9230/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.inf
  PlatformPeiLib|Silicon/Spreadtrum/ums9230/Library/PlatformPeiLib/PlatformPeiLib.inf
  PlatformPrePiLib|Silicon/Spreadtrum/ums9230/Library/PlatformPrePiLib/PlatformPrePiLib.inf
  SpdPlatformDevicesLib|Silicon/Spreadtrum/ums9230/Library/SpdPlatformDevicesLib/SpdPlatformDevicesLib.inf
  SOCSmbiosInfoLib|Silicon/Spreadtrum/ums9230/Library/SOCSmbiosInfoLib/SOCSmbiosInfoLib.inf

[Components.common]
!include Platform/Spreadtrum/ums9230/dxe.dsc.inc
