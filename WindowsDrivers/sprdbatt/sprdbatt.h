/*
 * sprdbatt.h - Unisoc SC2730 PMIC / FGU Battery Miniclass Driver
 * Target: Infinix Smart 8 (X6525 / UMS9230 / qogirl6) - Windows 11 ARM64
 * Hardware ID: ACPI\SPRD2730
 */

#pragma once

#include <ntddk.h>
#include <wmistr.h>
#include <wmilib.h>
#include <batclass.h>

/* UMS9230 ADI (SPI4) physical window */
#define SPRD_ADI_PHYS_BASE              0x64200000ULL
#define SPRD_ADI_SLAVE_OFFSET           0x00020000U
#define SPRD_ADI_SLAVE_PHYS_BASE        0x64220000U
#define SPRD_ADI_MMIO_SIZE              0x00040000U

#define REG_ADI_RD_CMD                  0x0028U
#define REG_ADI_RD_DATA                 0x002CU
#define REG_ADI_ARM_FIFO_STS            0x0030U
#define BIT_ADI_RD_BUSY                 0x80000000U
#define BIT_ADI_WR_FREQ                 0x80000000U
#define BIT_ADI_FIFO_FULL               0x00000800U
#define BIT_ADI_FIFO_EMPTY              0x00000400U
#define ADI_READ_TIMEOUT_US             2000U

/* SC2730 PMIC register offsets inside ADI slave window */
#define SC2730_MODULE_EN0               0x1808U
#define SC27XX_FGU_EN                   0x0080U /* BIT7 */
#define SC2730_RTC_CLK_EN0              0x1810U
#define SC27XX_FGU_RTC_EN               0x0040U /* BIT6 */

/* SC2730 Fuel Gauge Unit (fgu@c00) */
#define SC2730_FGU_BASE                 0x0C00U
#define SC2730_FGU_VOLTAGE              (SC2730_FGU_BASE + 0x20U)
#define SC2730_FGU_CURRENT              (SC2730_FGU_BASE + 0x2CU)
#define SC2730_FGU_CLBCNT_VALH          (SC2730_FGU_BASE + 0x68U)
#define SC2730_FGU_CLBCNT_VALL          (SC2730_FGU_BASE + 0x6CU)
#define SC2730_FGU_USER_AREA_SET        (SC2730_FGU_BASE + 0xA0U)
#define SC2730_FGU_USER_AREA_CLEAR      (SC2730_FGU_BASE + 0xA4U)
#define SC2730_FGU_USER_AREA            (SC2730_FGU_BASE + 0xA8U)
#define SC2730_FGU_USER_AREA_SET1       (SC2730_FGU_BASE + 0xC0U)
#define SC2730_FGU_USER_AREA_CLEAR1     (SC2730_FGU_BASE + 0xC4U)
#define SC2730_FGU_USER_AREA1           (SC2730_FGU_BASE + 0xC8U)

#define SC27XX_FGU_MODE_AREA_MASK       0xF000U
#define SC27XX_FGU_MODE_AREA_SHIFT      12U
#define SC27XX_FGU_CAP_AREA_MASK        0x0FFFU
#define SC27XX_FGU_DEFAULT_CAP          0x0FFFU
#define SC27XX_FGU_RTC2_RESET_VALUE     0x0A05U
#define SC27XX_FGU_NORMAL_POWERTON      0x5U

/* SC2730 BC1.2 / Charger VBUS status (bc1p2@1b9c) */
#define SC2730_CHARGER_STATUS           0x1B9CU
#define SC2730_CHARGER_VBUS_MASK        0x0BE0U /* BIT5|6|7|8|9|11 */

/* SC2730 FGU nominal scaling (X6525 DT: calib-resistance = 10000 uOhm) */
#define SC2730_FGU_VOLT_1000MV_ADC      683U
#define SC2730_FGU_CUR_1000MA_ADC       1366   /* 683 * 4 * 10000 / 20000 */
#define SC2730_FGU_CUR_BASE_ADC         8192
#define SPRD_BATT_FGU_SAMPLE_HZ         2

/* X6525 Battery Specs (DT: charge-full-design = 4950 mAh, nominal 3.85V) */
#define SPRD_BATT_DESIGN_MAH            4950
#define X6525_DESIGN_CAPACITY_MWH       19058U
#define X6525_FULL_CAPACITY_MWH         19058U
#define X6525_ALERT1_MWH                953U   /* 5% */
#define X6525_ALERT2_MWH                1906U  /* 10% */
#define X6525_GRANULARITY_MWH           190U   /* ~1% */
#define X6525_INTERNAL_RESISTANCE_MOHM  120
#define X6525_CRITICAL_VOLTAGE_MV       3350U

#define SPRD_BATT_TAG                   1U
#define SPRD_BATT_POLL_INTERVAL_MS      5000LL

typedef struct _SPRD_BATT_SAMPLE {
    ULONG   VoltageMv;
    LONG    CurrentMa;
    ULONG   OcvMv;
    ULONG   Percent;
    ULONG   RemainingMwh;
    LONG    RateMw;
    ULONG   PowerState;
    BOOLEAN VbusPresent;
    BOOLEAN Valid;
} SPRD_BATT_SAMPLE, *PSPRD_BATT_SAMPLE;

typedef struct _SPRD_BATT_EXT {
    PDEVICE_OBJECT      Fdo;
    PDEVICE_OBJECT      Pdo;
    PDEVICE_OBJECT      LowerDevice;
    PVOID               ClassHandle;
    KMUTEX              ClassInitLock;
    WMILIB_CONTEXT      WmiLibContext;
    BOOLEAN             WmiRegistered;

    PUCHAR              AdiBase;
    FAST_MUTEX          AdiLock;

    KTIMER              PollTimer;
    KDPC                PollDpc;
    PIO_WORKITEM        PollWorkItem;
    KEVENT              WorkItemIdleEvent;
    LONG                WorkItemQueued;
    LONG                Stopping;

    FAST_MUTEX          StateLock;
    BOOLEAN             HasSmoothPct;
    ULONG               SmoothPct;
    BOOLEAN             CcInit;
    LONG                InitClb;
    LONG                InitCap10;
    LONG                CurCap10;
    LONG                SavedCap10;
    SPRD_BATT_SAMPLE    LastSample;

    BOOLEAN             NotifyEnabled;
    BATTERY_NOTIFY      NotifySpec;
} SPRD_BATT_EXT, *PSPRD_BATT_EXT;
