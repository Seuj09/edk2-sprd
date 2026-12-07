// UMS9230 CPU topology and WFI-only low-power idle states.
// DTS: PSCI 0.2 over SMC, 6x Cortex-A55 (cluster0) and 2x Cortex-A75 (cluster1).
// NOTE: PSCI CPU_SUSPEND core power-down (0x00010000) is intentionally omitted
// because Unisoc ATF power collapse breaks Windows SMP secondary cores.
// Expose WFI (0xFFFFFFFF) enabled (Flags = 1) so all 8 cores idle safely.

Device (SYSM)
{
    Name (_HID, "ACPI0010")
    Name (_UID, 0x00)

    Device (CL00)
    {
        Name (_HID, "ACPI0010")
        Name (_UID, 0x10)
        Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, Zero) Method (_LPI, 0, NotSerialized) { Return (A55L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, One)  Method (_LPI, 0, NotSerialized) { Return (A55L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 2)    Method (_LPI, 0, NotSerialized) { Return (A55L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 3)    Method (_LPI, 0, NotSerialized) { Return (A55L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 4)    Method (_LPI, 0, NotSerialized) { Return (A55L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 5)    Method (_LPI, 0, NotSerialized) { Return (A55L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
    }

    Device (CL01)
    {
        Name (_HID, "ACPI0010")
        Name (_UID, 0x20)
        Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 6) Method (_LPI, 0, NotSerialized) { Return (A75L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 7) Method (_LPI, 0, NotSerialized) { Return (A75L) } Method (_STA, 0, NotSerialized) { Return (0x0F) } }
    }

    Name (A55L, Package ()
    {
        Zero, Zero, One,
        Package ()
        {
            Zero, Zero, One, Zero, Zero, Zero,
            ResourceTemplate () { Register (FFixedHW, 0x20, 0, 0x00000000FFFFFFFF, 3) },
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
            "UMS9230.A55.WFI"
        }
    })

    Name (A75L, Package ()
    {
        Zero, Zero, One,
        Package ()
        {
            Zero, Zero, One, Zero, Zero, Zero,
            ResourceTemplate () { Register (FFixedHW, 0x20, 0, 0x00000000FFFFFFFF, 3) },
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
            ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
            "UMS9230.A75.WFI"
        }
    })
}
