/*
 * sprdmusbnet.h - Unisoc UMS9230 (qogirl6) MUSB Peripheral RNDIS Ethernet Driver
 * Target: Infinix Smart 8 (X6525) - Windows 11 ARM64
 * Hardware ID: ACPI\SPRD0008
 *
 * Exposes a standard 480 Mbps USB 2.0 RNDIS Ethernet Gadget to any host
 * (Windows, Linux, Android, macOS) over a normal USB-C cable while charging.
 */

#pragma once

#include <ndis.h>

/* ==========================================================================
 * UMS9230 (qogirl6) Physical MMIO Windows (verified from live X6525 DT)
 * ========================================================================== */
#define UMS9230_MUSB_PHYS               0x64900000ULL
#define UMS9230_MUSB_SIZE               0x00002000U

#define UMS9230_AON_APB_PHYS            0x64000000ULL
#define UMS9230_AON_APB_SIZE            0x00003000U

#define UMS9230_ANLG_PHY_G2_PHYS        0x64570000ULL
#define UMS9230_ANLG_PHY_G2_SIZE        0x00003030U

#define UMS9230_ADI_PHYS                0x64200000ULL
#define UMS9230_ADI_SLAVE_OFFSET        0x00020000U
#define UMS9230_ADI_SLAVE_PHYS          0x64220000U
#define UMS9230_ADI_SIZE                0x00040000U

/* ADI master regs */
#define ADI_RD_CMD                      0x0028U
#define ADI_RD_DATA                     0x002CU
#define ADI_RD_BUSY                     0x80000000U

/* SC2730 PMIC regs (inside ADI slave window) */
#define SC2730_LDO_USB33_PD             0x19E8U
#define SC2730_LDO_USB33_VOL            0x19ECU
#define SC2730_LDO_USB33_3V3            0x00D2U
#define SC2730_CHGR_DET_FGU_CTRL        0x1BA0U /* bit0=1: route D+/D- to USB PHY */

/* AON_APB regs (sprd,qogirl6-regs.h) */
#define AON_APB_EB1                     0x0004U
#define AON_APB_EB2                     0x0008U
#define AON_APB_RST1                    0x0010U
#define AON_APB_CGM_REG1                0x0138U
#define AON_APB_OTG_PHY_TEST            0x0204U
#define AON_APB_OTG_PHY_CTRL            0x0208U

#define BIT_AON_OTG_UTMI_EB             (1U << 8)
#define BIT_AON_ANA_EB                  (1U << 12)
#define BIT_AON_ADI_EB                  (1U << 9)
#define BIT_AON_OTG_UTMI_SOFT_RST       (1U << 8)
#define BIT_AON_OTG_PHY_SOFT_RST        (1U << 9)
#define BIT_AON_CGM_DPHY_REF_EN         (1U << 10)
#define BIT_AON_CGM_OTG_REF_EN          (1U << 12)
#define BIT_AON_OTG_VBUS_VALID_PHYREG   (1U << 24)
#define BIT_AON_UTMI_WIDTH_SEL          (1U << 30)
#define BIT_AON_USB2_PHY_IDDIG          (1U << 3)

/* ANLG_PHY_G2 USB20 regs (phy-sprd-qogirl6.c) */
#define PHY_G2_UTMI_CTL1                0x0004U
#define PHY_G2_BATTER_PLL               0x0008U
#define PHY_G2_UTMI_CTL2                0x000CU
#define PHY_G2_TRIMMING                 0x0010U
#define PHY_G2_ISO_SW                   0x001CU
#define PHY_G2_REG_SEL_CFG_0            0x0020U

#define BIT_PHY_VBUSVLDEXT              (1U << 16)
#define BIT_PHY_DATABUS16_8             (1U << 28)
#define BIT_PHY_PS_PD_L                 (1U << 3)
#define BIT_PHY_PS_PD_S                 (1U << 4)
#define BIT_PHY_ISO_SW_EN               (1U << 0)
#define BIT_PHY_DPPULLDOWN              (1U << 4)
#define BIT_PHY_DMPULLDOWN              (1U << 3)
#define BIT_PHY_SEL_DPPULLDOWN          (1U << 2)
#define BIT_PHY_SEL_DMPULLDOWN          (1U << 1)

/* Exact X6525 DT device eye pattern */
#define X6525_HSPHY_DEVICE_EYE_PATTERN  0x06F3D1C0U

/* ==========================================================================
 * Mentor Graphics MUSB HDRC Registers
 * ========================================================================== */
#define MUSB_FADDR                      0x00U
#define MUSB_POWER                      0x01U
#define MUSB_INTRTX                     0x02U
#define MUSB_INTRRX                     0x04U
#define MUSB_INTRTXE                    0x06U
#define MUSB_INTRRXE                    0x08U
#define MUSB_INTRUSB                    0x0AU
#define MUSB_INTRUSBE                   0x0BU
#define MUSB_FRAME                      0x0CU
#define MUSB_INDEX                      0x0EU
#define MUSB_TESTMODE                   0x0FU

#define MUSB_CSR0                       0x12U
#define MUSB_COUNT0                     0x18U

#define MUSB_EP_TXMAXP(ep)              (0x100U + ((ep) * 0x10U) + 0x00U)
#define MUSB_EP_TXCSR(ep)               (0x100U + ((ep) * 0x10U) + 0x02U)
#define MUSB_EP_RXMAXP(ep)              (0x100U + ((ep) * 0x10U) + 0x04U)
#define MUSB_EP_RXCSR(ep)               (0x100U + ((ep) * 0x10U) + 0x06U)
#define MUSB_EP_RXCOUNT(ep)             (0x100U + ((ep) * 0x10U) + 0x08U)

#define MUSB_FIFO(ep)                   (0x20U + ((ep) * 4U))
#define MUSB_DEVCTL                     0x60U
#define MUSB_TXFIFOSZ                   0x62U
#define MUSB_RXFIFOSZ                   0x63U
#define MUSB_TXFIFOADD                  0x64U
#define MUSB_RXFIFOADD                  0x66U

/* POWER bits */
#define MUSB_POWER_SOFTCONN             (1U << 6)
#define MUSB_POWER_HSENAB               (1U << 5)
#define MUSB_POWER_HSMODE               (1U << 4)
#define MUSB_POWER_RESET                (1U << 3)

/* INTRUSB bits */
#define MUSB_INTR_SUSPEND               (1U << 0)
#define MUSB_INTR_RESUME                (1U << 1)
#define MUSB_INTR_RESET                 (1U << 2)
#define MUSB_INTR_DISCONNECT            (1U << 5)

/* Peripheral CSR0 bits */
#define MUSB_CSR0_RXPKTRDY              (1U << 0)
#define MUSB_CSR0_TXPKTRDY              (1U << 1)
#define MUSB_CSR0_P_SENTSTALL           (1U << 2)
#define MUSB_CSR0_P_DATAEND             (1U << 3)
#define MUSB_CSR0_P_SETUPEND            (1U << 4)
#define MUSB_CSR0_P_SENDSTALL           (1U << 5)
#define MUSB_CSR0_P_SVDRXPKTRDY         (1U << 6)
#define MUSB_CSR0_P_SVDSETUPEND         (1U << 7)
#define MUSB_CSR0_FLUSHFIFO             (1U << 8)

/* Peripheral TXCSR bits */
#define MUSB_TXCSR_TXPKTRDY             (1U << 0)
#define MUSB_TXCSR_FIFONOTEMPTY         (1U << 1)
#define MUSB_TXCSR_P_UNDERRUN           (1U << 2)
#define MUSB_TXCSR_FLUSHFIFO            (1U << 3)
#define MUSB_TXCSR_P_SENDSTALL          (1U << 4)
#define MUSB_TXCSR_P_SENTSTALL          (1U << 5)
#define MUSB_TXCSR_CLRDATATOG           (1U << 6)
#define MUSB_TXCSR_MODE                 (1U << 13)

/* Peripheral RXCSR bits */
#define MUSB_RXCSR_RXPKTRDY             (1U << 0)
#define MUSB_RXCSR_FIFOFULL             (1U << 1)
#define MUSB_RXCSR_P_OVERRUN            (1U << 2)
#define MUSB_RXCSR_FLUSHFIFO            (1U << 4)
#define MUSB_RXCSR_P_SENDSTALL          (1U << 5)
#define MUSB_RXCSR_P_SENTSTALL          (1U << 6)
#define MUSB_RXCSR_CLRDATATOG           (1U << 7)

/* Endpoints used by our RNDIS function */
#define EP_BULK_IN                      1U
#define EP_BULK_OUT                     2U
#define EP_INT_IN                       3U

/* ==========================================================================
 * USB & RNDIS Protocol Definitions
 * ========================================================================== */
#define USB_REQ_GET_STATUS              0x00U
#define USB_REQ_CLEAR_FEATURE           0x01U
#define USB_REQ_SET_FEATURE             0x03U
#define USB_REQ_SET_ADDRESS             0x05U
#define USB_REQ_GET_DESCRIPTOR          0x06U
#define USB_REQ_GET_CONFIGURATION       0x08U
#define USB_REQ_SET_CONFIGURATION       0x09U
#define USB_REQ_GET_INTERFACE           0x0AU
#define USB_REQ_SET_INTERFACE           0x0BU

#define USB_CDC_SEND_ENCAPSULATED_CMD   0x00U
#define USB_CDC_GET_ENCAPSULATED_RESP   0x01U
#define USB_MS_OS_VENDOR_CODE           0x20U

#define USB_DT_DEVICE                   0x01U
#define USB_DT_CONFIG                   0x02U
#define USB_DT_STRING                   0x03U
#define USB_DT_DEVICE_QUALIFIER         0x06U
#define USB_DT_OTHER_SPEED_CONFIG       0x07U

/* RNDIS Message Types */
#define RNDIS_MSG_PACKET                0x00000001U
#define RNDIS_MSG_INIT                  0x00000002U
#define RNDIS_MSG_INIT_C                0x80000002U
#define RNDIS_MSG_HALT                  0x00000003U
#define RNDIS_MSG_QUERY                 0x00000004U
#define RNDIS_MSG_QUERY_C               0x80000004U
#define RNDIS_MSG_SET                   0x00000005U
#define RNDIS_MSG_SET_C                 0x80000005U
#define RNDIS_MSG_RESET                 0x00000006U
#define RNDIS_MSG_RESET_C               0x80000006U
#define RNDIS_MSG_INDICATE              0x00000007U
#define RNDIS_MSG_KEEPALIVE             0x00000008U
#define RNDIS_MSG_KEEPALIVE_C           0x80000008U

#define RNDIS_STATUS_SUCCESS            0x00000000U
#define RNDIS_STATUS_FAILURE            0xC0000001U
#define RNDIS_STATUS_NOT_SUPPORTED      0xC00000BBU

#define RNDIS_PACKET_HDR_LEN            44U
#define ETH_HEADER_SIZE                 14U
#define ETH_MAX_DATA_SIZE               1500U
#define ETH_MAX_FRAME_SIZE              1514U
#define RNDIS_MAX_TRANSFER_SIZE         1580U

#define TX_RING_COUNT                   32U
#define TX_SLOT_SIZE                    1600U
#define RX_BUF_SIZE                     2048U

#define SPRD_NET_POOL_TAG               'NBSU'

#pragma pack(push, 1)
typedef struct _USB_SETUP_PACKET {
    UCHAR  bmRequestType;
    UCHAR  bRequest;
    USHORT wValue;
    USHORT wIndex;
    USHORT wLength;
} USB_SETUP_PACKET;

typedef struct _RNDIS_PACKET_MSG_HDR {
    ULONG MessageType;
    ULONG MessageLength;
    ULONG DataOffset;
    ULONG DataLength;
    ULONG OobDataOffset;
    ULONG OobDataLength;
    ULONG NumOobDataElements;
    ULONG PerPacketInfoOffset;
    ULONG PerPacketInfoLength;
    ULONG VcHandle;
    ULONG Reserved;
} RNDIS_PACKET_MSG_HDR;
#pragma pack(pop)

typedef enum _EP0_STATE {
    Ep0Idle = 0,
    Ep0DataIn,
    Ep0DataOut,
    Ep0StatusIn
} EP0_STATE;

typedef struct _TX_SLOT {
    ULONG Length;
    UCHAR Data[TX_SLOT_SIZE];
} TX_SLOT;

typedef struct _SPRD_NET_ADAPTER {
    NDIS_HANDLE     AdapterHandle;
    NDIS_HANDLE     NblPool;

    PUCHAR          MusbBase;
    PUCHAR          AonApbBase;
    PUCHAR          PhyG2Base;
    PUCHAR          AdiBase;

    /* Worker thread */
    PKTHREAD        WorkerThread;
    KEVENT          WakeEvent;
    LONG            Stopping;
    LONG            Paused;

    /* Network / NDIS state */
    UCHAR           LocalMac[6];
    UCHAR           HostMac[6];
    ULONG           PacketFilter;
    BOOLEAN         LinkUp;
    BOOLEAN         HighSpeed;
    BOOLEAN         EcmMode;
    UCHAR           Configured;
    UCHAR           DataAltSetting;
    UCHAR           PendingAddress;
    BOOLEAN         SetAddressPending;
    USHORT          BulkMaxPkt;

    /* EP0 state machine */
    EP0_STATE       Ep0State;
    UCHAR           Ep0TxBuf[512];
    ULONG           Ep0TxLen;
    ULONG           Ep0TxPos;
    UCHAR           Ep0RxBuf[512];
    ULONG           Ep0RxExpected;
    ULONG           Ep0RxPos;
    USB_SETUP_PACKET LastSetup;

    /* RNDIS control response queue */
    UCHAR           RndisRespBuf[512];
    ULONG           RndisRespLen;
    BOOLEAN         RndisRespReady;
    BOOLEAN         RndisNotifyPending;
    BOOLEAN         RndisInitialized;
    ULONG           HostPacketFilter;

    /* TX ring (NDIS -> EP1 IN) */
    NDIS_SPIN_LOCK  TxLock;
    TX_SLOT         TxRing[TX_RING_COUNT];
    ULONG           TxHead;
    ULONG           TxTail;
    ULONG           TxActiveOffset;
    BOOLEAN         TxInFlight;
    BOOLEAN         TxNeedZlp;

    /* RX buffer (EP2 OUT -> NDIS) */
    UCHAR           RxAccum[RX_BUF_SIZE];
    ULONG           RxAccumLen;
    PUCHAR          RxEthBuf;
    PMDL            RxEthMdl;
    PNET_BUFFER_LIST RxNbl;

    /* Statistics & Diag */
    ULONG64         TxPackets;
    ULONG64         RxPackets;
    ULONG64         TxBytes;
    ULONG64         RxBytes;
    ULONG64         TxErrors;
    ULONG64         RxErrors;
    ULONG           DiagBusResets;
    ULONG           DiagSetupPkts;
} SPRD_NET_ADAPTER, *PSPRD_NET_ADAPTER;
