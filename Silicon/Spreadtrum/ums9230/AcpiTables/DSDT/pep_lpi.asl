// UMS9230 (qogirl6) CPU topology matching PPTT.asl:
// 1 package (PKG0), 2 clusters (CLU0 = 6x Cortex-A55, CLU1 = 2x Cortex-A75).
// Unique _UIDs on all ACPI0010 containers (8, 9, 10) avoid collisions with CPU0..7.
// Omits _LPI states (matching RK3588 / RPi4 Win11 ARM64) so Windows uses pure WFI
// instead of PSCI CPU_SUSPEND core power-down.

Device (PKG0)
{
    Name (_HID, "ACPI0010")
    Name (_UID, 8)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }

    Device (CLU0)
    {
        Name (_HID, "ACPI0010")
        Name (_UID, 9)
        Method (_STA, 0, NotSerialized) { Return (0x0F) }

        Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, Zero) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, One)  Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 2)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 3)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 4)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 5)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
    }

    Device (CLU1)
    {
        Name (_HID, "ACPI0010")
        Name (_UID, 10)
        Method (_STA, 0, NotSerialized) { Return (0x0F) }

        Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 6)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 7)    Method (_STA, 0, NotSerialized) { Return (0x0F) } }
    }
}
