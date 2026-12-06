// per-device BSP DXEs
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdTd4160TouchDxe/SprdTd4160TouchDxe.inf

// ACPI Tables (compiled from Silicon/Spreadtrum/ums9230/AcpiTables by iasl)
FILE FREEFORM = 7E374E25-8E01-4FEE-87F2-390C23C606CD {
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/DSDT/DSDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/CSRT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/DBG2.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FACS.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FADT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/GTDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/MADT.aml
  SECTION UI = "AcpiTables"
}
