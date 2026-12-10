// Arm Mali-G57 (Valhall r0p1, 0x9091) GPU device for UMS9230 (QogirL6)
// Verified against live Infinix Smart 8 (X6525) DTB /soc/mm/gpu@23100000:
//   reg = <0x0 0x23100000 0x0 0x100000>
//   interrupts = JOB/MMU/GPU shared GIC SPI 60 (0x3C) -> GSIV 92 (0x5C)
//   system-coherency = 0x1f (COHERENCY_NONE -> _CCA = 0)

Device (GPU0)
{
    Name (_HID, "SPRD9091")
    Name (_UID, Zero)
    Name (_CCA, Zero)
    Method (_STA, 0, NotSerialized)
    {
        Return (0x0F)
    }
    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x23100000, 0x00100000)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5C }
    })
}
