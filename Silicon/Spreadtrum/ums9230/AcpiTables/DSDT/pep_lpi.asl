// UMS9230 CPU topology: flat ACPI0007 processors (6x Cortex-A55 + 2x Cortex-A75).
// Intentionally omits ACPI0010 containers and _LPI states because Windows PPM
// throws INTERNAL_POWER_ERROR (0xA0) on SMP without a vendor PEP/_CPC driver.
// With flat ACPI0007 + no _LPI, Windows uses pure architectural WFI across all 8 cores.

Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, Zero) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, One)  Method (_STA, 0, NotSerialized) { Return (0x0F) } }
Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 2)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 3)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 4)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 5)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 6)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 7)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
