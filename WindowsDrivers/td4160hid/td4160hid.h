/*
 * td4160hid.h - OmniVision TD4160 TCM SPI3 WDM HID Touchscreen Minidriver
 * Target: Infinix Smart 8 (X6525 / Unisoc Tiger T606 UMS9230), Windows 11 ARM64
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef _TD4160HID_H_
#define _TD4160HID_H_

#include <ntddk.h>
#include <hidport.h>

#define TD4160_POOL_TAG               '0614'

/* Hardware physical addresses (verified on live X6525) */
#define UMS9230_AP_APB_PHYS           0x20000000ULL
#define UMS9230_AP_APB_SIZE           0x00003000UL
#define UMS9230_AP_APB_SET_OFF        0x1000UL
#define UMS9230_AP_APB_SPI3_EB        (1UL << 8)
#define UMS9230_AP_APB_SPI3_LFIN_EB   (1UL << 21)

#define UMS9230_AP_CLK_PHYS           0x20010000ULL
#define UMS9230_AP_CLK_SIZE           0x00001000UL
#define UMS9230_AP_CLK_SPI3_CFG       0x58UL

#define UMS9230_SPI3_PHYS             0x20150000ULL
#define UMS9230_SPI3_SIZE             0x00001000UL
#define UMS9230_SPI3_SRC_CLK_HZ       26000000UL
#define UMS9230_SPI3_SPEED_HZ         6500000UL

#define UMS9230_AON_APB_PHYS          0x64000000ULL
#define UMS9230_AON_APB_SIZE          0x00003000UL
#define UMS9230_AON_APB_SET_OFF       0x1000UL
#define UMS9230_AON_APB_EB1           0x04UL
#define UMS9230_AON_APB_EB2           0x08UL
#define UMS9230_AON_APB_RTC_EB0       0x18UL
#define UMS9230_AON_GPIO_EB           (1UL << 1)
#define UMS9230_AON_EIC_EB            (1UL << 10)
#define UMS9230_AON_EIC_RTC_EB        (1UL << 5)
#define UMS9230_AON_EIC_RTCDV5_EB     (1UL << 6)

#define UMS9230_EIC_BANK2_PHYS        0x64120000ULL
#define UMS9230_EIC_BANK2_SIZE        0x00001000UL
#define TD4160_EIC_ASYNC_DATA_OFF     0xBCUL  /* 0x641200A0 + 0x1C */
#define TD4160_EIC_ASYNC_BIT          (1UL << 0)

#define UMS9230_AP_GPIO_PHYS          0x641B0000ULL
#define UMS9230_AP_GPIO_SIZE          0x00001000UL
#define TD4160_RESET_GPIO             145UL

/* Embedded HDL firmware generated from Silicon/Spreadtrum/ums9230/Drivers/SprdTd4160TouchDxe/HdlFirmware01.c */
extern const UCHAR  gTd4160HdlFirmware[];
extern const SIZE_T gTd4160HdlFirmwareSize;

#define TD4160_MAX_OBJECTS            16U
#define TD4160_HID_MAX_X              5759U
#define TD4160_HID_MAX_Y              12895U

#define REPORTID_TOUCH                0x01
#define REPORTID_MAX_COUNT            0x02

#pragma pack(push, 1)
typedef struct _TD4160_HID_INPUT_REPORT {
    UCHAR  ReportId;      /* 0x01 */
    UCHAR  Flags;         /* bit0=TipSwitch, bit1=InRange */
    UCHAR  ContactId;     /* 0 */
    USHORT X;             /* 0..5759 */
    USHORT Y;             /* 0..12895 */
    UCHAR  ContactCount;  /* 1 for down/move/up */
    USHORT ScanTime;      /* 100us ticks */
} TD4160_HID_INPUT_REPORT;

typedef struct _TCM_IDENTIFY {
    UCHAR  Version;
    UCHAR  Mode;
    UCHAR  PartNumber[16];
    ULONG  BuildId;
    USHORT MaxWriteSize;
} TCM_IDENTIFY;

typedef struct _TCM_APP_INFO {
    USHORT Version;
    USHORT Status;
    USHORT StaticConfigSize;
    USHORT DynamicConfigSize;
    USHORT AppConfigStartWriteBlock;
    USHORT AppConfigSize;
    USHORT MaxTouchReportConfigSize;
    USHORT MaxTouchReportPayloadSize;
    UCHAR  CustomerConfigId[16];
    USHORT MaxX;
    USHORT MaxY;
    USHORT MaxObjects;
    USHORT NumOfButtons;
    USHORT NumOfImageRows;
    USHORT NumOfImageCols;
    USHORT HasHybridData;
    USHORT NumOfForceElecs;
} TCM_APP_INFO;

typedef struct _HDL_AREA_DESC {
    ULONG Magic;
    CHAR  Id[16];
    ULONG Flags;
    ULONG FlashAddrWords;
    ULONG Length;
    ULONG Checksum;
} HDL_AREA_DESC;
#pragma pack(pop)

typedef struct _FW_AREA {
    const UCHAR *Data;
    ULONG       Size;
} FW_AREA;

typedef struct _TOUCH_OBJ {
    UCHAR Status;
    ULONG X;
    ULONG Y;
} TOUCH_OBJ;

typedef struct _TD4160_DEV_EXT {
    PDEVICE_OBJECT DeviceObject;
    PDEVICE_OBJECT NextDeviceObject;

    /* Mapped MMIO bases */
    PUCHAR Spi3Base;
    PUCHAR ApApbBase;
    PUCHAR ApClkBase;
    PUCHAR AonApbBase;
    PUCHAR EicBank2Base;
    PUCHAR ApGpioBase;

    /* Pending IOCTL_HID_READ_REPORT queue (cancel-safe) */
    IO_CSQ     ReadCsq;
    LIST_ENTRY ReadIrpList;
    KSPIN_LOCK ReadLock;

    /* Worker thread lifecycle */
    KEVENT  StopEvent;
    PVOID   WorkerThreadObj;
    BOOLEAN Started;

    /* TCM state */
    TCM_IDENTIFY Id;
    ULONG        WrChunk;
    USHORT       FwStatus;
    FW_AREA      AppCode;
    FW_AREA      AppCfg;
    FW_AREA      DispCfg;
    FW_AREA      OsCfg;

    ULONG     MaxX;
    ULONG     MaxY;
    ULONG     MaxObjects;
    PUCHAR    ReportCfg;
    SIZE_T    ReportCfgLen;
    TOUCH_OBJ Objs[TD4160_MAX_OBJECTS];

    BOOLEAN   LastActive;
    ULONG     LastX;
    ULONG     LastY;
} TD4160_DEV_EXT, *PTD4160_DEV_EXT;

#endif /* _TD4160HID_H_ */
