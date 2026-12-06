Device (EICD)
{
    Name (_HID, "SPRD0009")
    Name (_UID, Zero)
    Name (_CCA, One)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x64100000, 0x00000080)
        Memory32Fixed (ReadWrite, 0x64110000, 0x00000080)
        Memory32Fixed (ReadWrite, 0x64120000, 0x00000080)
        Memory32Fixed (ReadWrite, 0x64130000, 0x00000080)
        Memory32Fixed (ReadWrite, 0x64140000, 0x00000080)
        Memory32Fixed (ReadWrite, 0x64150000, 0x00000080)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 0x68 }
    })
}

Device (EICL)
{
    Name (_HID, "SPRD0009")
    Name (_UID, One)
    Name (_CCA, One)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x64100080, 0x00000020)
        Memory32Fixed (ReadWrite, 0x64110080, 0x00000020)
        Memory32Fixed (ReadWrite, 0x64120080, 0x00000020)
        Memory32Fixed (ReadWrite, 0x64130080, 0x00000020)
        Memory32Fixed (ReadWrite, 0x64140080, 0x00000020)
        Memory32Fixed (ReadWrite, 0x64150080, 0x00000020)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 0x68 }
    })
}

Device (EICA)
{
    Name (_HID, "SPRD0009")
    Name (_UID, 0x02)
    Name (_CCA, One)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x641000A0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641100A0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641200A0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641300A0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641400A0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641500A0, 0x00000020)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 0x68 }
    })
}

Device (EICS)
{
    Name (_HID, "SPRD0009")
    Name (_UID, 0x03)
    Name (_CCA, One)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x641000C0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641100C0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641200C0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641300C0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641400C0, 0x00000020)
        Memory32Fixed (ReadWrite, 0x641500C0, 0x00000020)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 0x68 }
    })
}

Device (GPI0)
{
    Name (_HID, "SPRD0011")
    Name (_UID, Zero)
    Name (_CCA, One)
    Method (_STA, 0, NotSerialized) { Return (0x0F) }
    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x641B0000, 0x00010000)

        // All 16 AP GPIO banks share GIC SPI 61 (GSI 0x5D)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5D }
    })
}

Scope (\_SB.PMI0)
{
    Device (PEIC)
    {
        Name (_HID, "SPRD0012")
        Name (_UID, Zero)
        Method (_STA, 0, NotSerialized) { Return (Zero) }
        Name (_CRS, ResourceTemplate ()
        {
            Memory32Fixed (ReadWrite, 0x00000280, 0x00000080)
        })
        Name (_DSD, Package ()
        {
            ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
            Package ()
            {
                Package () { "pmic-local-irq", 0x04 }
            }
        })
    }
}
