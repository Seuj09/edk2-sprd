/*
 * OmniVision TD4160 TCM Touchscreen over Spreadtrum SPI3 (Infinix Smart 8 / X6525)
 *
 * _CRS claims only the unique SPI3 MMIO window (0x20150000, 4 KB) to avoid
 * PnP Code 12 overlaps with shared AP_APB/AON_APB/GPIO/EIC syscon devices.
 */
Device (TCHS)
{
    Name (_HID, "OVT4160")
    Name (_UID, Zero)
    Name (_CCA, Zero)

    Method (_STA, 0, NotSerialized)
    {
        Return (0x0F)
    }

    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x20150000, 0x00001000)
    })
}
