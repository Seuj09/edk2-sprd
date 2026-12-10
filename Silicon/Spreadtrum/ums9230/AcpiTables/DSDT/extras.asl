// Power key (SC2730 EIC1), Backlight (DSI/PWM), and Audio DSP probe ACPI devices
// Ported from Kyros70/edk2_m5a (DSDT_min.asl) for UMS9230 Windows ARM64 drivers.

Device (PWRK)
{
    Name (_HID, "SPRD0A01")
    Name (_UID, Zero)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
}

Device (BKLT)
{
    Name (_HID, "SPRD0A02")
    Name (_UID, Zero)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
}

Device (AUDI)
{
    Name (_HID, "SPRD0A03")
    Name (_UID, Zero)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
}
