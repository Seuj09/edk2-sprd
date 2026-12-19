[Defines]
  VENDOR_NAME                    = Infinix
  PLATFORM_NAME                  = x6525
  PLATFORM_GUID                  = 92306525-8812-4c9a-b71e-3f4a65250001
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Platform/Spreadtrum/ums9230/ums9230.fdf
  DEVICE_DXE_FV_COMPONENTS       = Platform/Infinix/ums9230/x6525/x6525.fdf.inc

!include Platform/Spreadtrum/ums9230/ums9230.dsc

[BuildOptions.common]
  GCC:*_*_AARCH64_CC_FLAGS = -DENABLE_SIMPLE_INIT -DLOW_RAM

[PcdsFixedAtBuild.common]
  # TD4160 HX MIPI DSI panel (720 x 1612 portrait, bootloader FB @ 0x9e000000)
  gSprdTokenSpaceGuid.PcdMipiFrameBufferWidth|720
  gSprdTokenSpaceGuid.PcdMipiFrameBufferHeight|1612

  gRenegadePkgTokenSpaceGuid.PcdDeviceVendor|"Infinix"
  gRenegadePkgTokenSpaceGuid.PcdDeviceProduct|"Smart 8"
  gRenegadePkgTokenSpaceGuid.PcdDeviceCodeName|"X6525"

  gSprdTokenSpaceGuid.PcdMipiDisplayInitialized|TRUE

[Components.common]
  # eMMC storage (moved here from the shared dxe.dsc.inc; the X669 uses UFS)
  Silicon/Spreadtrum/ums9230/Drivers/SprdEmmcDxe/SprdEmmcDxe.inf
  Silicon/Spreadtrum/ums9230/Drivers/SprdTd4160TouchDxe/SprdTd4160TouchDxe.inf
