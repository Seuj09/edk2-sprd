/*
 * sprdsdhc.h - Spreadtrum/Unisoc UMS9230 (QogirL6) SDHCI-R11 eMMC Storport Miniport
 * Target: Infinix Smart 8 (X6525 / ACPI\SPRD7140), Windows 11 ARM64
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef _SPRDSDHC_H_
#define _SPRDSDHC_H_

#include <ntddk.h>
#include <storport.h>

/* Standard SCSI opcodes (avoiding <scsi.h>/<srb.h> redefinition clash with <storport.h>) */
#ifndef SCSIOP_TEST_UNIT_READY
#define SCSIOP_TEST_UNIT_READY          0x00
#define SCSIOP_INQUIRY                  0x12
#define SCSIOP_MODE_SENSE               0x1A
#define SCSIOP_START_STOP_UNIT          0x1B
#define SCSIOP_MEDIUM_REMOVAL           0x1E
#define SCSIOP_READ_CAPACITY            0x25
#define SCSIOP_READ                     0x28
#define SCSIOP_WRITE                    0x2A
#define SCSIOP_VERIFY                   0x2F
#define SCSIOP_SYNCHRONIZE_CACHE        0x35
#define SCSIOP_MODE_SENSE10             0x5A
#define SCSIOP_READ16                   0x88
#define SCSIOP_WRITE16                  0x8A
#define SCSIOP_VERIFY16                 0x8F
#define SCSIOP_SYNCHRONIZE_CACHE16      0x91
#define SCSIOP_READ_CAPACITY16          0x9E
#define SCSIOP_REPORT_LUNS              0xA0
#endif

#define EMMC_BASE_RATE                  390000000UL
#define EMMC_BLOCK_SIZE                 512UL
#define SPRD_BOUNCE_SIZE                (128UL * 1024UL)
#define SPRD_BOUNCE_BLOCKS              (SPRD_BOUNCE_SIZE / EMMC_BLOCK_SIZE)
#define ADMA2_MAX_DESC_COUNT            64UL

/* SDHCI standard registers */
#define SDHCI_32BIT_BLK_CNT             0x00UL
#define SDHCI_BLOCK_SIZE                0x04UL
#define SDHCI_BLOCK_COUNT               0x06UL
#define SDHCI_ARGUMENT                  0x08UL
#define SDHCI_TRANSFER_MODE             0x0CUL
#define SDHCI_COMMAND                   0x0EUL
#define SDHCI_RESPONSE0                 0x10UL
#define SDHCI_RESPONSE1                 0x14UL
#define SDHCI_RESPONSE2                 0x18UL
#define SDHCI_RESPONSE3                 0x1CUL
#define SDHCI_BUFFER                    0x20UL
#define SDHCI_PRESENT_STATE             0x24UL
#define SDHCI_HOST_CONTROL              0x28UL
#define SDHCI_POWER_CONTROL             0x29UL
#define SDHCI_CLOCK_CONTROL             0x2CUL
#define SDHCI_TIMEOUT_CONTROL           0x2EUL
#define SDHCI_SOFTWARE_RESET            0x2FUL
#define SDHCI_INT_STATUS                0x30UL
#define SDHCI_INT_ENABLE                0x34UL
#define SDHCI_SIGNAL_ENABLE             0x38UL
#define SDHCI_HOST_CONTROL2             0x3EUL
#define SDHCI_CAPABILITIES              0x40UL
#define SDHCI_ADMA_ERROR                0x54UL
#define SDHCI_ADMA_ADDRESS              0x58UL
#define SDHCI_ADMA_ADDRESS_HI           0x5CUL

/* Spreadtrum SDHCI-R11 vendor registers */
#define SDHCI_SPRD_REG_DLL_DLY_OFFSET   0x208UL
#define SDHCI_SPRD_REG_BUSY_POSI        0x250UL
#define SDHCI_SPRD_REG_DEBOUNCE         0x28CUL

#define SDHCI_RESET_ALL                 0x01U
#define SDHCI_RESET_CMD                 0x02U
#define SDHCI_RESET_DATA                0x04U
#define SDHCI_HW_RESET_CARD             0x08U

#define SDHCI_CLOCK_INT_EN              0x0001U
#define SDHCI_CLOCK_INT_STABLE          0x0002U
#define SDHCI_CLOCK_CARD_EN             0x0004U

#define SDHCI_CMD_INHIBIT               (1UL << 0)
#define SDHCI_DATA_INHIBIT              (1UL << 1)

#define SDHCI_INT_CMD_COMPLETE          (1UL << 0)
#define SDHCI_INT_XFER_COMPLETE         (1UL << 1)
#define SDHCI_INT_DMA_INT               (1UL << 3)
#define SDHCI_INT_BUF_WR_READY          (1UL << 4)
#define SDHCI_INT_BUF_RD_READY          (1UL << 5)
#define SDHCI_INT_ERROR                 (1UL << 15)
#define SDHCI_INT_ALL_MASK              0xFFFFFFFFUL

#define SDHCI_TRNS_DMA_EN               (1U << 0)
#define SDHCI_TRNS_BLK_CNT_EN           (1U << 1)
#define SDHCI_TRNS_AUTO_CMD12           (1U << 2)
#define SDHCI_TRNS_READ                 (1U << 4)
#define SDHCI_TRNS_MULTI                (1U << 5)

#define SDHCI_CTRL_DMA_MASK             0x18U
#define SDHCI_CTRL_ADMA2_32             0x10U
#define SDHCI_CTRL_ADMA2_64             0x18U

#define SDHCI_CTRL2_V4_MODE             (1U << 12)
#define SDHCI_CTRL2_64BIT_ADDR          (1U << 13)
#define SDHCI_CMD_DATA_PRESENT          (1U << 5)

#define SDHCI_SPRD_BIT_DLL_BAK          (1UL << 0)
#define SDHCI_SPRD_BIT_DLL_VAL          (1UL << 1)
#define SDHCI_SPRD_BIT_CMD_DLY_INV      (1UL << 13)
#define SDHCI_SPRD_BIT_POSRD_DLY_INV    (1UL << 21)
#define SDHCI_SPRD_BIT_INNR_CLK_AUTO_EN (1UL << 24)
#define SDHCI_SPRD_BIT_OUTR_CLK_AUTO_EN (1UL << 25)
#define SDHCI_SPRD_CLK_MAX_DIV          1023UL

#define EMMC_CMD_NONE                   0x0000U
#define EMMC_CMD_R1                     0x001AU
#define EMMC_CMD_R1B                    0x001BU
#define EMMC_CMD_R2                     0x0009U
#define EMMC_CMD_R3                     0x0002U

#define EMMC_RCA                        0x0001UL
#define EMMC_OCR_SECTOR                 (1UL << 30)
#define EMMC_OCR_VOLTAGE                0x00FF8080UL
#define EMMC_OCR_BUSY                   (1UL << 31)
#define EMMC_SWITCH_ACCESS_WRITE        0x03UL
#define EMMC_EXT_CSD_BUS_WIDTH          183U
#define EMMC_EXT_CSD_HS_TIMING          185U
#define EMMC_EXT_CSD_SEC_COUNT          212U
#define EMMC_BUS_WIDTH_8                2U
#define EMMC_HS_TIMING_HS               1U

#define ADMA2_ATTR_VALID                0x01U
#define ADMA2_ATTR_END                  0x02U
#define ADMA2_ATTR_ACT_TRAN             0x20U

#pragma pack(push, 1)
typedef struct _ADMA2_DESC_32 {
    USHORT Attr;
    USHORT Length;
    ULONG  AddressLo;
} ADMA2_DESC_32;

typedef struct _ADMA2_DESC_64 {
    USHORT Attr;
    USHORT Length;
    ULONG  AddressLo;
    ULONG  AddressHi;
    ULONG  Reserved; /* 16-byte descriptor required by SDHCI v4 64-bit ADMA2 */
} ADMA2_DESC_64;
#pragma pack(pop)

typedef struct _SPRD_DMA_AREA {
    UCHAR DescRaw[4096];
    UCHAR Bounce[SPRD_BOUNCE_SIZE];
} SPRD_DMA_AREA, *PSPRD_DMA_AREA;

typedef struct _SPRD_EMMC_EXT {
    PUCHAR                SdhciBase;
    PSPRD_DMA_AREA        DmaArea;
    PHYSICAL_ADDRESS      DescPhys;
    PHYSICAL_ADDRESS      BouncePhys;
    KSPIN_LOCK            IoLock;
    BOOLEAN               UsePio;
    BOOLEAN               UseAdma64;
    ULONG                 Rca;
    ULONG                 SectorCount;
    BOOLEAN               CardReady;
    UCHAR                 ExtCsdBuf[EMMC_BLOCK_SIZE];
} SPRD_EMMC_EXT, *PSPRD_EMMC_EXT;

#endif /* _SPRDSDHC_H_ */
