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
  # MIPI DSI panel, 720 x 1612 portrait (NT36528 on the target unit),
  # bootloader framebuffer @ 0x9e000000 (size 0xab0000).
  gSprdTokenSpaceGuid.PcdMipiFrameBufferWidth|720
  gSprdTokenSpaceGuid.PcdMipiFrameBufferHeight|1612

  gRenegadePkgTokenSpaceGuid.PcdDeviceVendor|"Infinix"
  gRenegadePkgTokenSpaceGuid.PcdDeviceProduct|"HOT 30i"
  gRenegadePkgTokenSpaceGuid.PcdDeviceCodeName|"X669"

  gSprdTokenSpaceGuid.PcdMipiDisplayInitialized|TRUE

[Components.common]
  # UFS storage: Sprd host controller + generic EDK2 UFS/SCSI stack.
  # (The X6525 eMMC driver is not used on this device.)
  Silicon/Spreadtrum/ums9230/Drivers/SprdUfsDxe/SprdUfsDxe.inf
  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf

  # Storage diagnostic: lists BlockIo devices, saves a text log into boot_a/boot_b @48MiB
  Platform/Infinix/ums9230/x669/Apps/X669LogSave/X669LogSave.inf
  # Boots the stock Android slot straight from UEFI (read-only, 5 s cancel countdown)
  Platform/Infinix/ums9230/x669/Apps/X669AndroidBoot/X669AndroidBoot.inf

  # TODO(x669): touch driver (SPI3 @ 0x20150000, DT says focaltech,FT8722).
  #             SprdTd4160TouchDxe is intentionally NOT included.
