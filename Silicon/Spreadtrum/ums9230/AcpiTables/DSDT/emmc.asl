Device (EMMC)
{
    Name (_HID, "SPRD7140")
    Name (_UID, Zero)
    Name (_CCA, Zero)

    Method (_STA, 0, NotSerialized)
    {
        Return (0x0F)
    }

    Method (_RMV, 0, NotSerialized)
    {
        Return (Zero)
    }

    Device (SLOT)
    {
        Method (_ADR, 0, NotSerialized)
        {
            Return (0x08)
        }
        Method (_STA, 0, NotSerialized)
        {
            Return (0x0F)
        }
        Method (_RMV, 0, NotSerialized)
        {
            Return (Zero)
        }
    }

    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x201D0000, 0x00001000)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 0x2A }
    })

    /* Verified against live X6525 /proc/device-tree/soc/ap-apb/sdio@201d0000 and ums9230-clk.c */
    Name (_DSD, Package ()
    {
        ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package ()
        {
            Package () { "bus-width", 0x08 },
            Package () { "non-removable", One },
            Package () { "cap-mmc-hw-reset", One },
            Package () { "mmc-hs400-1_8v", One },
            Package () { "mmc-hs400-enhanced-strobe", One },
            Package () { "mmc-hs200-1_8v", One },
            Package () { "mmc-ddr-1_8v", One },
            Package () { "sprd,base-clock-khz", 390000 },
            Package () { "sprd,ap-clock-base", 0x20010000 },
            Package () { "sprd,ap-clock-length", 0x00001000 },
            Package () { "sprd,ap-clock-mux-offset", 0x00000084 },
            Package () { "sprd,ap-clock-mux-mask", 0x00000007 },
            Package () { "sprd,ap-clock-mux-value", 0x00000004 },
            Package () { "sprd,apapb-gate-base", 0x20000000 },
            Package () { "sprd,apapb-gate-length", 0x00003000 },
            Package () { "sprd,apapb-gate-offset", Zero },
            Package () { "sprd,apapb-gate-mask", 0x02000000 },
            Package () { "sprd,aon-gate-base", 0x64000000 },
            Package () { "sprd,aon-gate-length", 0x00003000 },
            Package () { "sprd,aon-gate-offset", 0x0000013C },
            Package () { "sprd,aon-emmc-2x-mask", 0x00000100 },
            Package () { "sprd,aon-emmc-1x-mask", 0x00000200 },
            Package () { "sprd,pmu-gate-base", 0x64020000 },
            Package () { "sprd,pmu-gate-length", 0x00003000 },
            Package () { "sprd,pmu-rpll-gate-offset", 0x00000A0C },
            Package () { "sprd,pmu-rpll-gate-mask", 0x00000004 },
            Package () { "sprd,gate-set-offset", 0x00001000 },
            Package () { "sprd,gate-clear-offset", 0x00002000 },
            Package () { "sprd,rpll-enable-delay-us", 480 },
            Package () { "sprd,adma-64bit", One },
            Package () { "sprd,delay-mmchs", Package () { 0x60, 0x2E, 0x2C, 0x2C } },
            Package () { "sprd,delay-ddr52", Package () { 0x3E, 0x6A, 0x48, 0x48 } },
            Package () { "sprd,delay-hs200", Package () { 0x7F, 0xB5, 0xB5, 0xB5 } },
            Package () { "sprd,delay-hs400", Package () { 0x3F, 0xB5, 0x3D, 0x3D } },
            Package () { "sprd,delay-hs400es", Package () { 0x40, 0x80, 0x3D, 0x3D } },
            Package () { "sprd,dll-auto-gate", One },
            Package () { "sprd,allow-pio-fallback", One }
        }
    })
}
