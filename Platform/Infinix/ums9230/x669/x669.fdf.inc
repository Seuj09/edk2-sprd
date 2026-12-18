// per-device BSP DXEs: UFS storage (Sprd host controller + generic UFS/SCSI stack)
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdUfsDxe/SprdUfsDxe.inf
  INF MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  INF MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  INF MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf
  INF Platform/Infinix/ums9230/x669/Apps/X669LogSave/X669LogSave.inf
  INF Platform/Infinix/ums9230/x669/Apps/X669AndroidBoot/X669AndroidBoot.inf
// TODO(x669): add the touch DXE here once written.

// UEFI Shell auto-diagnostic script (exposed as FS0:\startup.nsh)
FILE FREEFORM = 65259230-5741-4755-8001-535441525455 {
  SECTION RAW = Platform/Infinix/ums9230/x669/startup.nsh
  SECTION UI = "startup.nsh"
}

// ACPI Tables (compiled from Silicon/Spreadtrum/ums9230/AcpiTables by iasl)
// TODO(x669): the shared DSDT currently describes X6525 hardware (eMMC, TD4160 touch).
FILE FREEFORM = 7E374E25-8E01-4FEE-87F2-390C23C606CD {
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/DSDT/DSDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/CSRT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/DBG2.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FACS.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FADT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/GTDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/MADT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/PPTT.aml
  SECTION UI = "AcpiTables"
}
