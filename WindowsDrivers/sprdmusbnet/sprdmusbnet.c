/*
 * sprdmusbnet.c - NDIS 6.30 Miniport + UMS9230 MUSB Peripheral RNDIS Ethernet Driver
 * Target: Infinix Smart 8 (X6525 / UMS9230 / qogirl6) - Windows 11 ARM64
 * Hardware ID: ACPI\SPRD0008
 */

#include "sprdmusbnet.h"

static NDIS_HANDLE gMiniportDriverHandle = NULL;

/* ==========================================================================
 * USB Descriptors (RNDIS + MS OS 1.0 Auto-Bind for Windows/Linux/Android)
 * ========================================================================== */

static const UCHAR gDeviceDesc[18] = {
    18, 0x01,               /* bLength, bDescriptorType (DEVICE) */
    0x00, 0x02,             /* bcdUSB 2.00 */
    0xEF, 0x02, 0x01,       /* Misc / Common / IAD */
    64,                     /* bMaxPacketSize0 */
    0x25, 0x05,             /* idVendor  0x0525 (Netchip / Linux-USB Gadget) */
    0xA2, 0xA4,             /* idProduct 0xA4A2 (RNDIS Ethernet Gadget) */
    0x00, 0x01,             /* bcdDevice 1.00 */
    1, 2, 3,                /* iManufacturer, iProduct, iSerialNumber */
    2                       /* bNumConfigurations (1=RNDIS, 2=CDC-ECM) */
};

static const UCHAR gDevQualifierDesc[10] = {
    10, 0x06,               /* bLength, DEVICE_QUALIFIER */
    0x00, 0x02,             /* bcdUSB 2.00 */
    0xEF, 0x02, 0x01,       /* Misc / Common / IAD */
    64,                     /* bMaxPacketSize0 */
    2,                      /* bNumConfigurations */
    0
};

/* High-Speed Configuration Descriptor (75 bytes, Bulk MPS = 512) */
static const UCHAR gConfigDescHs[75] = {
    /* Configuration Descriptor (9) */
    9, 0x02, 75, 0, 2, 1, 0, 0xC0, 250,
    /* Interface Association Descriptor (8): RNDIS (0xE0 / 0x01 / 0x03) */
    8, 0x0B, 0, 2, 0xE0, 0x01, 0x03, 0,
    /* Interface 0: RNDIS Control (9) */
    9, 0x04, 0, 0, 1, 0xE0, 0x01, 0x03, 0,
    /* CDC Header Functional (5) */
    5, 0x24, 0x00, 0x10, 0x01,
    /* CDC Call Management Functional (5) */
    5, 0x24, 0x01, 0x00, 0x01,
    /* CDC ACM Functional (4) */
    4, 0x24, 0x02, 0x00,
    /* CDC Union Functional (5) */
    5, 0x24, 0x06, 0x00, 0x01,
    /* EP3 IN Interrupt (7): MPS=16, bInterval=9 (32ms HS) */
    7, 0x05, 0x83, 0x03, 16, 0, 9,
    /* Interface 1: CDC Data (9) */
    9, 0x04, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    /* EP1 IN Bulk (7): MPS=512 */
    7, 0x05, 0x81, 0x02, 0x00, 0x02, 0,
    /* EP2 OUT Bulk (7): MPS=512 */
    7, 0x05, 0x02, 0x02, 0x00, 0x02, 0
};

/* Full-Speed Configuration Descriptor (75 bytes, Bulk MPS = 64) */
static const UCHAR gConfigDescFs[75] = {
    9, 0x02, 75, 0, 2, 1, 0, 0xC0, 250,
    8, 0x0B, 0, 2, 0xE0, 0x01, 0x03, 0,
    9, 0x04, 0, 0, 1, 0xE0, 0x01, 0x03, 0,
    5, 0x24, 0x00, 0x10, 0x01,
    5, 0x24, 0x01, 0x00, 0x01,
    4, 0x24, 0x02, 0x00,
    5, 0x24, 0x06, 0x00, 0x01,
    7, 0x05, 0x83, 0x03, 16, 0, 8,
    9, 0x04, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 0x05, 0x81, 0x02, 64, 0, 0,
    7, 0x05, 0x02, 0x02, 64, 0, 0
};

/* Config 2: CDC-ECM High-Speed (88 bytes) -> Android/Linux bind cdc_ether (eth0!) */
static const UCHAR gEcmConfigDescHs[88] = {
    /* Configuration Descriptor (9): bConfigurationValue = 2 */
    9, 0x02, 88, 0, 2, 2, 0, 0xC0, 250,
    /* IAD (8): CDC Ethernet Control Model (0x02 / 0x06 / 0x00) */
    8, 0x0B, 0, 2, 0x02, 0x06, 0x00, 0,
    /* Interface 0 Alt 0: CDC-ECM Control (9) */
    9, 0x04, 0, 0, 1, 0x02, 0x06, 0x00, 0,
    /* CDC Header Functional (5) */
    5, 0x24, 0x00, 0x10, 0x01,
    /* CDC Union Functional (5): Control=0, Data=1 */
    5, 0x24, 0x06, 0x00, 0x01,
    /* CDC Ethernet Networking Functional (13): iMAC=4, MTU+hdr=1514 (0x05EA) */
    13, 0x24, 0x0F, 4, 0, 0, 0, 0, 0xEA, 0x05, 0, 0, 0,
    /* EP3 IN Interrupt (7): MPS=16, bInterval=9 */
    7, 0x05, 0x83, 0x03, 16, 0, 9,
    /* Interface 1 Alt 0: CDC Data inactive, 0 endpoints (9) */
    9, 0x04, 1, 0, 0, 0x0A, 0x00, 0x00, 0,
    /* Interface 1 Alt 1: CDC Data active, 2 bulk endpoints (9) */
    9, 0x04, 1, 1, 2, 0x0A, 0x00, 0x00, 0,
    /* EP1 IN Bulk (7): MPS=512 */
    7, 0x05, 0x81, 0x02, 0x00, 0x02, 0,
    /* EP2 OUT Bulk (7): MPS=512 */
    7, 0x05, 0x02, 0x02, 0x00, 0x02, 0
};

/* Config 2: CDC-ECM Full-Speed (88 bytes) */
static const UCHAR gEcmConfigDescFs[88] = {
    9, 0x02, 88, 0, 2, 2, 0, 0xC0, 250,
    8, 0x0B, 0, 2, 0x02, 0x06, 0x00, 0,
    9, 0x04, 0, 0, 1, 0x02, 0x06, 0x00, 0,
    5, 0x24, 0x00, 0x10, 0x01,
    5, 0x24, 0x06, 0x00, 0x01,
    13, 0x24, 0x0F, 4, 0, 0, 0, 0, 0xEA, 0x05, 0, 0, 0,
    7, 0x05, 0x83, 0x03, 16, 0, 8,
    9, 0x04, 1, 0, 0, 0x0A, 0x00, 0x00, 0,
    9, 0x04, 1, 1, 2, 0x0A, 0x00, 0x00, 0,
    7, 0x05, 0x81, 0x02, 64, 0, 0,
    7, 0x05, 0x02, 0x02, 64, 0, 0
};

/* String 0: LangID en-US */
static const UCHAR gStrLangId[4] = { 4, 0x03, 0x09, 0x04 };

/* Microsoft OS 1.0 String Descriptor (index 0xEE): "MSFT100" + vendor code 0x20 */
static const UCHAR gStrMsOs[18] = {
    18, 0x03,
    'M', 0, 'S', 0, 'F', 0, 'T', 0, '1', 0, '0', 0, '0', 0,
    USB_MS_OS_VENDOR_CODE, 0x00
};

/* Microsoft OS 1.0 Extended Compat ID Descriptor -> auto-bind RNDIS on Windows hosts */
static const UCHAR gMsOsCompatId[40] = {
    40, 0, 0, 0,            /* dwLength = 40 */
    0x00, 0x01,             /* bcdVersion = 1.00 */
    0x04, 0x00,             /* wIndex = 4 (Extended Compat ID) */
    1,                      /* bCount = 1 */
    0, 0, 0, 0, 0, 0, 0,    /* Reserved */
    0,                      /* bFirstInterfaceNumber = 0 */
    1,                      /* Reserved = 1 */
    'R', 'N', 'D', 'I', 'S', 0, 0, 0,
    '5', '1', '6', '2', '0', '0', '1', 0,
    0, 0, 0, 0, 0, 0
};

/* Supported RNDIS OIDs reported to USB host */
static const ULONG gRndisSupportedOids[] = {
    0x00010101U, /* OID_GEN_SUPPORTED_LIST */
    0x00010102U, /* OID_GEN_HARDWARE_STATUS */
    0x00010103U, /* OID_GEN_MEDIA_SUPPORTED */
    0x00010104U, /* OID_GEN_MEDIA_IN_USE */
    0x00010106U, /* OID_GEN_MAXIMUM_FRAME_SIZE */
    0x00010107U, /* OID_GEN_LINK_SPEED */
    0x0001010AU, /* OID_GEN_TRANSMIT_BLOCK_SIZE */
    0x0001010BU, /* OID_GEN_RECEIVE_BLOCK_SIZE */
    0x0001010CU, /* OID_GEN_VENDOR_ID */
    0x0001010DU, /* OID_GEN_VENDOR_DESCRIPTION */
    0x0001010EU, /* OID_GEN_CURRENT_PACKET_FILTER */
    0x00010111U, /* OID_GEN_MAXIMUM_TOTAL_SIZE */
    0x00010114U, /* OID_GEN_MEDIA_CONNECT_STATUS */
    0x00010116U, /* OID_GEN_PHYSICAL_MEDIUM */
    0x00020101U, /* OID_GEN_XMIT_OK */
    0x00020102U, /* OID_GEN_RCV_OK */
    0x00020103U, /* OID_GEN_XMIT_ERROR */
    0x00020104U, /* OID_GEN_RCV_ERROR */
    0x00020105U, /* OID_GEN_RCV_NO_BUFFER */
    0x01010101U, /* OID_802_3_PERMANENT_ADDRESS */
    0x01010102U, /* OID_802_3_CURRENT_ADDRESS */
    0x01010103U, /* OID_802_3_MULTICAST_LIST */
    0x01010104U, /* OID_802_3_MAXIMUM_LIST_SIZE */
    0x01020101U, /* OID_802_3_RCV_ERROR_ALIGNMENT */
    0x01020102U, /* OID_802_3_XMIT_ONE_COLLISION */
    0x01020103U  /* OID_802_3_XMIT_MORE_COLLISIONS */
};

/* Local NDIS supported OIDs */
static const NDIS_OID gNdisSupportedOids[] = {
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_LOOKAHEAD,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED,
    OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_DRIVER_VERSION,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_GEN_STATISTICS,
    OID_GEN_LINK_STATE,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE,
    OID_802_3_RCV_ERROR_ALIGNMENT,
    OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS
};

/* ==========================================================================
 * MMIO & ADI Helpers
 * ========================================================================== */

static __forceinline UCHAR MusbR8(PSPRD_NET_ADAPTER a, ULONG off) {
    return READ_REGISTER_UCHAR((PUCHAR)(a->MusbBase + off));
}
static __forceinline VOID MusbW8(PSPRD_NET_ADAPTER a, ULONG off, UCHAR v) {
    WRITE_REGISTER_UCHAR((PUCHAR)(a->MusbBase + off), v);
}
static __forceinline USHORT MusbR16(PSPRD_NET_ADAPTER a, ULONG off) {
    return READ_REGISTER_USHORT((PUSHORT)(a->MusbBase + off));
}
static __forceinline VOID MusbW16(PSPRD_NET_ADAPTER a, ULONG off, USHORT v) {
    WRITE_REGISTER_USHORT((PUSHORT)(a->MusbBase + off), v);
}
static __forceinline ULONG MusbR32(PSPRD_NET_ADAPTER a, ULONG off) {
    return READ_REGISTER_ULONG((PULONG)(a->MusbBase + off));
}
static __forceinline VOID MusbW32(PSPRD_NET_ADAPTER a, ULONG off, ULONG v) {
    WRITE_REGISTER_ULONG((PULONG)(a->MusbBase + off), v);
}

static VOID RegUpdate32(PUCHAR base, ULONG off, ULONG clrMask, ULONG setMask) {
    ULONG v = READ_REGISTER_ULONG((PULONG)(base + off));
    v = (v & ~clrMask) | setMask;
    WRITE_REGISTER_ULONG((PULONG)(base + off), v);
    KeMemoryBarrier();
}

static USHORT AdiRead16(PSPRD_NET_ADAPTER a, USHORT reg) {
    ULONG i, d;
    WRITE_REGISTER_ULONG((PULONG)(a->AdiBase + ADI_RD_CMD), UMS9230_ADI_SLAVE_PHYS + (ULONG)reg);
    KeMemoryBarrier();
    KeStallExecutionProcessor(1);
    for (i = 0; i < 2000; i++) {
        d = READ_REGISTER_ULONG((PULONG)(a->AdiBase + ADI_RD_DATA));
        if ((d & ADI_RD_BUSY) == 0) {
            return (USHORT)(d & 0xFFFFU);
        }
        KeStallExecutionProcessor(1);
    }
    return 0xFFFFU;
}

static VOID AdiWrite16(PSPRD_NET_ADAPTER a, USHORT reg, USHORT val) {
    WRITE_REGISTER_ULONG((PULONG)(a->AdiBase + UMS9230_ADI_SLAVE_OFFSET + (ULONG)reg), (ULONG)val);
    KeMemoryBarrier();
    KeStallExecutionProcessor(1);
}

static VOID SleepMs(ULONG ms) {
    LARGE_INTEGER interval;
    interval.QuadPart = -((LONGLONG)ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static VOID MusbDiagWrite(PCWSTR Name, ULONG Value) {
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\sprdmusbnet\\Diag");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) {
        RtlInitUnicodeString(&valName, Name);
        (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(hKey);
    }
}

/* ==========================================================================
 * UMS9230 USB2 PHY & MUSB Peripheral Bring-up
 * ========================================================================== */

static VOID SprdUsbPhyInitPeripheral(PSPRD_NET_ADAPTER a) {
    USHORT v;
    ULONG i;

    /* 0. Ensure AON ADI & ANA clocks are enabled via atomic SET alias */
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x1000U + AON_APB_EB2), BIT_AON_ADI_EB);
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x1000U + AON_APB_EB1), BIT_AON_OTG_UTMI_EB | BIT_AON_ANA_EB);
    KeMemoryBarrier();

    /* 1. Power up SC2730 LDO_VDDUSB33 at 3.3V */
    v = AdiRead16(a, SC2730_LDO_USB33_VOL);
    if (v != 0xFFFFU) {
        AdiWrite16(a, SC2730_LDO_USB33_VOL, (USHORT)((v & ~0x00FFU) | SC2730_LDO_USB33_3V3));
    }
    v = AdiRead16(a, SC2730_LDO_USB33_PD);
    if (v != 0xFFFFU) {
        AdiWrite16(a, SC2730_LDO_USB33_PD, (USHORT)(v & ~0x0001U));
    }

    /* 2. Enable AON_APB USB clocks (using atomic SET alias +0x1000) & power on ANLG_PHY_G2 */
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x1000U + AON_APB_EB1), BIT_AON_OTG_UTMI_EB | BIT_AON_ANA_EB);
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x1000U + AON_APB_CGM_REG1), BIT_AON_CGM_OTG_REF_EN | BIT_AON_CGM_DPHY_REF_EN);
    KeMemoryBarrier();
    RegUpdate32(a->PhyG2Base, PHY_G2_ISO_SW, BIT_PHY_ISO_SW_EN, 0);
    RegUpdate32(a->PhyG2Base, PHY_G2_BATTER_PLL, BIT_PHY_PS_PD_L | BIT_PHY_PS_PD_S, 0);

    /* 3. Route D+/D- from BC1.2 charger detect to USB PHY */
    for (i = 0; i < 5; i++) {
        v = AdiRead16(a, SC2730_CHGR_DET_FGU_CTRL);
        if (v != 0xFFFFU) {
            if ((v & 1U) != 0) {
                break;
            }
            AdiWrite16(a, SC2730_CHGR_DET_FGU_CTRL, (USHORT)(v | 1U));
        }
        SleepMs(1);
    }

    /* 4. Configure UTMI 16-bit bus, VBUS valid, IDDIG=1 (peripheral) & eye pattern */
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x1000U + AON_APB_OTG_PHY_TEST), BIT_AON_OTG_VBUS_VALID_PHYREG);
    RegUpdate32(a->PhyG2Base, PHY_G2_UTMI_CTL1, 0xFFFFU, BIT_PHY_VBUSVLDEXT | BIT_PHY_DATABUS16_8);
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x1000U + AON_APB_OTG_PHY_CTRL), BIT_AON_UTMI_WIDTH_SEL | BIT_AON_USB2_PHY_IDDIG);
    WRITE_REGISTER_ULONG((PULONG)(a->PhyG2Base + PHY_G2_TRIMMING), X6525_HSPHY_DEVICE_EYE_PATTERN);
    KeMemoryBarrier();

    /* 5. Pulse PHY + UTMI soft reset (25 ms) using atomic SET (+0x1000) / CLR (+0x2000) */
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x1000U + AON_APB_RST1), BIT_AON_OTG_PHY_SOFT_RST | BIT_AON_OTG_UTMI_SOFT_RST);
    KeMemoryBarrier();
    SleepMs(25);
    WRITE_REGISTER_ULONG((PULONG)(a->AonApbBase + 0x2000U + AON_APB_RST1), BIT_AON_OTG_PHY_SOFT_RST | BIT_AON_OTG_UTMI_SOFT_RST);
    KeMemoryBarrier();
    SleepMs(2);

    /* 6. Disable host D+/D- pulldowns for peripheral mode */
    RegUpdate32(a->PhyG2Base, PHY_G2_REG_SEL_CFG_0, 0, BIT_PHY_SEL_DPPULLDOWN | BIT_PHY_SEL_DMPULLDOWN);
    RegUpdate32(a->PhyG2Base, PHY_G2_UTMI_CTL2, BIT_PHY_DPPULLDOWN | BIT_PHY_DMPULLDOWN, 0);
    RegUpdate32(a->PhyG2Base, PHY_G2_UTMI_CTL1, 0xFFFFU, BIT_PHY_VBUSVLDEXT | BIT_PHY_DATABUS16_8);
}

static VOID MusbConfigureEndpoints(PSPRD_NET_ADAPTER a) {
    USHORT bulkMps = a->HighSpeed ? 512U : 64U;
    a->BulkMaxPkt = bulkMps;

    /* EP1 IN (Bulk, 512B FIFO at 8-byte addr 0x08 -> offset 64) */
    MusbW8(a, MUSB_INDEX, EP_BULK_IN);
    MusbW8(a, MUSB_TXFIFOSZ, 6);        /* 8 << 6 = 512 bytes */
    MusbW16(a, MUSB_TXFIFOADD, 0x08);
    MusbW16(a, MUSB_EP_TXMAXP(EP_BULK_IN), bulkMps);
    MusbW16(a, MUSB_EP_TXCSR(EP_BULK_IN), MUSB_TXCSR_MODE | MUSB_TXCSR_CLRDATATOG | MUSB_TXCSR_FLUSHFIFO);
    MusbW16(a, MUSB_EP_TXCSR(EP_BULK_IN), MUSB_TXCSR_MODE | MUSB_TXCSR_CLRDATATOG | MUSB_TXCSR_FLUSHFIFO);

    /* EP2 OUT (Bulk, 512B FIFO at 8-byte addr 0x48 -> offset 576) */
    MusbW8(a, MUSB_INDEX, EP_BULK_OUT);
    MusbW8(a, MUSB_RXFIFOSZ, 6);        /* 512 bytes */
    MusbW16(a, MUSB_RXFIFOADD, 0x48);
    MusbW16(a, MUSB_EP_RXMAXP(EP_BULK_OUT), bulkMps);
    MusbW16(a, MUSB_EP_RXCSR(EP_BULK_OUT), MUSB_RXCSR_CLRDATATOG | MUSB_RXCSR_FLUSHFIFO);
    MusbW16(a, MUSB_EP_RXCSR(EP_BULK_OUT), MUSB_RXCSR_CLRDATATOG | MUSB_RXCSR_FLUSHFIFO);

    /* EP3 IN (Interrupt, 64B FIFO at 8-byte addr 0x88 -> offset 1088) */
    MusbW8(a, MUSB_INDEX, EP_INT_IN);
    MusbW8(a, MUSB_TXFIFOSZ, 3);        /* 8 << 3 = 64 bytes */
    MusbW16(a, MUSB_TXFIFOADD, 0x88);
    MusbW16(a, MUSB_EP_TXMAXP(EP_INT_IN), 16U);
    MusbW16(a, MUSB_EP_TXCSR(EP_INT_IN), MUSB_TXCSR_MODE | MUSB_TXCSR_CLRDATATOG | MUSB_TXCSR_FLUSHFIFO);

    MusbW8(a, MUSB_INDEX, 0);
}

static VOID MusbCoreStart(PSPRD_NET_ADAPTER a) {
    /* Soft-disconnect briefly so host sees fresh plug-in */
    MusbW8(a, MUSB_POWER, 0x00);
    MusbW8(a, MUSB_DEVCTL, 0x00);
    MusbW8(a, MUSB_TESTMODE, 0x00);
    MusbW8(a, MUSB_FADDR, 0x00);
    MusbW8(a, MUSB_INTRUSBE, 0x00);
    MusbW16(a, MUSB_INTRTXE, 0x0000);
    MusbW16(a, MUSB_INTRRXE, 0x0000);
    (VOID)MusbR8(a, MUSB_INTRUSB);
    (VOID)MusbR16(a, MUSB_INTRTX);
    (VOID)MusbR16(a, MUSB_INTRRX);

    SleepMs(50);

    a->HighSpeed = TRUE;
    MusbConfigureEndpoints(a);

    /* Connect pull-up in High-Speed capable Peripheral mode */
    MusbW8(a, MUSB_POWER, MUSB_POWER_HSENAB | MUSB_POWER_SOFTCONN);

    MusbDiagWrite(L"PhyInit", 1);
    MusbDiagWrite(L"PowerReg", (ULONG)MusbR8(a, MUSB_POWER));
    MusbDiagWrite(L"DevCtlReg", (ULONG)MusbR8(a, MUSB_DEVCTL));
    MusbDiagWrite(L"BusResets", 0);
    MusbDiagWrite(L"SetupPkts", 0);
    MusbDiagWrite(L"Configured", 0);
    MusbDiagWrite(L"LinkUp", 0);
}

static VOID MusbCoreStop(PSPRD_NET_ADAPTER a) {
    if (a->MusbBase != NULL) {
        MusbW8(a, MUSB_POWER, 0x00);
        MusbW8(a, MUSB_INTRUSBE, 0x00);
        MusbW16(a, MUSB_INTRTXE, 0x0000);
        MusbW16(a, MUSB_INTRRXE, 0x0000);
    }
}

/* ==========================================================================
 * FIFO Read / Write Helpers
 * ========================================================================== */

static VOID MusbFifoWrite(PSPRD_NET_ADAPTER a, ULONG ep, const UCHAR *buf, ULONG len) {
    ULONG off = MUSB_FIFO(ep);
    ULONG i = 0;
    while (i + 4 <= len) {
        ULONG v;
        NdisMoveMemory(&v, buf + i, 4);
        MusbW32(a, off, v);
        i += 4;
    }
    while (i < len) {
        MusbW8(a, off, buf[i++]);
    }
}

static VOID MusbFifoRead(PSPRD_NET_ADAPTER a, ULONG ep, UCHAR *buf, ULONG len) {
    ULONG off = MUSB_FIFO(ep);
    ULONG i = 0;
    while (i + 4 <= len) {
        ULONG v = MusbR32(a, off);
        NdisMoveMemory(buf + i, &v, 4);
        i += 4;
    }
    while (i < len) {
        buf[i++] = MusbR8(a, off);
    }
}

/* ==========================================================================
 * NDIS Link State Indication
 * ========================================================================== */

static VOID SprdNetIndicateLink(PSPRD_NET_ADAPTER a, BOOLEAN up) {
    NDIS_LINK_STATE linkState;
    NDIS_STATUS_INDICATION ind;

    if (a->LinkUp == up) {
        return;
    }
    a->LinkUp = up;
    MusbDiagWrite(L"LinkUp", up ? 1U : 0U);

    NdisZeroMemory(&linkState, sizeof(linkState));
    linkState.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
    linkState.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    linkState.Header.Size     = NDIS_SIZEOF_LINK_STATE_REVISION_1;
    linkState.MediaConnectState = up ? MediaConnectStateConnected : MediaConnectStateDisconnected;
    linkState.MediaDuplexState  = up ? MediaDuplexStateFull : MediaDuplexStateUnknown;
    linkState.XmitLinkSpeed     = up ? (a->HighSpeed ? 480000000ULL : 12000000ULL) : NDIS_LINK_SPEED_UNKNOWN;
    linkState.RcvLinkSpeed      = linkState.XmitLinkSpeed;
    linkState.PauseFunctions    = NdisPauseFunctionsUnsupported;

    NdisZeroMemory(&ind, sizeof(ind));
    ind.Header.Type     = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    ind.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    ind.Header.Size     = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
    ind.SourceHandle    = a->AdapterHandle;
    ind.StatusCode      = NDIS_STATUS_LINK_STATE;
    ind.StatusBuffer    = &linkState;
    ind.StatusBufferSize = sizeof(linkState);

    NdisMIndicateStatusEx(a->AdapterHandle, &ind);
}

/* ==========================================================================
 * RNDIS Control Message Processor
 * ========================================================================== */

static VOID RndisPutU32(UCHAR *buf, ULONG off, ULONG val) {
    NdisMoveMemory(buf + off, &val, 4);
}
static ULONG RndisGetU32(const UCHAR *buf, ULONG off) {
    ULONG val = 0;
    NdisMoveMemory(&val, buf + off, 4);
    return val;
}

static VOID RndisQueueResponse(PSPRD_NET_ADAPTER a, ULONG len) {
    a->RndisRespLen       = len;
    a->RndisRespReady     = TRUE;
    a->RndisNotifyPending = TRUE;
}

static VOID RndisHandleControlMessage(PSPRD_NET_ADAPTER a, const UCHAR *msg, ULONG len) {
    ULONG msgType, reqId;
    UCHAR *resp = a->RndisRespBuf;

    if (len < 12) {
        return;
    }

    msgType = RndisGetU32(msg, 0);
    reqId   = RndisGetU32(msg, 8);
    NdisZeroMemory(resp, sizeof(a->RndisRespBuf));

    switch (msgType) {
    case RNDIS_MSG_INIT:
        a->RndisInitialized = TRUE;
        RndisPutU32(resp, 0,  RNDIS_MSG_INIT_C);
        RndisPutU32(resp, 4,  52);                  /* MessageLength */
        RndisPutU32(resp, 8,  reqId);
        RndisPutU32(resp, 12, RNDIS_STATUS_SUCCESS);
        RndisPutU32(resp, 16, 1);                   /* MajorVersion */
        RndisPutU32(resp, 20, 0);                   /* MinorVersion */
        RndisPutU32(resp, 24, 1);                   /* DeviceFlags: Connectionless */
        RndisPutU32(resp, 28, 0);                   /* Medium: 802.3 */
        RndisPutU32(resp, 32, 1);                   /* MaxPacketsPerTransfer */
        RndisPutU32(resp, 36, RNDIS_MAX_TRANSFER_SIZE);
        RndisPutU32(resp, 40, 0);                   /* PacketAlignmentFactor */
        RndisPutU32(resp, 44, 0);
        RndisPutU32(resp, 48, 0);
        RndisQueueResponse(a, 52);
        break;

    case RNDIS_MSG_HALT:
        a->RndisInitialized = FALSE;
        a->HostPacketFilter = 0;
        SprdNetIndicateLink(a, FALSE);
        break;

    case RNDIS_MSG_QUERY: {
        ULONG oid = (len >= 16) ? RndisGetU32(msg, 12) : 0;
        ULONG status = RNDIS_STATUS_SUCCESS;
        ULONG infoLen = 0;
        UCHAR *info = resp + 24;
        ULONG v32 = 0;

        switch (oid) {
        case 0x00010101U: /* OID_GEN_SUPPORTED_LIST */
            infoLen = sizeof(gRndisSupportedOids);
            NdisMoveMemory(info, gRndisSupportedOids, infoLen);
            break;
        case 0x00010102U: /* OID_GEN_HARDWARE_STATUS */
        case 0x00010103U: /* OID_GEN_MEDIA_SUPPORTED */
        case 0x00010104U: /* OID_GEN_MEDIA_IN_USE */
        case 0x00010114U: /* OID_GEN_MEDIA_CONNECT_STATUS (0 = Connected) */
        case 0x00010116U: /* OID_GEN_PHYSICAL_MEDIUM */
        case 0x01020101U:
        case 0x01020102U:
        case 0x01020103U:
            v32 = 0;
            infoLen = 4;
            RndisPutU32(info, 0, v32);
            break;
        case 0x00010106U: /* OID_GEN_MAXIMUM_FRAME_SIZE */
            infoLen = 4;
            RndisPutU32(info, 0, ETH_MAX_DATA_SIZE);
            break;
        case 0x00010107U: /* OID_GEN_LINK_SPEED (100 bps units) */
            infoLen = 4;
            RndisPutU32(info, 0, a->HighSpeed ? 4800000U : 120000U);
            break;
        case 0x0001010AU: /* TRANSMIT_BLOCK_SIZE */
        case 0x0001010BU: /* RECEIVE_BLOCK_SIZE */
        case 0x00010111U: /* MAXIMUM_TOTAL_SIZE */
            infoLen = 4;
            RndisPutU32(info, 0, ETH_MAX_FRAME_SIZE);
            break;
        case 0x0001010CU: /* VENDOR_ID */
            infoLen = 4;
            RndisPutU32(info, 0, 0x00583635U);
            break;
        case 0x0001010DU: /* VENDOR_DESCRIPTION */ {
            static const char desc[] = "Infinix X6525 USB RNDIS";
            infoLen = sizeof(desc);
            NdisMoveMemory(info, desc, infoLen);
            break;
        }
        case 0x0001010EU: /* CURRENT_PACKET_FILTER */
            infoLen = 4;
            RndisPutU32(info, 0, a->HostPacketFilter);
            break;
        case 0x00020101U: /* XMIT_OK (from host's perspective = our RX) */
            infoLen = 4;
            RndisPutU32(info, 0, (ULONG)a->RxPackets);
            break;
        case 0x00020102U: /* RCV_OK (from host's perspective = our TX) */
            infoLen = 4;
            RndisPutU32(info, 0, (ULONG)a->TxPackets);
            break;
        case 0x00020103U: /* XMIT_ERROR */
        case 0x00020104U: /* RCV_ERROR */
        case 0x00020105U: /* RCV_NO_BUFFER */
            infoLen = 4;
            RndisPutU32(info, 0, 0);
            break;
        case 0x01010101U: /* OID_802_3_PERMANENT_ADDRESS */
        case 0x01010102U: /* OID_802_3_CURRENT_ADDRESS */
            infoLen = 6;
            NdisMoveMemory(info, a->HostMac, 6);
            break;
        case 0x01010104U: /* MAXIMUM_LIST_SIZE */
            infoLen = 4;
            RndisPutU32(info, 0, 32);
            break;
        default:
            status = RNDIS_STATUS_NOT_SUPPORTED;
            infoLen = 0;
            break;
        }

        RndisPutU32(resp, 0,  RNDIS_MSG_QUERY_C);
        RndisPutU32(resp, 4,  24 + infoLen);
        RndisPutU32(resp, 8,  reqId);
        RndisPutU32(resp, 12, status);
        RndisPutU32(resp, 16, infoLen);
        RndisPutU32(resp, 20, (infoLen > 0) ? 16 : 0);
        RndisQueueResponse(a, 24 + infoLen);
        break;
    }

    case RNDIS_MSG_SET: {
        ULONG oid = (len >= 16) ? RndisGetU32(msg, 12) : 0;
        ULONG infoLen = (len >= 20) ? RndisGetU32(msg, 16) : 0;
        ULONG infoOff = (len >= 24) ? RndisGetU32(msg, 20) : 0;

        if (oid == 0x0001010EU && infoLen >= 4 && (8 + infoOff + 4) <= len) {
            a->HostPacketFilter = RndisGetU32(msg, 8 + infoOff);
            SprdNetIndicateLink(a, (a->HostPacketFilter != 0) ? TRUE : FALSE);
        }

        RndisPutU32(resp, 0,  RNDIS_MSG_SET_C);
        RndisPutU32(resp, 4,  16);
        RndisPutU32(resp, 8,  reqId);
        RndisPutU32(resp, 12, RNDIS_STATUS_SUCCESS);
        RndisQueueResponse(a, 16);
        break;
    }

    case RNDIS_MSG_RESET:
        a->RxAccumLen = 0;
        RndisPutU32(resp, 0,  RNDIS_MSG_RESET_C);
        RndisPutU32(resp, 4,  16);
        RndisPutU32(resp, 8,  RNDIS_STATUS_SUCCESS);
        RndisPutU32(resp, 12, 0); /* AddressingReset = 0 */
        RndisQueueResponse(a, 16);
        break;

    case RNDIS_MSG_KEEPALIVE:
        RndisPutU32(resp, 0,  RNDIS_MSG_KEEPALIVE_C);
        RndisPutU32(resp, 4,  16);
        RndisPutU32(resp, 8,  reqId);
        RndisPutU32(resp, 12, RNDIS_STATUS_SUCCESS);
        RndisQueueResponse(a, 16);
        break;

    default:
        break;
    }
}

/* ==========================================================================
 * EP0 Control Pipe State Machine
 * ========================================================================== */

static ULONG BuildUtf16StringDesc(UCHAR *dst, const char *ascii) {
    ULONG i = 0;
    while (ascii[i] != '\0' && i < 60) {
        dst[2 + i * 2]     = (UCHAR)ascii[i];
        dst[2 + i * 2 + 1] = 0;
        i++;
    }
    dst[0] = (UCHAR)(2 + i * 2);
    dst[1] = 0x03;
    return 2 + i * 2;
}

static VOID Ep0SendNextChunk(PSPRD_NET_ADAPTER a) {
    ULONG rem = a->Ep0TxLen - a->Ep0TxPos;
    ULONG chunk = (rem > 64) ? 64 : rem;
    USHORT csr = MUSB_CSR0_TXPKTRDY;

    if (chunk > 0) {
        MusbFifoWrite(a, 0, a->Ep0TxBuf + a->Ep0TxPos, chunk);
        a->Ep0TxPos += chunk;
    }

    if (a->Ep0TxPos >= a->Ep0TxLen && chunk < 64) {
        csr |= MUSB_CSR0_P_DATAEND;
        a->Ep0State = Ep0Idle;
    } else if (a->Ep0TxPos >= a->Ep0TxLen && a->Ep0TxLen == a->LastSetup.wLength) {
        csr |= MUSB_CSR0_P_DATAEND;
        a->Ep0State = Ep0Idle;
    }

    MusbW16(a, MUSB_CSR0, csr);
}

static VOID Ep0StartInTransfer(PSPRD_NET_ADAPTER a, const UCHAR *data, ULONG len) {
    if (len > a->LastSetup.wLength) {
        len = a->LastSetup.wLength;
    }
    if (len > sizeof(a->Ep0TxBuf)) {
        len = sizeof(a->Ep0TxBuf);
    }
    if (len > 0) {
        NdisMoveMemory(a->Ep0TxBuf, data, len);
    }
    a->Ep0TxLen = len;
    a->Ep0TxPos = 0;
    a->Ep0State = Ep0DataIn;

    /* Clear RXPKTRDY first, then send first IN chunk */
    MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDRXPKTRDY);
    Ep0SendNextChunk(a);
}

static VOID Ep0StatusOk(PSPRD_NET_ADAPTER a) {
    a->Ep0State = Ep0StatusIn;
    MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDRXPKTRDY | MUSB_CSR0_P_DATAEND);
}

static VOID Ep0Stall(PSPRD_NET_ADAPTER a) {
    a->Ep0State = Ep0Idle;
    MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDRXPKTRDY | MUSB_CSR0_P_SENDSTALL);
}

static VOID Ep0HandleSetup(PSPRD_NET_ADAPTER a, const USB_SETUP_PACKET *s) {
    UCHAR reqType = s->bmRequestType & 0x60U;
    a->LastSetup = *s;
    a->DiagSetupPkts++;
    if (a->DiagSetupPkts <= 8 || (a->DiagSetupPkts % 16) == 0) {
        MusbDiagWrite(L"SetupPkts", a->DiagSetupPkts);
    }

    /* 1. Microsoft OS 1.0 Extended Compat ID Vendor Request */
    if (reqType == 0x40U && s->bRequest == USB_MS_OS_VENDOR_CODE && s->wIndex == 0x0004U) {
        Ep0StartInTransfer(a, gMsOsCompatId, sizeof(gMsOsCompatId));
        return;
    }

    /* 2. Class-Specific Requests (RNDIS + CDC-ECM on Interface 0) */
    if (reqType == 0x20U) {
        /* CDC-ECM SET_ETHERNET_PACKET_FILTER (0x43) / MULTICAST / PM */
        if (s->bRequest == 0x43U || s->bRequest == 0x40U || s->bRequest == 0x41U || s->bRequest == 0x42U) {
            if (a->EcmMode && s->bRequest == 0x43U) {
                a->HostPacketFilter = s->wValue;
                if (a->DataAltSetting == 1) {
                    SprdNetIndicateLink(a, TRUE);
                }
            }
            Ep0StatusOk(a);
            return;
        }
        if (s->bRequest == USB_CDC_SEND_ENCAPSULATED_CMD) {
            if (s->wLength == 0 || s->wLength > sizeof(a->Ep0RxBuf)) {
                Ep0Stall(a);
                return;
            }
            a->Ep0RxExpected = s->wLength;
            a->Ep0RxPos      = 0;
            a->Ep0State      = Ep0DataOut;
            MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDRXPKTRDY);
            return;
        }
        if (s->bRequest == USB_CDC_GET_ENCAPSULATED_RESP) {
            if (a->RndisRespReady && a->RndisRespLen > 0) {
                ULONG len = a->RndisRespLen;
                a->RndisRespReady = FALSE;
                Ep0StartInTransfer(a, a->RndisRespBuf, len);
            } else {
                UCHAR z = 0;
                Ep0StartInTransfer(a, &z, 1);
            }
            return;
        }
        Ep0Stall(a);
        return;
    }

    /* 3. Standard USB Device Requests */
    if (reqType != 0x00U) {
        Ep0Stall(a);
        return;
    }

    switch (s->bRequest) {
    case USB_REQ_GET_STATUS: {
        UCHAR st[2] = { 0x01, 0x00 }; /* Self-powered */
        if ((s->bmRequestType & 0x1FU) != 0) {
            st[0] = 0x00;
        }
        Ep0StartInTransfer(a, st, 2);
        break;
    }

    case USB_REQ_CLEAR_FEATURE:
    case USB_REQ_SET_FEATURE:
        Ep0StatusOk(a);
        break;

    case USB_REQ_SET_ADDRESS:
        a->PendingAddress    = (UCHAR)(s->wValue & 0x7FU);
        a->SetAddressPending = TRUE;
        Ep0StatusOk(a);
        break;

    case USB_REQ_GET_DESCRIPTOR: {
        UCHAR descType = (UCHAR)(s->wValue >> 8);
        UCHAR descIdx  = (UCHAR)(s->wValue & 0xFFU);

        if (descType == USB_DT_DEVICE) {
            Ep0StartInTransfer(a, gDeviceDesc, sizeof(gDeviceDesc));
        } else if (descType == USB_DT_CONFIG) {
            if (descIdx == 0) {
                Ep0StartInTransfer(a, a->HighSpeed ? gConfigDescHs : gConfigDescFs, 75);
            } else if (descIdx == 1) {
                Ep0StartInTransfer(a, a->HighSpeed ? gEcmConfigDescHs : gEcmConfigDescFs, 88);
            } else {
                Ep0Stall(a);
            }
        } else if (descType == USB_DT_OTHER_SPEED_CONFIG) {
            if (descIdx == 0) {
                UCHAR tmp[75];
                NdisMoveMemory(tmp, a->HighSpeed ? gConfigDescFs : gConfigDescHs, 75);
                tmp[1] = USB_DT_OTHER_SPEED_CONFIG;
                Ep0StartInTransfer(a, tmp, 75);
            } else if (descIdx == 1) {
                UCHAR tmp[88];
                NdisMoveMemory(tmp, a->HighSpeed ? gEcmConfigDescFs : gEcmConfigDescHs, 88);
                tmp[1] = USB_DT_OTHER_SPEED_CONFIG;
                Ep0StartInTransfer(a, tmp, 88);
            } else {
                Ep0Stall(a);
            }
        } else if (descType == USB_DT_DEVICE_QUALIFIER) {
            Ep0StartInTransfer(a, gDevQualifierDesc, sizeof(gDevQualifierDesc));
        } else if (descType == USB_DT_STRING) {
            UCHAR sbuf[128];
            ULONG slen;
            if (descIdx == 0) {
                Ep0StartInTransfer(a, gStrLangId, sizeof(gStrLangId));
            } else if (descIdx == 1) {
                slen = BuildUtf16StringDesc(sbuf, "Infinix X6525 WoA");
                Ep0StartInTransfer(a, sbuf, slen);
            } else if (descIdx == 2) {
                slen = BuildUtf16StringDesc(sbuf, "X6525 USB Ethernet");
                Ep0StartInTransfer(a, sbuf, slen);
            } else if (descIdx == 3) {
                slen = BuildUtf16StringDesc(sbuf, "X6525-UMS9230-0001");
                Ep0StartInTransfer(a, sbuf, slen);
            } else if (descIdx == 4) {
                /* CDC-ECM iMACAddress: 12 uppercase hex chars matching HostMac */
                slen = BuildUtf16StringDesc(sbuf, "025865250002");
                Ep0StartInTransfer(a, sbuf, slen);
            } else if (descIdx == 0xEEU) {
                Ep0StartInTransfer(a, gStrMsOs, sizeof(gStrMsOs));
            } else {
                Ep0Stall(a);
            }
        } else {
            Ep0Stall(a);
        }
        break;
    }

    case USB_REQ_GET_CONFIGURATION: {
        UCHAR cfg = a->Configured;
        Ep0StartInTransfer(a, &cfg, 1);
        break;
    }

    case USB_REQ_SET_CONFIGURATION:
        a->Configured     = (UCHAR)(s->wValue & 0xFFU);
        a->EcmMode        = (a->Configured == 2);
        a->DataAltSetting = 0;
        a->RxAccumLen     = 0;
        MusbDiagWrite(L"Configured", (ULONG)a->Configured);
        if (a->Configured != 0) {
            MusbConfigureEndpoints(a);
            if (a->EcmMode) {
                /* Send CDC NETWORK_CONNECTION=1 notification on EP3-IN */
                a->RndisNotifyPending = TRUE;
            }
        } else {
            SprdNetIndicateLink(a, FALSE);
        }
        Ep0StatusOk(a);
        break;

    case USB_REQ_GET_INTERFACE: {
        UCHAR alt = (s->wIndex == 1) ? a->DataAltSetting : 0;
        Ep0StartInTransfer(a, &alt, 1);
        break;
    }

    case USB_REQ_SET_INTERFACE:
        if (s->wIndex == 1) {
            a->DataAltSetting = (UCHAR)(s->wValue & 0xFFU);
            if (a->EcmMode) {
                if (a->DataAltSetting == 1) {
                    a->RxAccumLen = 0;
                    MusbConfigureEndpoints(a);
                    a->RndisNotifyPending = TRUE;
                    SprdNetIndicateLink(a, TRUE);
                } else {
                    SprdNetIndicateLink(a, FALSE);
                }
            }
        }
        Ep0StatusOk(a);
        break;

    default:
        Ep0Stall(a);
        break;
    }
}

static BOOLEAN MusbServiceEp0(PSPRD_NET_ADAPTER a) {
    USHORT csr;
    BOOLEAN didWork = FALSE;

    MusbW8(a, MUSB_INDEX, 0);
    csr = MusbR16(a, MUSB_CSR0);

    if (csr & MUSB_CSR0_P_SENTSTALL) {
        MusbW16(a, MUSB_CSR0, (USHORT)(csr & ~MUSB_CSR0_P_SENTSTALL));
        a->Ep0State = Ep0Idle;
        didWork = TRUE;
    }

    if (csr & MUSB_CSR0_P_SETUPEND) {
        MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDSETUPEND);
        a->Ep0State = Ep0Idle;
        didWork = TRUE;
        csr = MusbR16(a, MUSB_CSR0);
    }

    /* Apply latched SET_ADDRESS right after status stage completes */
    if (a->SetAddressPending && a->Ep0State == Ep0StatusIn && (csr & MUSB_CSR0_TXPKTRDY) == 0) {
        MusbW8(a, MUSB_FADDR, a->PendingAddress);
        a->SetAddressPending = FALSE;
        a->Ep0State = Ep0Idle;
        didWork = TRUE;
    } else if (a->Ep0State == Ep0StatusIn && (csr & MUSB_CSR0_TXPKTRDY) == 0) {
        a->Ep0State = Ep0Idle;
    }

    if (a->Ep0State == Ep0DataIn) {
        if ((csr & MUSB_CSR0_TXPKTRDY) == 0) {
            Ep0SendNextChunk(a);
            didWork = TRUE;
        }
        return didWork;
    }

    if (csr & MUSB_CSR0_RXPKTRDY) {
        USHORT cnt = MusbR16(a, MUSB_COUNT0) & 0x7FU;
        didWork = TRUE;

        if (a->Ep0State == Ep0DataOut) {
            ULONG space = sizeof(a->Ep0RxBuf) - a->Ep0RxPos;
            ULONG copy  = (cnt < space) ? cnt : space;
            if (copy > 0) {
                MusbFifoRead(a, 0, a->Ep0RxBuf + a->Ep0RxPos, copy);
                a->Ep0RxPos += copy;
            }
            if (a->Ep0RxPos >= a->Ep0RxExpected || cnt < 64) {
                ULONG rxLen = a->Ep0RxPos;
                a->Ep0State = Ep0StatusIn;
                MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDRXPKTRDY | MUSB_CSR0_P_DATAEND);
                RndisHandleControlMessage(a, a->Ep0RxBuf, rxLen);
            } else {
                MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDRXPKTRDY);
            }
        } else {
            if (cnt == 8) {
                USB_SETUP_PACKET setup;
                MusbFifoRead(a, 0, (UCHAR *)&setup, 8);
                Ep0HandleSetup(a, &setup);
            } else {
                MusbW16(a, MUSB_CSR0, MUSB_CSR0_P_SVDRXPKTRDY | MUSB_CSR0_FLUSHFIFO);
            }
        }
    }

    return didWork;
}

/* ==========================================================================
 * EP3 IN (RNDIS RESPONSE_AVAILABLE Notification)
 * ========================================================================== */

static BOOLEAN MusbServiceIntIn(PSPRD_NET_ADAPTER a) {
    USHORT txcsr;
    static const UCHAR kRndisNotify[8] = { 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    static const UCHAR kEcmConnUp[8]   = { 0xA1, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00 };

    if (!a->RndisNotifyPending || a->Configured == 0) {
        return FALSE;
    }

    txcsr = MusbR16(a, MUSB_EP_TXCSR(EP_INT_IN));
    if (txcsr & MUSB_TXCSR_TXPKTRDY) {
        return FALSE;
    }

    if (a->EcmMode) {
        MusbFifoWrite(a, EP_INT_IN, kEcmConnUp, sizeof(kEcmConnUp));
    } else {
        MusbFifoWrite(a, EP_INT_IN, kRndisNotify, sizeof(kRndisNotify));
    }
    MusbW16(a, MUSB_EP_TXCSR(EP_INT_IN), MUSB_TXCSR_MODE | MUSB_TXCSR_TXPKTRDY);
    a->RndisNotifyPending = FALSE;
    return TRUE;
}

/* ==========================================================================
 * EP1 IN (Bulk TX: Windows NDIS -> USB Host)
 * ========================================================================== */

static BOOLEAN MusbServiceBulkTx(PSPRD_NET_ADAPTER a) {
    USHORT txcsr;
    BOOLEAN didWork = FALSE;

    if (a->Configured == 0) {
        return FALSE;
    }

    txcsr = MusbR16(a, MUSB_EP_TXCSR(EP_BULK_IN));
    if (txcsr & MUSB_TXCSR_TXPKTRDY) {
        return FALSE;
    }

    /* Send ZLP if previous transfer ended on exact BulkMaxPkt boundary */
    if (a->TxNeedZlp) {
        MusbW16(a, MUSB_EP_TXCSR(EP_BULK_IN), MUSB_TXCSR_MODE | MUSB_TXCSR_TXPKTRDY);
        a->TxNeedZlp = FALSE;
        return TRUE;
    }

    NdisAcquireSpinLock(&a->TxLock);
    if (a->TxHead != a->TxTail) {
        TX_SLOT *slot = &a->TxRing[a->TxHead];
        ULONG rem = slot->Length - a->TxActiveOffset;
        ULONG chunk = (rem > a->BulkMaxPkt) ? a->BulkMaxPkt : rem;

        MusbFifoWrite(a, EP_BULK_IN, slot->Data + a->TxActiveOffset, chunk);
        MusbW16(a, MUSB_EP_TXCSR(EP_BULK_IN), MUSB_TXCSR_MODE | MUSB_TXCSR_TXPKTRDY);

        a->TxActiveOffset += chunk;
        didWork = TRUE;

        if (a->TxActiveOffset >= slot->Length) {
            if (chunk == a->BulkMaxPkt) {
                a->TxNeedZlp = TRUE;
            }
            a->TxActiveOffset = 0;
            a->TxHead = (a->TxHead + 1) % TX_RING_COUNT;
            a->TxPackets++;
            if (a->EcmMode) {
                a->TxBytes += slot->Length;
            } else if (slot->Length > RNDIS_PACKET_HDR_LEN) {
                a->TxBytes += (slot->Length - RNDIS_PACKET_HDR_LEN);
            }
        }
    }
    NdisReleaseSpinLock(&a->TxLock);

    return didWork;
}

/* ==========================================================================
 * EP2 OUT (Bulk RX: USB Host -> Windows NDIS)
 * ========================================================================== */

static VOID SprdNetDeliverEthFrame(PSPRD_NET_ADAPTER a, const UCHAR *eth, ULONG ethLen) {
    PNET_BUFFER nb;

    if (ethLen < ETH_HEADER_SIZE || ethLen > ETH_MAX_FRAME_SIZE) {
        a->RxErrors++;
        return;
    }

    if (InterlockedCompareExchange(&a->Paused, 0, 0) != 0 || a->PacketFilter == 0) {
        return;
    }

    NdisMoveMemory(a->RxEthBuf, eth, ethLen);
    MmInitializeMdl(a->RxEthMdl, a->RxEthBuf, ethLen);
    MmBuildMdlForNonPagedPool(a->RxEthMdl);

    nb = NET_BUFFER_LIST_FIRST_NB(a->RxNbl);
    NET_BUFFER_FIRST_MDL(nb)         = a->RxEthMdl;
    NET_BUFFER_CURRENT_MDL(nb)       = a->RxEthMdl;
    NET_BUFFER_CURRENT_MDL_OFFSET(nb)= 0;
    NET_BUFFER_DATA_OFFSET(nb)       = 0;
    NET_BUFFER_DATA_LENGTH(nb)       = ethLen;
    NET_BUFFER_LIST_NEXT_NBL(a->RxNbl) = NULL;
    NET_BUFFER_LIST_STATUS(a->RxNbl)   = NDIS_STATUS_SUCCESS;

    a->RxPackets++;
    a->RxBytes += ethLen;

    NdisMIndicateReceiveNetBufferLists(
        a->AdapterHandle,
        a->RxNbl,
        NDIS_DEFAULT_PORT_NUMBER,
        1,
        NDIS_RECEIVE_FLAGS_RESOURCES
    );
}

static BOOLEAN MusbServiceBulkRx(PSPRD_NET_ADAPTER a) {
    USHORT rxcsr;
    USHORT cnt;

    if (a->Configured == 0) {
        return FALSE;
    }

    rxcsr = MusbR16(a, MUSB_EP_RXCSR(EP_BULK_OUT));
    if ((rxcsr & MUSB_RXCSR_RXPKTRDY) == 0) {
        return FALSE;
    }

    cnt = MusbR16(a, MUSB_EP_RXCOUNT(EP_BULK_OUT)) & 0x1FFFU;
    if (cnt > 0 && (a->RxAccumLen + cnt) <= RX_BUF_SIZE) {
        MusbFifoRead(a, EP_BULK_OUT, a->RxAccum + a->RxAccumLen, cnt);
        a->RxAccumLen += cnt;
    } else if (cnt > 0) {
        /* Overflow: drain and discard corrupt frame */
        UCHAR tmp[64];
        ULONG left = cnt;
        while (left > 0) {
            ULONG c = (left > sizeof(tmp)) ? sizeof(tmp) : left;
            MusbFifoRead(a, EP_BULK_OUT, tmp, c);
            left -= c;
        }
        a->RxAccumLen = 0;
        a->RxErrors++;
    }

    /* Clear RXPKTRDY so host can send next packet */
    MusbW16(a, MUSB_EP_RXCSR(EP_BULK_OUT), (USHORT)(rxcsr & ~MUSB_RXCSR_RXPKTRDY));

    /* CDC-ECM mode (Config 2): raw Ethernet frame terminated by short packet or ZLP */
    if (a->EcmMode) {
        if (cnt < a->BulkMaxPkt || a->RxAccumLen >= ETH_MAX_FRAME_SIZE) {
            if (a->RxAccumLen >= ETH_HEADER_SIZE) {
                SprdNetDeliverEthFrame(a, a->RxAccum, a->RxAccumLen);
            }
            a->RxAccumLen = 0;
        }
        return TRUE;
    }

    /* RNDIS mode (Config 1): parse 44-byte RNDIS_PACKET_MSG header */
    while (a->RxAccumLen >= RNDIS_PACKET_HDR_LEN) {
        ULONG msgType = RndisGetU32(a->RxAccum, 0);
        ULONG msgLen  = RndisGetU32(a->RxAccum, 4);
        ULONG dataOff = RndisGetU32(a->RxAccum, 8);
        ULONG dataLen = RndisGetU32(a->RxAccum, 12);

        if (msgType != RNDIS_MSG_PACKET || msgLen < RNDIS_PACKET_HDR_LEN || msgLen > RX_BUF_SIZE) {
            a->RxAccumLen = 0;
            a->RxErrors++;
            break;
        }

        if (a->RxAccumLen < msgLen) {
            /* Wait for next USB bulk packet */
            if (cnt < a->BulkMaxPkt) {
                /* Short packet terminated an incomplete message -> drop */
                a->RxAccumLen = 0;
                a->RxErrors++;
            }
            break;
        }

        if ((8 + dataOff + dataLen) <= msgLen && dataLen >= ETH_HEADER_SIZE && dataLen <= ETH_MAX_FRAME_SIZE) {
            SprdNetDeliverEthFrame(a, a->RxAccum + 8 + dataOff, dataLen);
        }

        /* Consume this RNDIS message from accumulation buffer */
        if (a->RxAccumLen > msgLen) {
            RtlMoveMemory(a->RxAccum, a->RxAccum + msgLen, a->RxAccumLen - msgLen);
            a->RxAccumLen -= msgLen;
        } else {
            a->RxAccumLen = 0;
        }
    }

    return TRUE;
}

/* ==========================================================================
 * MUSB Polling Worker Thread
 * ========================================================================== */

static VOID SprdUsbWorkerThread(PVOID Context) {
    PSPRD_NET_ADAPTER a = (PSPRD_NET_ADAPTER)Context;
    LARGE_INTEGER waitTime;

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    while (InterlockedCompareExchange(&a->Stopping, 0, 0) == 0) {
        UCHAR intrUsb;
        BOOLEAN busy = FALSE;
        ULONG burst = 0;

        do {
            busy = FALSE;

            intrUsb = MusbR8(a, MUSB_INTRUSB);
            if (intrUsb & MUSB_INTR_RESET) {
                UCHAR pwr = MusbR8(a, MUSB_POWER);
                a->DiagBusResets++;
                MusbDiagWrite(L"BusResets", a->DiagBusResets);
                MusbDiagWrite(L"PowerReg", (ULONG)pwr);
                MusbDiagWrite(L"DevCtlReg", (ULONG)MusbR8(a, MUSB_DEVCTL));
                a->HighSpeed         = ((pwr & MUSB_POWER_HSMODE) != 0);
                a->Configured        = 0;
                a->EcmMode           = FALSE;
                a->DataAltSetting    = 0;
                a->SetAddressPending = FALSE;
                a->Ep0State          = Ep0Idle;
                a->RndisRespReady    = FALSE;
                a->RndisNotifyPending = FALSE;
                a->RndisInitialized  = FALSE;
                a->HostPacketFilter  = 0;
                a->RxAccumLen        = 0;
                a->TxActiveOffset    = 0;
                a->TxNeedZlp         = FALSE;

                NdisAcquireSpinLock(&a->TxLock);
                a->TxHead = a->TxTail = 0;
                NdisReleaseSpinLock(&a->TxLock);

                MusbW8(a, MUSB_FADDR, 0);
                MusbConfigureEndpoints(a);
                SprdNetIndicateLink(a, FALSE);
                busy = TRUE;
            }

            if (intrUsb & (MUSB_INTR_DISCONNECT | MUSB_INTR_SUSPEND)) {
                if (a->LinkUp) {
                    SprdNetIndicateLink(a, FALSE);
                }
            }

            if (MusbServiceEp0(a))    busy = TRUE;
            if (MusbServiceIntIn(a))  busy = TRUE;
            if (MusbServiceBulkRx(a)) busy = TRUE;
            if (MusbServiceBulkTx(a)) busy = TRUE;

            burst++;
        } while (busy && burst < 64 && InterlockedCompareExchange(&a->Stopping, 0, 0) == 0);

        /* Sleep 1ms when configured/enumerating, or 5ms when idle; wakes immediately on TX */
        waitTime.QuadPart = a->Configured ? -10000LL : -50000LL;
        KeWaitForSingleObject(&a->WakeEvent, Executive, KernelMode, FALSE, &waitTime);
        KeClearEvent(&a->WakeEvent);
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ==========================================================================
 * NDIS 6.30 Miniport Handlers
 * ========================================================================== */

static NDIS_STATUS
SprdNetInitializeEx(
    _In_ NDIS_HANDLE MiniportAdapterHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters
    )
{
    PSPRD_NET_ADAPTER a = NULL;
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES regAttr;
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES genAttr;
    NET_BUFFER_LIST_POOL_PARAMETERS poolParams;
    PHYSICAL_ADDRESS pa;
    HANDLE threadHandle = NULL;
    NTSTATUS ntStatus;
    NDIS_STATUS status;

    UNREFERENCED_PARAMETER(MiniportDriverContext);
    UNREFERENCED_PARAMETER(MiniportInitParameters);

    a = (PSPRD_NET_ADAPTER)NdisAllocateMemoryWithTagPriority(
        MiniportAdapterHandle,
        sizeof(SPRD_NET_ADAPTER),
        SPRD_NET_POOL_TAG,
        NormalPoolPriority
    );
    if (a == NULL) {
        return NDIS_STATUS_RESOURCES;
    }
    NdisZeroMemory(a, sizeof(*a));

    a->AdapterHandle = MiniportAdapterHandle;
    /* Locally-administered MACs: .01 = X6525 Windows NIC, .02 = USB Host RNDIS peer */
    a->LocalMac[0] = 0x02; a->LocalMac[1] = 0x58; a->LocalMac[2] = 0x65;
    a->LocalMac[3] = 0x25; a->LocalMac[4] = 0x00; a->LocalMac[5] = 0x01;

    a->HostMac[0]  = 0x02; a->HostMac[1]  = 0x58; a->HostMac[2]  = 0x65;
    a->HostMac[3]  = 0x25; a->HostMac[4]  = 0x00; a->HostMac[5]  = 0x02;

    NdisAllocateSpinLock(&a->TxLock);
    KeInitializeEvent(&a->WakeEvent, NotificationEvent, FALSE);

    /* 1. Register Miniport Attributes */
    NdisZeroMemory(&regAttr, sizeof(regAttr));
    regAttr.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    regAttr.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    regAttr.Header.Size     = NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    regAttr.MiniportAdapterContext = a;
    regAttr.AttributeFlags  = NDIS_MINIPORT_ATTRIBUTES_NDIS_WDM | NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
    regAttr.CheckForHangTimeInSeconds = 0;
    regAttr.InterfaceType   = NdisInterfaceInternal;

    status = NdisMSetMiniportAttributes(MiniportAdapterHandle, (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&regAttr);
    if (status != NDIS_STATUS_SUCCESS) {
        goto fail;
    }

    NdisZeroMemory(&genAttr, sizeof(genAttr));
    genAttr.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    genAttr.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    genAttr.Header.Size     = NDIS_SIZEOF_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    genAttr.MediaType       = NdisMedium802_3;
    genAttr.PhysicalMediumType = NdisPhysicalMedium802_3;
    genAttr.MtuSize         = ETH_MAX_DATA_SIZE;
    genAttr.MaxXmitLinkSpeed = 480000000ULL;
    genAttr.MaxRcvLinkSpeed  = 480000000ULL;
    genAttr.XmitLinkSpeed   = NDIS_LINK_SPEED_UNKNOWN;
    genAttr.RcvLinkSpeed    = NDIS_LINK_SPEED_UNKNOWN;
    genAttr.MediaConnectState = MediaConnectStateDisconnected;
    genAttr.MediaDuplexState  = MediaDuplexStateFull;
    genAttr.LookaheadSize   = ETH_MAX_DATA_SIZE;
    genAttr.MacOptions      = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                              NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                              NDIS_MAC_OPTION_NO_LOOPBACK;
    genAttr.SupportedPacketFilters = NDIS_PACKET_TYPE_DIRECTED |
                                     NDIS_PACKET_TYPE_MULTICAST |
                                     NDIS_PACKET_TYPE_ALL_MULTICAST |
                                     NDIS_PACKET_TYPE_BROADCAST |
                                     NDIS_PACKET_TYPE_PROMISCUOUS;
    genAttr.MaxMulticastListSize = 32;
    genAttr.MacAddressLength     = 6;
    NdisMoveMemory(genAttr.PermanentMacAddress, a->LocalMac, 6);
    NdisMoveMemory(genAttr.CurrentMacAddress, a->LocalMac, 6);
    genAttr.AccessType           = NET_IF_ACCESS_BROADCAST;
    genAttr.DirectionType        = NET_IF_DIRECTION_SENDRECEIVE;
    genAttr.ConnectionType       = NET_IF_CONNECTION_DEDICATED;
    genAttr.IfType               = IF_TYPE_ETHERNET_CSMACD;
    genAttr.IfConnectorPresent   = TRUE;
    genAttr.SupportedStatistics  = NDIS_STATISTICS_XMIT_OK_SUPPORTED |
                                   NDIS_STATISTICS_RCV_OK_SUPPORTED |
                                   NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
                                   NDIS_STATISTICS_RCV_ERROR_SUPPORTED;
    genAttr.SupportedOidList     = (PNDIS_OID)gNdisSupportedOids;
    genAttr.SupportedOidListLength = sizeof(gNdisSupportedOids);

    status = NdisMSetMiniportAttributes(MiniportAdapterHandle, (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&genAttr);
    if (status != NDIS_STATUS_SUCCESS) {
        goto fail;
    }

    /* 2. Allocate reusable RX NBL + MDL + buffer */
    NdisZeroMemory(&poolParams, sizeof(poolParams));
    poolParams.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
    poolParams.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.Header.Size     = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.ProtocolId      = NDIS_PROTOCOL_ID_DEFAULT;
    poolParams.fAllocateNetBuffer = TRUE;
    poolParams.ContextSize     = 0;
    poolParams.PoolTag         = SPRD_NET_POOL_TAG;
    poolParams.DataSize        = 0;

    a->NblPool = NdisAllocateNetBufferListPool(MiniportAdapterHandle, &poolParams);
    if (a->NblPool == NULL) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }

    a->RxEthBuf = (PUCHAR)NdisAllocateMemoryWithTagPriority(
        MiniportAdapterHandle,
        RX_BUF_SIZE,
        SPRD_NET_POOL_TAG,
        NormalPoolPriority
    );
    if (a->RxEthBuf == NULL) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }

    a->RxEthMdl = IoAllocateMdl(a->RxEthBuf, RX_BUF_SIZE, FALSE, FALSE, NULL);
    if (a->RxEthMdl == NULL) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }
    MmBuildMdlForNonPagedPool(a->RxEthMdl);

    a->RxNbl = NdisAllocateNetBufferAndNetBufferList(a->NblPool, 0, 0, a->RxEthMdl, 0, 0);
    if (a->RxNbl == NULL) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }
    a->RxNbl->SourceHandle = MiniportAdapterHandle;

    /* 3. Map UMS9230 MMIO regions */
    pa.QuadPart = UMS9230_MUSB_PHYS;
    a->MusbBase = (PUCHAR)MmMapIoSpaceEx(pa, UMS9230_MUSB_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = UMS9230_AON_APB_PHYS;
    a->AonApbBase = (PUCHAR)MmMapIoSpaceEx(pa, UMS9230_AON_APB_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = UMS9230_ANLG_PHY_G2_PHYS;
    a->PhyG2Base = (PUCHAR)MmMapIoSpaceEx(pa, UMS9230_ANLG_PHY_G2_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = UMS9230_ADI_PHYS;
    a->AdiBase = (PUCHAR)MmMapIoSpaceEx(pa, UMS9230_ADI_SIZE, PAGE_READWRITE | PAGE_NOCACHE);

    if (!a->MusbBase || !a->AonApbBase || !a->PhyG2Base || !a->AdiBase) {
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }

    /* 4. Bring up UMS9230 USB2 PHY & MUSB in High-Speed Peripheral mode */
    SprdUsbPhyInitPeripheral(a);
    MusbCoreStart(a);

    /* 5. Launch MUSB worker thread */
    ntStatus = PsCreateSystemThread(&threadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL, SprdUsbWorkerThread, a);
    if (!NT_SUCCESS(ntStatus)) {
        status = NDIS_STATUS_FAILURE;
        goto fail;
    }
    ObReferenceObjectByHandle(threadHandle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&a->WorkerThread, NULL);
    ZwClose(threadHandle);

    return NDIS_STATUS_SUCCESS;

fail:
    if (a != NULL) {
        MusbCoreStop(a);
        if (a->AdiBase)    MmUnmapIoSpace(a->AdiBase, UMS9230_ADI_SIZE);
        if (a->PhyG2Base)  MmUnmapIoSpace(a->PhyG2Base, UMS9230_ANLG_PHY_G2_SIZE);
        if (a->AonApbBase) MmUnmapIoSpace(a->AonApbBase, UMS9230_AON_APB_SIZE);
        if (a->MusbBase)   MmUnmapIoSpace(a->MusbBase, UMS9230_MUSB_SIZE);
        if (a->RxNbl)      NdisFreeNetBufferList(a->RxNbl);
        if (a->RxEthMdl)   IoFreeMdl(a->RxEthMdl);
        if (a->RxEthBuf)   NdisFreeMemory(a->RxEthBuf, RX_BUF_SIZE, 0);
        if (a->NblPool)    NdisFreeNetBufferListPool(a->NblPool);
        NdisFreeSpinLock(&a->TxLock);
        NdisFreeMemory(a, sizeof(*a), 0);
    }
    return status;
}

static VOID SprdNetHaltEx(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ NDIS_HALT_ACTION HaltAction) {
    PSPRD_NET_ADAPTER a = (PSPRD_NET_ADAPTER)MiniportAdapterContext;
    UNREFERENCED_PARAMETER(HaltAction);

    InterlockedExchange(&a->Stopping, 1);
    KeSetEvent(&a->WakeEvent, IO_NO_INCREMENT, FALSE);

    if (a->WorkerThread != NULL) {
        KeWaitForSingleObject(a->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(a->WorkerThread);
        a->WorkerThread = NULL;
    }

    MusbCoreStop(a);

    if (a->AdiBase)    MmUnmapIoSpace(a->AdiBase, UMS9230_ADI_SIZE);
    if (a->PhyG2Base)  MmUnmapIoSpace(a->PhyG2Base, UMS9230_ANLG_PHY_G2_SIZE);
    if (a->AonApbBase) MmUnmapIoSpace(a->AonApbBase, UMS9230_AON_APB_SIZE);
    if (a->MusbBase)   MmUnmapIoSpace(a->MusbBase, UMS9230_MUSB_SIZE);

    if (a->RxNbl)      NdisFreeNetBufferList(a->RxNbl);
    if (a->RxEthMdl)   IoFreeMdl(a->RxEthMdl);
    if (a->RxEthBuf)   NdisFreeMemory(a->RxEthBuf, RX_BUF_SIZE, 0);
    if (a->NblPool)    NdisFreeNetBufferListPool(a->NblPool);

    NdisFreeSpinLock(&a->TxLock);
    NdisFreeMemory(a, sizeof(*a), 0);
}

static NDIS_STATUS SprdNetPause(_In_ NDIS_HANDLE Ctx, _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS Params) {
    PSPRD_NET_ADAPTER a = (PSPRD_NET_ADAPTER)Ctx;
    UNREFERENCED_PARAMETER(Params);
    InterlockedExchange(&a->Paused, 1);
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS SprdNetRestart(_In_ NDIS_HANDLE Ctx, _In_ PNDIS_MINIPORT_RESTART_PARAMETERS Params) {
    PSPRD_NET_ADAPTER a = (PSPRD_NET_ADAPTER)Ctx;
    UNREFERENCED_PARAMETER(Params);
    InterlockedExchange(&a->Paused, 0);
    return NDIS_STATUS_SUCCESS;
}

static VOID
SprdNetSendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags
    )
{
    PSPRD_NET_ADAPTER a = (PSPRD_NET_ADAPTER)MiniportAdapterContext;
    PNET_BUFFER_LIST nbl = NetBufferLists;
    BOOLEAN woke = FALSE;

    UNREFERENCED_PARAMETER(PortNumber);

    while (nbl != NULL) {
        PNET_BUFFER nb = NET_BUFFER_LIST_FIRST_NB(nbl);
        NDIS_STATUS nblStatus = NDIS_STATUS_SUCCESS;

        if (!a->LinkUp || InterlockedCompareExchange(&a->Paused, 0, 0) != 0) {
            nblStatus = NDIS_STATUS_MEDIA_DISCONNECTED;
        } else {
            while (nb != NULL) {
                ULONG dataLen = NET_BUFFER_DATA_LENGTH(nb);
                if (dataLen >= ETH_HEADER_SIZE && dataLen <= ETH_MAX_FRAME_SIZE) {
                    NdisAcquireSpinLock(&a->TxLock);
                    ULONG nextTail = (a->TxTail + 1) % TX_RING_COUNT;
                    if (nextTail != a->TxHead) {
                        TX_SLOT *slot = &a->TxRing[a->TxTail];
                        ULONG hdrLen = a->EcmMode ? 0U : RNDIS_PACKET_HDR_LEN;
                        UCHAR *dst = slot->Data + hdrLen;
                        PMDL mdl = NET_BUFFER_CURRENT_MDL(nb);
                        ULONG mdlOff = NET_BUFFER_CURRENT_MDL_OFFSET(nb);
                        ULONG rem = dataLen;
                        ULONG copied = 0;

                        if (!a->EcmMode) {
                            RNDIS_PACKET_MSG_HDR *hdr = (RNDIS_PACKET_MSG_HDR *)slot->Data;
                            NdisZeroMemory(hdr, sizeof(*hdr));
                            hdr->MessageType   = RNDIS_MSG_PACKET;
                            hdr->MessageLength = RNDIS_PACKET_HDR_LEN + dataLen;
                            hdr->DataOffset    = RNDIS_PACKET_HDR_LEN - 8;
                            hdr->DataLength    = dataLen;
                        }

                        while (mdl != NULL && rem > 0) {
                            PUCHAR va = (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority);
                            ULONG mdlLen = MmGetMdlByteCount(mdl);
                            if (va == NULL) {
                                break;
                            }
                            if (mdlOff < mdlLen) {
                                ULONG avail = mdlLen - mdlOff;
                                ULONG take  = (rem < avail) ? rem : avail;
                                NdisMoveMemory(dst + copied, va + mdlOff, take);
                                copied += take;
                                rem -= take;
                                mdlOff = 0;
                            } else {
                                mdlOff -= mdlLen;
                            }
                            mdl = mdl->Next;
                        }

                        if (copied == dataLen) {
                            slot->Length = hdrLen + dataLen;
                            a->TxTail = nextTail;
                            woke = TRUE;
                        } else {
                            a->TxErrors++;
                        }
                    } else {
                        a->TxErrors++;
                    }
                    NdisReleaseSpinLock(&a->TxLock);
                }
                nb = NET_BUFFER_NEXT_NB(nb);
            }
        }

        NET_BUFFER_LIST_STATUS(nbl) = nblStatus;
        nbl = NET_BUFFER_LIST_NEXT_NBL(nbl);
    }

    if (woke) {
        KeSetEvent(&a->WakeEvent, IO_NO_INCREMENT, FALSE);
    }

    NdisMSendNetBufferListsComplete(
        a->AdapterHandle,
        NetBufferLists,
        (SendFlags & NDIS_SEND_FLAGS_DISPATCH_LEVEL) ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0
    );
}

static VOID SprdNetReturnNetBufferLists(_In_ NDIS_HANDLE Ctx, _In_ PNET_BUFFER_LIST Nbls, _In_ ULONG Flags) {
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Nbls);
    UNREFERENCED_PARAMETER(Flags);
}

static VOID SprdNetCancelSend(_In_ NDIS_HANDLE Ctx, _In_ PVOID CancelId) {
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(CancelId);
}

static NDIS_STATUS SprdNetOidRequest(_In_ NDIS_HANDLE Ctx, _In_ PNDIS_OID_REQUEST Req) {
    PSPRD_NET_ADAPTER a = (PSPRD_NET_ADAPTER)Ctx;

    if (Req->RequestType == NdisRequestQueryInformation ||
        Req->RequestType == NdisRequestQueryStatistics) {
        NDIS_OID oid = Req->DATA.QUERY_INFORMATION.Oid;
        PVOID buf    = Req->DATA.QUERY_INFORMATION.InformationBuffer;
        ULONG bufLen = Req->DATA.QUERY_INFORMATION.InformationBufferLength;
        ULONG v32 = 0;
        ULONG64 v64 = 0;
        const VOID *src = &v32;
        ULONG srcLen = sizeof(ULONG);
        NDIS_STATISTICS_INFO stats;
        NDIS_LINK_STATE ls;
        static const char kVendorDesc[] = "Infinix X6525 UMS9230 USB RNDIS";

        switch (oid) {
        case OID_GEN_SUPPORTED_LIST:
            src = gNdisSupportedOids; srcLen = sizeof(gNdisSupportedOids); break;
        case OID_GEN_HARDWARE_STATUS:
            v32 = NdisHardwareStatusReady; break;
        case OID_GEN_MEDIA_SUPPORTED:
        case OID_GEN_MEDIA_IN_USE:
            v32 = NdisMedium802_3; break;
        case OID_GEN_MAXIMUM_LOOKAHEAD:
        case OID_GEN_CURRENT_LOOKAHEAD:
        case OID_GEN_MAXIMUM_FRAME_SIZE:
            v32 = ETH_MAX_DATA_SIZE; break;
        case OID_GEN_MAXIMUM_TOTAL_SIZE:
        case OID_GEN_TRANSMIT_BLOCK_SIZE:
        case OID_GEN_RECEIVE_BLOCK_SIZE:
            v32 = ETH_MAX_FRAME_SIZE; break;
        case OID_GEN_TRANSMIT_BUFFER_SPACE:
            v32 = TX_RING_COUNT * ETH_MAX_FRAME_SIZE; break;
        case OID_GEN_RECEIVE_BUFFER_SPACE:
            v32 = 16 * ETH_MAX_FRAME_SIZE; break;
        case OID_GEN_LINK_SPEED:
            v32 = a->HighSpeed ? 4800000U : 120000U; break;
        case OID_GEN_VENDOR_ID:
            v32 = 0x00583635U; break;
        case OID_GEN_VENDOR_DESCRIPTION:
            src = kVendorDesc; srcLen = sizeof(kVendorDesc); break;
        case OID_GEN_VENDOR_DRIVER_VERSION:
            v32 = 0x00010000U; break;
        case OID_GEN_DRIVER_VERSION:
            v32 = 0x0630U; srcLen = sizeof(USHORT); break;
        case OID_GEN_CURRENT_PACKET_FILTER:
            v32 = a->PacketFilter; break;
        case OID_GEN_MAC_OPTIONS:
            v32 = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | NDIS_MAC_OPTION_NO_LOOPBACK; break;
        case OID_GEN_MEDIA_CONNECT_STATUS:
            v32 = a->LinkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected; break;
        case OID_GEN_MAXIMUM_SEND_PACKETS:
            v32 = TX_RING_COUNT; break;
        case OID_GEN_XMIT_OK:
            v64 = a->TxPackets; src = &v64; srcLen = (bufLen >= 8) ? 8 : 4; break;
        case OID_GEN_RCV_OK:
            v64 = a->RxPackets; src = &v64; srcLen = (bufLen >= 8) ? 8 : 4; break;
        case OID_GEN_XMIT_ERROR:
            v64 = a->TxErrors; src = &v64; srcLen = (bufLen >= 8) ? 8 : 4; break;
        case OID_GEN_RCV_ERROR:
            v64 = a->RxErrors; src = &v64; srcLen = (bufLen >= 8) ? 8 : 4; break;
        case OID_GEN_RCV_NO_BUFFER:
        case OID_802_3_RCV_ERROR_ALIGNMENT:
        case OID_802_3_XMIT_ONE_COLLISION:
        case OID_802_3_XMIT_MORE_COLLISIONS:
            v32 = 0; break;
        case OID_802_3_PERMANENT_ADDRESS:
        case OID_802_3_CURRENT_ADDRESS:
            src = a->LocalMac; srcLen = 6; break;
        case OID_802_3_MAXIMUM_LIST_SIZE:
            v32 = 32; break;
        case OID_GEN_STATISTICS:
            NdisZeroMemory(&stats, sizeof(stats));
            stats.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
            stats.Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
            stats.Header.Size     = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
            stats.SupportedStatistics = NDIS_STATISTICS_XMIT_OK_SUPPORTED | NDIS_STATISTICS_RCV_OK_SUPPORTED |
                                        NDIS_STATISTICS_XMIT_ERROR_SUPPORTED | NDIS_STATISTICS_RCV_ERROR_SUPPORTED;
            stats.ifHCOutUcastPkts = a->TxPackets;
            stats.ifHCInUcastPkts  = a->RxPackets;
            stats.ifHCOutOctets    = a->TxBytes;
            stats.ifHCInOctets     = a->RxBytes;
            stats.ifOutErrors      = a->TxErrors;
            stats.ifInErrors       = a->RxErrors;
            src = &stats; srcLen = sizeof(stats); break;
        case OID_GEN_LINK_STATE:
            NdisZeroMemory(&ls, sizeof(ls));
            ls.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
            ls.Header.Revision = NDIS_LINK_STATE_REVISION_1;
            ls.Header.Size     = NDIS_SIZEOF_LINK_STATE_REVISION_1;
            ls.MediaConnectState = a->LinkUp ? MediaConnectStateConnected : MediaConnectStateDisconnected;
            ls.MediaDuplexState  = a->LinkUp ? MediaDuplexStateFull : MediaDuplexStateUnknown;
            ls.XmitLinkSpeed     = a->LinkUp ? (a->HighSpeed ? 480000000ULL : 12000000ULL) : NDIS_LINK_SPEED_UNKNOWN;
            ls.RcvLinkSpeed      = ls.XmitLinkSpeed;
            src = &ls; srcLen = sizeof(ls); break;
        default:
            return NDIS_STATUS_NOT_SUPPORTED;
        }

        if (bufLen < srcLen) {
            Req->DATA.QUERY_INFORMATION.BytesNeeded = srcLen;
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        NdisMoveMemory(buf, src, srcLen);
        Req->DATA.QUERY_INFORMATION.BytesWritten = srcLen;
        return NDIS_STATUS_SUCCESS;
    }

    if (Req->RequestType == NdisRequestSetInformation) {
        NDIS_OID oid = Req->DATA.SET_INFORMATION.Oid;
        PVOID buf    = Req->DATA.SET_INFORMATION.InformationBuffer;
        ULONG bufLen = Req->DATA.SET_INFORMATION.InformationBufferLength;

        switch (oid) {
        case OID_GEN_CURRENT_PACKET_FILTER:
            if (bufLen < sizeof(ULONG)) {
                Req->DATA.SET_INFORMATION.BytesNeeded = sizeof(ULONG);
                return NDIS_STATUS_INVALID_LENGTH;
            }
            a->PacketFilter = *(PULONG)buf;
            Req->DATA.SET_INFORMATION.BytesRead = sizeof(ULONG);
            return NDIS_STATUS_SUCCESS;

        case OID_GEN_CURRENT_LOOKAHEAD:
            Req->DATA.SET_INFORMATION.BytesRead = (bufLen >= 4) ? 4 : bufLen;
            return NDIS_STATUS_SUCCESS;

        case OID_802_3_MULTICAST_LIST:
            Req->DATA.SET_INFORMATION.BytesRead = bufLen;
            return NDIS_STATUS_SUCCESS;

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
        }
    }

    return NDIS_STATUS_NOT_SUPPORTED;
}

static VOID SprdNetCancelOid(_In_ NDIS_HANDLE Ctx, _In_ PVOID ReqId) {
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(ReqId);
}

static BOOLEAN SprdNetCheckForHang(_In_ NDIS_HANDLE Ctx) {
    UNREFERENCED_PARAMETER(Ctx);
    return FALSE;
}

static NDIS_STATUS SprdNetReset(_In_ NDIS_HANDLE Ctx, _Out_ PBOOLEAN AddressingReset) {
    UNREFERENCED_PARAMETER(Ctx);
    *AddressingReset = FALSE;
    return NDIS_STATUS_SUCCESS;
}

static VOID SprdNetPnpNotify(_In_ NDIS_HANDLE Ctx, _In_ PNET_DEVICE_PNP_EVENT PnpEvent) {
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(PnpEvent);
}

static VOID SprdNetShutdown(_In_ NDIS_HANDLE Ctx, _In_ NDIS_SHUTDOWN_ACTION Action) {
    PSPRD_NET_ADAPTER a = (PSPRD_NET_ADAPTER)Ctx;
    UNREFERENCED_PARAMETER(Action);
    MusbCoreStop(a);
}

static VOID SprdNetDriverUnload(_In_ PDRIVER_OBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
    if (gMiniportDriverHandle != NULL) {
        NdisMDeregisterMiniportDriver(gMiniportDriverHandle);
        gMiniportDriverHandle = NULL;
    }
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath) {
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS mpChar;
    NDIS_STATUS status;

    NdisZeroMemory(&mpChar, sizeof(mpChar));
    mpChar.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    mpChar.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    mpChar.Header.Size     = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;

    mpChar.MajorNdisVersion = 6;
    mpChar.MinorNdisVersion = 30;
    mpChar.MajorDriverVersion = 1;
    mpChar.MinorDriverVersion = 0;

    mpChar.InitializeHandlerEx        = SprdNetInitializeEx;
    mpChar.HaltHandlerEx              = SprdNetHaltEx;
    mpChar.UnloadHandler              = SprdNetDriverUnload;
    mpChar.PauseHandler               = SprdNetPause;
    mpChar.RestartHandler             = SprdNetRestart;
    mpChar.OidRequestHandler          = SprdNetOidRequest;
    mpChar.SendNetBufferListsHandler  = SprdNetSendNetBufferLists;
    mpChar.ReturnNetBufferListsHandler= SprdNetReturnNetBufferLists;
    mpChar.CancelSendHandler          = SprdNetCancelSend;
    mpChar.CheckForHangHandlerEx      = SprdNetCheckForHang;
    mpChar.ResetHandlerEx             = SprdNetReset;
    mpChar.DevicePnPEventNotifyHandler= SprdNetPnpNotify;
    mpChar.ShutdownHandlerEx          = SprdNetShutdown;
    mpChar.CancelOidRequestHandler    = SprdNetCancelOid;

    status = NdisMRegisterMiniportDriver(DriverObject, RegistryPath, NULL, &mpChar, &gMiniportDriverHandle);
    return (status == NDIS_STATUS_SUCCESS) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}
