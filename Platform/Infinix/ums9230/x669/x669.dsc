[Defines]
  VENDOR_NAME                    = Infinix
  PLATFORM_NAME                  = x669
  PLATFORM_GUID                  = 469b5652-bdd9-43ad-b9a5-092829eef43b
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Platform/Spreadtrum/ums9230/ums9230.fdf
  DEVICE_DXE_FV_COMPONENTS       = Platform/Infinix/ums9230/x669/x669.fdf.inc

!include Platform/Spreadtrum/ums9230/ums9230.dsc

[BuildOptions.common]
  GCC:*_*_AARCH64_CC_FLAGS = -DENABLE_SIMPLE_INIT -DLOW_RAM

[PcdsFixedAtBuild.common]
  # MIPI DSI panel, 720 x 1612 portrait (stock DT: FT8057 or NT36528 variant),
  # bootloader framebuffer @ 0x9e000000 (size 0xab0000).
  gSprdTokenSpaceGuid.PcdMipiFrameBufferWidth|720
  gSprdTokenSpaceGuid.PcdMipiFrameBufferHeight|1612

  gRenegadePkgTokenSpaceGuid.PcdDeviceVendor|"Infinix"
  gRenegadePkgTokenSpaceGuid.PcdDeviceProduct|"HOT 30i"
  gRenegadePkgTokenSpaceGuid.PcdDeviceCodeName|"X669"

  gSprdTokenSpaceGuid.PcdMipiDisplayInitialized|TRUE

[Components.common]
  # TODO(x669): UFS host controller driver (UFS @ 0x20200000, "sprd,ufshc").
  #             The X6525 SprdEmmcDxe does not apply to this device.
  # TODO(x669): FocalTech FT8722 touch driver (SPI3 @ 0x20150000).
  #             SprdTd4160TouchDxe is intentionally NOT included.
