// per-device BSP DXEs
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdEmmcDxe/SprdEmmcDxe.inf
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdTd4160TouchDxe/SprdTd4160TouchDxe.inf

// UEFI Shell auto-diagnostic script (exposed as FS0:\startup.nsh)
FILE FREEFORM = 65259230-5741-4755-8001-535441525455 {
  SECTION RAW = Platform/Infinix/ums9230/x6525/startup.nsh
  SECTION UI = "startup.nsh"
}

// ACPI Tables (compiled from Silicon/Spreadtrum/ums9230/AcpiTables by iasl)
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
