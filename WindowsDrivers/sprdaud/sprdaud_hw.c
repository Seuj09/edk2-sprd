/*
 * sprdaud_hw.c - Unisoc UMS9230 (Infinix Smart 8 / X6525) hardware audio layer.
 *
 * Drives the verified UMS9230 speaker playback path:
 *   WaveRT 48 kHz 16-bit Stereo PCM -> VBC v4 AP FIFO (0x56480000)
 *   -> AGDSP SIPC (0x94380000 + Mailbox 0x641C0000 target 5, DAC0 -> VBCIF)
 *   -> AGCP Digital Codec (0x56750000, 48 kHz DAC_FS_MODE=1) -> AUDIF
 *   -> SC2730 A-die Digital AUDIF (0x0100/0x0108) + Analog Codec (0x1000..0x1100)
 *      (ANA_PMU0 VB/BG/BIAS -> ANA_CLK0 -> ANA_DCL0/1 -> ANA_CDC6 DACS ->
 *       ANA_CDC9 SDAPA -> ANA_CDC8 PA_G -> ANA_CDC14 PA_EN|PA_D_EN)
 *   -> External Class-K Speaker PA (AP GPIO 113, 13-pulse single-wire).
 *
 * SAFETY:
 *   - Never touches 0x56xxxxxx (AGCP) during boot/init; wakes lazily on playback.
 *   - Never uses RtlZeroMemory/RtlCopyMemory on PAGE_NOCACHE (avoids ARM64 DC ZVA).
 *   - Serializes all Start/Stop hardware transitions on a single kernel thread so
 *     rapid stream open/close/destroy can never race or use-after-free work items.
 */
#include "sprdaud_hw.h"

#define LOG_KEY             L"\\Registry\\Machine\\SOFTWARE\\SprdAud"

/* Audio SIPC shared memory (live X6525 DTB /audio-mem-mgr) */
#define AUD_SHM_PA          0x94380000ULL
#define AUD_SHM_MAP_SIZE    0x1000U
#define AUD_CMD_OFF         0x0000U
#define AUD_TX_RING_OFF     0x0400U
#define AUD_RX_RING_OFF     0x0900U
#define AUD_RING_HDR_OFF    0x0E00U
#define AUD_RING_SLOTS      64U

#define AMSG_CH_VBC_CTL          0U
#define SND_VBC_DSP_FUNC_STARTUP 4U
#define SND_VBC_DSP_FUNC_SHUTDN  5U
#define SND_VBC_DSP_FUNC_HWPARM  6U
#define SND_VBC_DSP_FUNC_TRIGGER 7U
#define VBC_DAI_ID_NORMAL_AP01   0U
#define DAC_OUT_FROM_VBCIF       1U

/* Byte offsets inside struct sprd_vbc_stream_startup_shutdown (vbc-phy-v4.h):
 *   0x00..0x27: stream_info (char name[32], int id, int stream)
 *   0x28:       dac_id (VBC_DA0 = 0)
 *   0x2C:       adc_id
 *   0x30:       ref_adc_id
 *   0x34..0x53: adc_source[4] (4 x 8 bytes)
 *   0x54..0x63: dac_out[2] (id, val) -> val = DAC_OUT_FROM_VBCIF (1) */
#define STARTUP_OFF_STREAM_ID   0x20U
#define STARTUP_OFF_STREAM_DIR  0x24U
#define STARTUP_OFF_DAC0_ID     0x54U
#define STARTUP_OFF_DAC0_VAL    0x58U
#define STARTUP_OFF_DAC1_ID     0x5CU
#define STARTUP_OFF_DAC1_VAL    0x60U

/* AON_APB / PMU_APB / Hardware Mailbox */
#define AON_APB_PA          0x64000000ULL
#define AON_APB_EB1_SET     0x1004U
#define AON_APB_GPIO_EB     0x00000002U
#define AON_APB_MBOX_EB     0x00000004U
#define AON_APB_AUD_ACC     0x014CU
#define AON_APB_AUD_ACC_SET 0x114CU
#define AON_APB_AUD_ACC_VAL 0x00000021U

#define PMU_APB_PA          0x64020000ULL
#define PMU_AUD_PWR_STATUS  0x0544U

#define MBOX_INBOX_PA       0x641C0000ULL
#define MBOX_ID_REG         0x00U
#define MBOX_MSG_LOW_REG    0x04U
#define MBOX_MSG_HIGH_REG   0x08U
#define MBOX_TRIGGER_REG    0x0CU
#define MBOX_TARGET_AGDSP   5U

/* SC2730 PMIC via ADI (slave range 0x64220000..0x64221FFF) */
#define ADI_PA              0x64200000ULL
#define ADI_SLAVE_PHYS      0x64220000UL
#define REG_ADI_RD_CMD      0x28U
#define REG_ADI_RD_DATA     0x2CU
#define BIT_RD_BUSY         0x80000000UL

/* SC2730 A-die AUD_TOPA_RF (CTL_BASE_AUD_TOPA_RF = 0x0100) */
#define SC2730_AUD_CFGA_CLK_EN      0x0100UL /* BIT(1) = CLK_AUD_TOPA_6P5M_EN */
#define SC2730_AUD_CFGA_LP_CTRL     0x0108UL /* BIT(4) = DAC_EN_R, BIT(2) = DAC_EN_L */

/* SC2730 Analog Audio Codec registers (CTL_BASE_AUD_CFGA_RF = 0x1000) */
#define SC2730_ANA_PMU0     0x1000UL /* BIT13=VB_EN, BIT9=BG_EN, BIT4=BIAS_EN */
#define SC2730_ANA_CLK0     0x1068UL /* BIT15=ANA_CLK, BIT13=DCL_32K, BIT12=DCL_6M5, BIT11=DIG_6M5, BIT8=DAC, BIT2=PA_32K */
#define SC2730_ANA_CDC5     0x1088UL /* BIT4=DAL_EN, BIT3=DAR_EN */
#define SC2730_ANA_CDC6     0x108CUL /* BIT4=DA_CCELL_PD(0!), BIT3=DAS_EN, BIT2=DAS_OS_EN, [1:0]=DAS_OS(2) */
#define SC2730_ANA_CDC8     0x1094UL /* [3:0]=PA_G (0..15 speaker analog gain) */
#define SC2730_ANA_CDC9     0x1098UL /* BIT4=SDAPA (SPKL mixer switch) */
#define SC2730_ANA_CDC14    0x10ACUL /* BIT6=PA_EN, BIT5=PA_D_EN, BIT0=PA_DPOP_BYP_EN */
#define SC2730_ANA_CDC17    0x10B8UL /* [15:11]=PA_RSV */
#define SC2730_ANA_CDC19    0x10C0UL /* [7:6]=PA_DPOP_RC_L */
#define SC2730_ANA_DCL0     0x10FCUL /* BIT15=RSTN_DCL_32K, BIT10=DRV_SOFT, BIT9=HPDPOP, BIT2=PA_OCP, BIT1=PA_DPOP, BIT0=DIG_DCL */
#define SC2730_ANA_DCL1     0x1100UL /* BIT9=DCL_EN, BIT2=DIG_CLK_FGU, BIT1=DRV_SOFT, BIT0=DIG_CLK_PA */

/* SC2730 Global registers (CTL_BASE_ANA_GLB = 0x1800) */
#define SC2730_CHIP_ID_LO   0x1800UL
#define SC2730_CHIP_ID_HI   0x1804UL
#define SC2730_ARM_MOD_EN   0x1808UL /* BIT4=ANA_AUD_EN */
#define SC2730_ARM_CLK_EN   0x180CUL /* BIT7=AUD_SCLK, BIT1=AUD_IF_6P5M, BIT0=AUD_IF */
#define SC2730_XTL_WAIT     0x1B78UL /* BIT8=XTL_EN */
#define SC2730_AUD_CTRL0    0x1B94UL /* BIT1=CLK_AUD_IF_6P5M_TX_INV_EN */

/* AP GPIO controller (X6525 external speaker PA: pin 113 = bank 7, bit 1) */
#define AP_GPIO_PA          0x641B0000ULL
#define SPK_PA_BANK_OFF     (7U * 0x80U)
#define SPK_PA_BIT          (1UL << 1)
#define GPIO_DATA_OFF       0x00U
#define GPIO_DMSK_OFF       0x04U
#define GPIO_DIR_OFF        0x08U

/* AGCP audio subsystem (mapped lazily only after AGCP wake confirmed!) */
#define AGCP_AHB_PA         0x56000000ULL
#define AGCP_AHB_EB0_SET    0x1000U
#define AGCP_EB_VBCIFD      (1UL << 13)
#define AGCP_EB_VBC         (1UL << 14)
#define AGCP_EB_AUD         (1UL << 19)
#define AGCP_EB_AUDIF_AUTO  (1UL << 20)
#define AGCP_EB_VBC_24M     (1UL << 21)

#define VBC_PA              0x56480000ULL
#define VBC_AUDPLY_FIFO_WR0 0x0000U
#define VBC_AUDPLY_FIFO_WR1 0x0004U
#define VBC_AUDPLY_FIFO_CTL 0x0020U
#define VBC_AUD_EN          0x002CU
#define VBC_AUD_CLR         0x0030U
#define VBC_AUDPLY_FIFO0_ST 0x0034U
#define VBC_FIFO_FULL_BIT   (1UL << 19)

#define DIG_CODEC_PA        0x56750000ULL
#define AUD_TOP_CTL         0x0000U
#define AUD_DAC_CTL         0x000CU /* BIT15=DAC_MUTE_EN, [3:0]=DAC_FS_MODE (1=48kHz!) */
#define AUD_SDM_CTL0        0x0010U
#define AUD_DNS_AUTOGATE_EN 0x0084U
#define AUD_DNS_SW          0x0088U

#pragma pack(push, 1)
typedef struct _AUD_SMSG {
    USHORT Command;
    USHORT Channel;
    ULONG  Param0;
    ULONG  Param1;
    ULONG  Param2;
    ULONG  Param3;
} AUD_SMSG;

typedef struct _VBC_STREAM_INFO {
    CHAR  Name[32];
    LONG  Id;
    LONG  Stream;
} VBC_STREAM_INFO;

typedef struct _VBC_HW_PARAMS {
    VBC_STREAM_INFO Info;
    ULONG Channels;
    ULONG Rate;
    ULONG Format;
} VBC_HW_PARAMS;
#pragma pack(pop)

typedef struct _SPRD_AUD_HW {
    BOOLEAN Initialized;
    BOOLEAN HwStreamActive;
    BOOLEAN AgcpReady;
    BOOLEAN DisableHwStream;
    KSPIN_LOCK FeedLock;

    /* Serialized worker thread for Start/Stop transitions */
    PKTHREAD WorkerThread;
    KEVENT   StateEvent;
    volatile LONG WantRun;
    volatile LONG CurRun;
    volatile BOOLEAN WorkerStop;
    ULONG WantRate;
    ULONG WantChannels;
    ULONG WantBits;

    PUCHAR Shm;
    PUCHAR Aon;
    PUCHAR Pmu;
    PUCHAR MboxIn;
    PUCHAR Adi;
    PUCHAR AdiSlave;
    PUCHAR Gpio;

    PUCHAR AgcpAhb;
    PUCHAR Vbc;
    PUCHAR DigCodec;

    LONG    VolumeDb[2];    /* 16.16 fixed-point dB, -96..0 */
    ULONG   GainQ8[2];      /* 0..256 linear scale */
    BOOLEAN Muted;

    ULONG   FramesFed;
    ULONG   FifoWrites;
    ULONG   StreamStarts;
} SPRD_AUD_HW;

static SPRD_AUD_HW g_Hw;

void SprdAudLogVal(PCWSTR Name, ULONG Val)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyPath, valName;
    HANDLE hKey = NULL;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    RtlInitUnicodeString(&keyPath, LOG_KEY);
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&valName, Name);
        ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Val, sizeof(Val));
        ZwFlushKey(hKey);
        ZwClose(hKey);
    }
}

static ULONG ReadSettingDword(PCWSTR Name, ULONG DefVal)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyPath, valName;
    HANDLE hKey = NULL;
    struct { KEY_VALUE_PARTIAL_INFORMATION Info; ULONG Pad; } buf;
    ULONG len = 0, out = DefVal;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return DefVal;
    RtlInitUnicodeString(&keyPath, LOG_KEY);
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&hKey, KEY_READ, &oa))) {
        RtlInitUnicodeString(&valName, Name);
        if (NT_SUCCESS(ZwQueryValueKey(hKey, &valName, KeyValuePartialInformation, &buf, sizeof(buf), &len)) &&
            buf.Info.Type == REG_DWORD && buf.Info.DataLength == sizeof(ULONG)) {
            out = *(ULONG UNALIGNED *)buf.Info.Data;
        }
        ZwClose(hKey);
    }
    return out;
}

static void SleepMs(ULONG Ms)
{
    LARGE_INTEGER d;
    d.QuadPart = -(LONGLONG)Ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &d);
}

static __inline ULONG Rd32(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Base + Off));
}

static __inline void Wr32(PUCHAR Base, ULONG Off, ULONG Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Base + Off), Val);
}

/* ARM64 PAGE_NOCACHE (Device-nGnRnE) MUST NOT use RtlZeroMemory/RtlCopyMemory
 * because memset uses DC ZVA which faults with Alignment Fault on Device memory. */
static void ShmZero32(PUCHAR Base, ULONG Off, ULONG Bytes)
{
    ULONG i;
    for (i = 0; i < Bytes; i += 4)
        Wr32(Base, Off + i, 0);
    KeMemoryBarrier();
}

static void ShmWrite32(PUCHAR Base, ULONG Off, const void *Src, ULONG Bytes)
{
    const ULONG *p = (const ULONG *)Src;
    ULONG i;
    for (i = 0; i < Bytes; i += 4)
        Wr32(Base, Off + i, p[i / 4]);
    KeMemoryBarrier();
}

static void ShmRead32(PUCHAR Base, ULONG Off, void *Dst, ULONG Bytes)
{
    ULONG *p = (ULONG *)Dst;
    ULONG i;
    for (i = 0; i < Bytes; i += 4)
        p[i / 4] = Rd32(Base, Off + i);
}

static BOOLEAN AdiRead16(ULONG PmicOff, USHORT *OutVal)
{
    ULONG i, val;
    if (g_Hw.Adi == NULL)
        return FALSE;
    Wr32(g_Hw.Adi, REG_ADI_RD_CMD, ADI_SLAVE_PHYS + PmicOff);
    for (i = 0; i < 2000; i++) {
        val = Rd32(g_Hw.Adi, REG_ADI_RD_DATA);
        if ((val & BIT_RD_BUSY) == 0) {
            *OutVal = (USHORT)(val & 0xFFFFUL);
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static void AdiWrite16(ULONG PmicOff, USHORT Val)
{
    if (g_Hw.AdiSlave == NULL)
        return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(g_Hw.AdiSlave + PmicOff), (ULONG)Val);
    KeMemoryBarrier();
    KeStallExecutionProcessor(15);
}

static void AdiUpdate16(ULONG PmicOff, USHORT Mask, USHORT Val)
{
    USHORT cur = 0;
    if (!AdiRead16(PmicOff, &cur))
        return;
    cur = (USHORT)((cur & ~Mask) | (Val & Mask));
    AdiWrite16(PmicOff, cur);
}

static void MboxRingAgdsp(ULONG MsgLo, ULONG MsgHi)
{
    if (g_Hw.MboxIn == NULL)
        return;
    Wr32(g_Hw.MboxIn, MBOX_ID_REG, MBOX_TARGET_AGDSP);
    Wr32(g_Hw.MboxIn, MBOX_MSG_LOW_REG, MsgLo);
    Wr32(g_Hw.MboxIn, MBOX_MSG_HIGH_REG, MsgHi);
    KeMemoryBarrier();
    Wr32(g_Hw.MboxIn, MBOX_TRIGGER_REG, 1U);
    KeMemoryBarrier();
}

static BOOLEAN AudSipcSendWait(USHORT Cmd, USHORT Ch, ULONG P0, ULONG P1, ULONG P2, ULONG P3, AUD_SMSG *ReplyOut)
{
    volatile ULONG *hdr;
    ULONG txWr, rxRd, rxWr, slot, i;
    AUD_SMSG msg;

    if (g_Hw.Shm == NULL || g_Hw.MboxIn == NULL)
        return FALSE;
    hdr = (volatile ULONG *)(g_Hw.Shm + AUD_RING_HDR_OFF);

    /* Drain any stale RX messages first */
    rxRd = hdr[2];
    rxWr = hdr[3];
    if (rxRd != rxWr) {
        hdr[2] = rxWr;
        KeMemoryBarrier();
    }

    txWr = hdr[1];
    slot = txWr % AUD_RING_SLOTS;
    msg.Command = Cmd;
    msg.Channel = Ch;
    msg.Param0 = P0;
    msg.Param1 = P1;
    msg.Param2 = P2;
    msg.Param3 = P3;
    ShmWrite32(g_Hw.Shm, AUD_TX_RING_OFF + slot * sizeof(AUD_SMSG), &msg, sizeof(msg));
    hdr[1] = txWr + 1;
    KeMemoryBarrier();

    MboxRingAgdsp(0, 0);

    for (i = 0; i < 40; i++) {
        rxRd = hdr[2];
        rxWr = hdr[3];
        if (rxWr != rxRd) {
            ULONG rslot = rxRd % AUD_RING_SLOTS;
            if (ReplyOut != NULL) {
                ShmRead32(g_Hw.Shm, AUD_RX_RING_OFF + rslot * sizeof(AUD_SMSG), ReplyOut, sizeof(AUD_SMSG));
            }
            hdr[2] = rxRd + 1;
            KeMemoryBarrier();
            return TRUE;
        }
        SleepMs(5);
    }
    return FALSE;
}

static void SetExtSpeakerPa(BOOLEAN On)
{
    ULONG bank = SPK_PA_BANK_OFF;
    ULONG dmsk, dir, dat, mode, paType;
    KIRQL oldIrql;

    if (g_Hw.Gpio == NULL)
        return;

    /* Ensure AP GPIO 113 (bank 7, bit 1) is unmasked & output */
    dmsk = Rd32(g_Hw.Gpio, bank + GPIO_DMSK_OFF) | SPK_PA_BIT;
    Wr32(g_Hw.Gpio, bank + GPIO_DMSK_OFF, dmsk);
    dir = Rd32(g_Hw.Gpio, bank + GPIO_DIR_OFF) | SPK_PA_BIT;
    Wr32(g_Hw.Gpio, bank + GPIO_DIR_OFF, dir);
    KeMemoryBarrier();

    dat = Rd32(g_Hw.Gpio, bank + GPIO_DATA_OFF);
    if (!On) {
        Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat & ~SPK_PA_BIT);
        KeMemoryBarrier();
        SprdAudLogVal(L"ExtPaOn", 0);
        return;
    }

    mode = ReadSettingDword(L"ExtPaMode", 13);
    paType = ReadSettingDword(L"ExtPaType", 0); /* 0=AW87xxx (2-3us), 1=FS1512N (300us+20us) */
    if (mode > 32) mode = 13;

    /* Hold low briefly to ensure clean power-down reset before pulse train */
    Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat & ~SPK_PA_BIT);
    KeMemoryBarrier();
    SleepMs(paType == 1 ? 2 : 1);

    /* Raise to DISPATCH_LEVEL during microsecond pulse train so scheduling
     * cannot stretch the single-wire pulse timing. */
    KeRaiseIrql(DISPATCH_LEVEL, &oldIrql);
    dat = Rd32(g_Hw.Gpio, bank + GPIO_DATA_OFF);
    if (paType == 1 && mode >= 1) {
        /* FS1512N: T_sta (300us HIGH), then (mode-1) 20us pulses, then hold HIGH */
        Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat | SPK_PA_BIT);
        KeStallExecutionProcessor(300);
        Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat & ~SPK_PA_BIT);
        KeStallExecutionProcessor(20);
        for (ULONG p = 1; p < mode; p++) {
            Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat | SPK_PA_BIT);
            KeStallExecutionProcessor(20);
            Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat & ~SPK_PA_BIT);
            KeStallExecutionProcessor(20);
        }
        Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat | SPK_PA_BIT);
    } else {
        /* AW87xxx / general Class-K: (mode-1) 2-3us pulses, then hold HIGH */
        for (ULONG p = 1; p < mode; p++) {
            Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat | SPK_PA_BIT);
            KeStallExecutionProcessor(2);
            Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat & ~SPK_PA_BIT);
            KeStallExecutionProcessor(2);
        }
        Wr32(g_Hw.Gpio, bank + GPIO_DATA_OFF, dat | SPK_PA_BIT);
    }
    KeMemoryBarrier();
    KeLowerIrql(oldIrql);

    /* Per Linux hook_general_spk: wait 22 ms for Class-K AMP to settle */
    SleepMs(22);
    SprdAudLogVal(L"ExtPaOn", 1);
}

static ULONG DbToGainQ8(LONG DbFixed16_16)
{
    LONG db = DbFixed16_16 >> 16;
    if (db >= 0) return 256;
    if (db <= -60) return 0;
    ULONG g = 256;
    LONG neg = -db;
    while (neg >= 6) {
        g >>= 1;
        neg -= 6;
    }
    static const ULONG fine[6] = { 256, 228, 203, 181, 161, 144 };
    return (g * fine[neg]) >> 8;
}

void SprdAudHwSetVolume(ULONG Channel, LONG DbFixed16_16)
{
    if (Channel > 1) return;
    if (DbFixed16_16 > 0) DbFixed16_16 = 0;
    if (DbFixed16_16 < (-96 * 65536)) DbFixed16_16 = -96 * 65536;
    g_Hw.VolumeDb[Channel] = DbFixed16_16;
    g_Hw.GainQ8[Channel] = DbToGainQ8(DbFixed16_16);
}

LONG SprdAudHwGetVolume(ULONG Channel)
{
    if (Channel > 1) return 0;
    return g_Hw.VolumeDb[Channel];
}

void SprdAudHwSetMute(BOOLEAN Muted)
{
    g_Hw.Muted = Muted;
}

BOOLEAN SprdAudHwGetMute(void)
{
    return g_Hw.Muted;
}

static BOOLEAN WakeAgcpAndMap(void)
{
    PHYSICAL_ADDRESS pa;
    ULONG i, pwr;

    if (g_Hw.AgcpReady)
        return TRUE;
    if (g_Hw.Aon == NULL || g_Hw.Pmu == NULL || g_Hw.MboxIn == NULL)
        return FALSE;

    /* agdsp_access_enable(): set ap_access_ena + send mailbox wake pulse 100 */
    Wr32(g_Hw.Aon, AON_APB_EB1_SET, AON_APB_GPIO_EB | AON_APB_MBOX_EB);
    Wr32(g_Hw.Aon, AON_APB_AUD_ACC_SET, AON_APB_AUD_ACC_VAL);
    KeMemoryBarrier();
    MboxRingAgdsp(100, 0);
    KeStallExecutionProcessor(50);

    pwr = 0xFFFFFFFFU;
    for (i = 0; i < 200; i++) {
        pwr = Rd32(g_Hw.Pmu, PMU_AUD_PWR_STATUS);
        if (((pwr >> 8) & 0x1FU) == 0)
            break;
        KeStallExecutionProcessor(50);
    }
    SprdAudLogVal(L"WakePwrStatus", pwr);
    if (((pwr >> 8) & 0x1FU) != 0)
        return FALSE;

    /* Map AGCP_AHB (0x56000000) and enable VBC + Digital Codec + AUDIF gates */
    pa.QuadPart = (LONGLONG)AGCP_AHB_PA;
    g_Hw.AgcpAhb = (PUCHAR)MmMapIoSpaceEx(pa, 0x2000, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_Hw.AgcpAhb == NULL)
        return FALSE;

    Wr32(g_Hw.AgcpAhb, AGCP_AHB_EB0_SET,
         AGCP_EB_VBCIFD | AGCP_EB_VBC | AGCP_EB_AUD | AGCP_EB_AUDIF_AUTO | AGCP_EB_VBC_24M);
    KeMemoryBarrier();
    SprdAudLogVal(L"AgcpAhbEb0", Rd32(g_Hw.AgcpAhb, 0x00));

    pa.QuadPart = (LONGLONG)VBC_PA;
    g_Hw.Vbc = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)DIG_CODEC_PA;
    g_Hw.DigCodec = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);

    g_Hw.AgcpReady = (g_Hw.Vbc != NULL && g_Hw.DigCodec != NULL);
    SprdAudLogVal(L"AgcpReady", g_Hw.AgcpReady ? 1U : 0U);
    return g_Hw.AgcpReady;
}

static void HwStartStreamInternal(ULONG SampleRate, ULONG Channels, ULONG BitsPerSample)
{
    AUD_SMSG rep;
    VBC_HW_PARAMS hwp;
    USHORT rd = 0;
    UNREFERENCED_PARAMETER(BitsPerSample);

    if (!g_Hw.Initialized || g_Hw.DisableHwStream)
        return;

    g_Hw.StreamStarts++;
    SprdAudLogVal(L"StreamStarts", g_Hw.StreamStarts);

    if (!WakeAgcpAndMap())
        return;

    /* 1. Power up SC2730 Global + A-die Digital AUDIF + Analog Speaker DAC/PA
     *    (verified against MotorolaMobilityLLC/kernel-sprd sc2730/sprd-codec.c). */
    AdiUpdate16(SC2730_ARM_MOD_EN, (1U << 4), (1U << 4));                             /* BIT_ANA_AUD_EN */
    AdiUpdate16(SC2730_ARM_CLK_EN, (1U << 7) | (1U << 1) | (1U << 0),
                                   (1U << 7) | (1U << 1) | (1U << 0));                /* SCLK | 6P5M | AUDIF */
    AdiUpdate16(SC2730_AUD_CTRL0,  (1U << 1), (1U << 1));                             /* 6P5M_TX_INV_EN */
    AdiUpdate16(SC2730_XTL_WAIT,   (1U << 8), (1U << 8));                             /* BIT_XTL_EN */

    /* A-die AUD_TOPA_RF: 6.5 MHz clock + Digital DAC L/R enable */
    AdiUpdate16(SC2730_AUD_CFGA_CLK_EN,  (1U << 1), (1U << 1));                       /* CLK_AUD_TOPA_6P5M_EN */
    AdiUpdate16(SC2730_AUD_CFGA_LP_CTRL, (1U << 4) | (1U << 2), (1U << 4) | (1U << 2)); /* DAC_EN_R | DAC_EN_L */

    /* Analog Power (VB_EN | BG_EN | BIAS_EN) and Clocks */
    AdiUpdate16(SC2730_ANA_PMU0, (1U << 13) | (1U << 9) | (1U << 4),
                                 (1U << 13) | (1U << 9) | (1U << 4));
    SleepMs(2);
    AdiUpdate16(SC2730_ANA_CLK0,
                (1U << 15) | (1U << 13) | (1U << 12) | (1U << 11) | (1U << 8) | (1U << 2),
                (1U << 15) | (1U << 13) | (1U << 12) | (1U << 11) | (1U << 8) | (1U << 2));

    /* DCL digital clocks & resets (DCL_EN | FGU | DRV_SOFT | PA) */
    AdiUpdate16(SC2730_ANA_DCL1, (1U << 9) | (1U << 2) | (1U << 1) | (1U << 0),
                                 (1U << 9) | (1U << 2) | (1U << 1) | (1U << 0));
    AdiUpdate16(SC2730_ANA_DCL0,
                (1U << 15) | (1U << 10) | (1U << 9) | (1U << 2) | (1U << 1) | (1U << 0),
                (1U << 15) | (1U << 10) | (1U << 9) | (1U << 2) | (1U << 1) | (1U << 0));

    /* Speaker DAC (DACS): CLEAR DA_CCELL_PD (BIT4), SET DAS_EN|DAS_OS_EN|DAS_OS(2) */
    AdiUpdate16(SC2730_ANA_CDC17, (0x1FU << 11), 0);
    AdiUpdate16(SC2730_ANA_CDC5,  (1U << 4) | (1U << 3), (1U << 4) | (1U << 3));      /* DAL_EN | DAR_EN */
    AdiUpdate16(SC2730_ANA_CDC6,  0x001FU, (1U << 3) | (1U << 2) | 2U);               /* DAS_EN | DAS_OS_EN | DAS_OS(2), DA_CCELL_PD=0 */
    AdiUpdate16(SC2730_ANA_CDC19, (3U << 6), (3U << 6));
    AdiUpdate16(SC2730_ANA_CDC17, (0x1FU << 11), (8U << 11));
    SleepMs(5);

    /* Route DACS -> SPKL Mixer (ANA_CDC9 BIT4 = SDAPA), set analog PA gain (ANA_CDC8 [3:0]) */
    AdiUpdate16(SC2730_ANA_CDC9,  (1U << 4), (1U << 4));                              /* SDAPA */
    AdiUpdate16(SC2730_ANA_CDC8,  0x000FU, 0x000DU);                                  /* PA_G = 13 (high clean output) */

    /* Enable SC2730 internal Speaker PA (ANA_CDC14 BIT6=PA_EN | BIT5=PA_D_EN, clear DPOP bypass) */
    AdiUpdate16(SC2730_ANA_CDC19, (3U << 6), 0);
    AdiUpdate16(SC2730_ANA_CDC14, (1U << 6) | (1U << 5) | (1U << 0),
                                  (1U << 6) | (1U << 5));
    SleepMs(20);

    if (AdiRead16(SC2730_ANA_PMU0, &rd))  SprdAudLogVal(L"Sc2730Pmu0", rd);
    if (AdiRead16(SC2730_ANA_CLK0, &rd))  SprdAudLogVal(L"Sc2730Clk0", rd);
    if (AdiRead16(SC2730_ANA_CDC6, &rd))  SprdAudLogVal(L"Sc2730Cdc6", rd);
    if (AdiRead16(SC2730_ANA_CDC9, &rd))  SprdAudLogVal(L"Sc2730Cdc9", rd);
    if (AdiRead16(SC2730_ANA_CDC14, &rd)) SprdAudLogVal(L"Sc2730Cdc14", rd);
    if (AdiRead16(SC2730_AUD_CFGA_LP_CTRL, &rd)) SprdAudLogVal(L"Sc2730LpCtrl", rd);
    SprdAudLogVal(L"Sc2730SpkOn", 1);

    /* 2. Open Digital Audio Codec (0x56750000) for 48 kHz stereo DAC */
    if (g_Hw.DigCodec != NULL) {
        ULONG top = Rd32(g_Hw.DigCodec, AUD_TOP_CTL);
        Wr32(g_Hw.DigCodec, AUD_TOP_CTL, top | (1UL << 0) | (1UL << 2)); /* DAC_EN_L | DAC_EN_R */
        ULONG dac = Rd32(g_Hw.DigCodec, AUD_DAC_CTL);
        dac &= ~(1UL << 15); /* clear DAC_MUTE_EN */
        dac = (dac & ~0x0FUL) | 1UL; /* DAC_FS_MODE_48k = 1 (0 is 96 kHz!) */
        Wr32(g_Hw.DigCodec, AUD_DAC_CTL, dac);
        Wr32(g_Hw.DigCodec, AUD_SDM_CTL0, 0);
        Wr32(g_Hw.DigCodec, AUD_DNS_AUTOGATE_EN, 0x3303UL);
        Wr32(g_Hw.DigCodec, AUD_DNS_SW, 0);
        SprdAudLogVal(L"DigCodecTop", Rd32(g_Hw.DigCodec, AUD_TOP_CTL));
        SprdAudLogVal(L"DigCodecDac", Rd32(g_Hw.DigCodec, AUD_DAC_CTL));
    }

    /* 3. Notify AGDSP VBC Normal Playback (VBC_DAI_ID_NORMAL_AP01 = 0, stream 0)
     *    and route DAC0/DAC1 output to VBCIF (1) instead of IIS (0)! */
    if (g_Hw.Shm != NULL) {
        ShmZero32(g_Hw.Shm, AUD_CMD_OFF, 0x400);
        Wr32(g_Hw.Shm, AUD_CMD_OFF + STARTUP_OFF_STREAM_ID, VBC_DAI_ID_NORMAL_AP01);
        Wr32(g_Hw.Shm, AUD_CMD_OFF + STARTUP_OFF_STREAM_DIR, 0);
        Wr32(g_Hw.Shm, AUD_CMD_OFF + STARTUP_OFF_DAC0_ID, 0);
        Wr32(g_Hw.Shm, AUD_CMD_OFF + STARTUP_OFF_DAC0_VAL, DAC_OUT_FROM_VBCIF);
        Wr32(g_Hw.Shm, AUD_CMD_OFF + STARTUP_OFF_DAC1_ID, 1);
        Wr32(g_Hw.Shm, AUD_CMD_OFF + STARTUP_OFF_DAC1_VAL, DAC_OUT_FROM_VBCIF);
        KeMemoryBarrier();

        RtlZeroMemory(&rep, sizeof(rep));
        if (AudSipcSendWait(SND_VBC_DSP_FUNC_STARTUP, AMSG_CH_VBC_CTL,
                            VBC_DAI_ID_NORMAL_AP01, 0, (ULONG)AUD_SHM_PA, 0x380, &rep)) {
            SprdAudLogVal(L"DspStartupOk", 1);
            SprdAudLogVal(L"DspStartupP1", rep.Param1);
        }

        RtlZeroMemory(&hwp, sizeof(hwp));
        hwp.Info.Id = VBC_DAI_ID_NORMAL_AP01;
        hwp.Info.Stream = 0;
        hwp.Channels = Channels ? Channels : 2;
        hwp.Rate = (SampleRate == 44100) ? 1U : 0U; /* SRC_MODE_48000 = 0 */
        hwp.Format = 2U; /* SNDRV_PCM_FORMAT_S16_LE */
        ShmWrite32(g_Hw.Shm, AUD_CMD_OFF, &hwp, sizeof(hwp));
        if (AudSipcSendWait(SND_VBC_DSP_FUNC_HWPARM, AMSG_CH_VBC_CTL,
                            VBC_DAI_ID_NORMAL_AP01, 0, (ULONG)AUD_SHM_PA, sizeof(hwp), &rep)) {
            SprdAudLogVal(L"DspHwParamOk", 1);
        }

        if (AudSipcSendWait(SND_VBC_DSP_FUNC_TRIGGER, AMSG_CH_VBC_CTL,
                            VBC_DAI_ID_NORMAL_AP01, 0, 1, 0, &rep)) {
            SprdAudLogVal(L"DspTriggerOk", 1);
        }
    }

    /* 4. Enable VBC AP Playback FIFO 0 (L) & FIFO 1 (R), 16-bit format */
    if (g_Hw.Vbc != NULL) {
        Wr32(g_Hw.Vbc, VBC_AUD_CLR, (1UL << 2)); /* clear AUDPLY FIFO */
        Wr32(g_Hw.Vbc, VBC_AUDPLY_FIFO_CTL, (128UL << 16) | (1UL << 9) | 64UL);
        Wr32(g_Hw.Vbc, VBC_AUD_EN, Rd32(g_Hw.Vbc, VBC_AUD_EN) | (1UL << 8) | (1UL << 9));
        KeMemoryBarrier();
        SprdAudLogVal(L"VbcFifoSts", Rd32(g_Hw.Vbc, VBC_AUDPLY_FIFO0_ST));
    }

    /* 5. Turn on X6525 external Class-K speaker amplifier (AP GPIO 113) */
    SetExtSpeakerPa(TRUE);

    {
        KIRQL irql;
        KeAcquireSpinLock(&g_Hw.FeedLock, &irql);
        g_Hw.HwStreamActive = TRUE;
        KeReleaseSpinLock(&g_Hw.FeedLock, irql);
    }
}

static void HwStopStreamInternal(void)
{
    KIRQL irql;
    AUD_SMSG rep;

    KeAcquireSpinLock(&g_Hw.FeedLock, &irql);
    g_Hw.HwStreamActive = FALSE;
    KeReleaseSpinLock(&g_Hw.FeedLock, irql);

    SetExtSpeakerPa(FALSE);

    if (g_Hw.Vbc != NULL) {
        Wr32(g_Hw.Vbc, VBC_AUD_EN, Rd32(g_Hw.Vbc, VBC_AUD_EN) & ~((1UL << 8) | (1UL << 9)));
    }
    if (g_Hw.Shm != NULL && g_Hw.AgcpReady) {
        (void)AudSipcSendWait(SND_VBC_DSP_FUNC_TRIGGER, AMSG_CH_VBC_CTL,
                              VBC_DAI_ID_NORMAL_AP01, 0, 0, 0, &rep);
    }
    SprdAudLogVal(L"FramesFed", g_Hw.FramesFed);
    SprdAudLogVal(L"FifoWrites", g_Hw.FifoWrites);
}

static VOID HwWorkerThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    for (;;) {
        KeWaitForSingleObject(&g_Hw.StateEvent, Executive, KernelMode, FALSE, NULL);
        if (g_Hw.WorkerStop)
            break;
        for (;;) {
            LONG want = InterlockedCompareExchange(&g_Hw.WantRun, 0, 0);
            if (g_Hw.WorkerStop)
                break;
            if (want == g_Hw.CurRun)
                break;
            if (want) {
                HwStartStreamInternal(g_Hw.WantRate, g_Hw.WantChannels, g_Hw.WantBits);
                g_Hw.CurRun = 1;
            } else {
                HwStopStreamInternal();
                g_Hw.CurRun = 0;
            }
        }
        if (g_Hw.WorkerStop)
            break;
    }
    if (g_Hw.CurRun) {
        HwStopStreamInternal();
        g_Hw.CurRun = 0;
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

void SprdAudHwRequestStream(BOOLEAN Run, ULONG SampleRate, ULONG Channels, ULONG BitsPerSample)
{
    if (!g_Hw.Initialized)
        return;
    if (Run) {
        g_Hw.WantRate = SampleRate ? SampleRate : 48000;
        g_Hw.WantChannels = Channels ? Channels : 2;
        g_Hw.WantBits = BitsPerSample ? BitsPerSample : 16;
    }
    InterlockedExchange(&g_Hw.WantRun, Run ? 1 : 0);
    KeSetEvent(&g_Hw.StateEvent, IO_NO_INCREMENT, FALSE);
}

NTSTATUS SprdAudHwInit(void)
{
    PHYSICAL_ADDRESS pa;
    USHORT idLo = 0, idHi = 0;
    HANDLE hThread = NULL;
    OBJECT_ATTRIBUTES oa;

    if (g_Hw.Initialized)
        return STATUS_SUCCESS;

    RtlZeroMemory(&g_Hw, sizeof(g_Hw));
    KeInitializeSpinLock(&g_Hw.FeedLock);
    KeInitializeEvent(&g_Hw.StateEvent, SynchronizationEvent, FALSE);
    g_Hw.VolumeDb[0] = 0;
    g_Hw.VolumeDb[1] = 0;
    g_Hw.GainQ8[0] = 256;
    g_Hw.GainQ8[1] = 256;
    g_Hw.Muted = FALSE;
    g_Hw.DisableHwStream = ReadSettingDword(L"DisableHwStream", 0) != 0;

    SprdAudLogVal(L"WaveRtVersion", 0x3010000);

    pa.QuadPart = (LONGLONG)AON_APB_PA;
    g_Hw.Aon = (PUCHAR)MmMapIoSpaceEx(pa, 0x2000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)PMU_APB_PA;
    g_Hw.Pmu = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)MBOX_INBOX_PA;
    g_Hw.MboxIn = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)AUD_SHM_PA;
    g_Hw.Shm = (PUCHAR)MmMapIoSpaceEx(pa, AUD_SHM_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)ADI_PA;
    g_Hw.Adi = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)ADI_SLAVE_PHYS;
    g_Hw.AdiSlave = (PUCHAR)MmMapIoSpaceEx(pa, 0x2000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)AP_GPIO_PA;
    g_Hw.Gpio = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);

    if (g_Hw.Aon != NULL) {
        Wr32(g_Hw.Aon, AON_APB_EB1_SET, AON_APB_GPIO_EB | AON_APB_MBOX_EB);
        Wr32(g_Hw.Aon, AON_APB_AUD_ACC_SET, AON_APB_AUD_ACC_VAL);
        KeMemoryBarrier();
        SprdAudLogVal(L"AonAudAcc", Rd32(g_Hw.Aon, AON_APB_AUD_ACC));
    }

    if (AdiRead16(SC2730_CHIP_ID_LO, &idLo) && AdiRead16(SC2730_CHIP_ID_HI, &idHi)) {
        SprdAudLogVal(L"Sc2730IdLo", idLo);
        SprdAudLogVal(L"Sc2730IdHi", idHi);
    }

    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, &oa, NULL, NULL, HwWorkerThread, NULL))) {
        if (!NT_SUCCESS(ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                                  (PVOID *)&g_Hw.WorkerThread, NULL))) {
            g_Hw.WorkerThread = NULL;
        }
        ZwClose(hThread);
    }

    g_Hw.Initialized = TRUE;
    SprdAudLogVal(L"HwInitOk", 1);
    return STATUS_SUCCESS;
}

void SprdAudHwFeedPcm(const SHORT *StereoPcm, ULONG Frames)
{
    KIRQL irql;
    ULONG i, gL, gR;

    if (StereoPcm == NULL || Frames == 0)
        return;

    KeAcquireSpinLock(&g_Hw.FeedLock, &irql);
    g_Hw.FramesFed += Frames;
    if (!g_Hw.HwStreamActive || g_Hw.Vbc == NULL) {
        KeReleaseSpinLock(&g_Hw.FeedLock, irql);
        return;
    }
    gL = g_Hw.Muted ? 0 : g_Hw.GainQ8[0];
    gR = g_Hw.Muted ? 0 : g_Hw.GainQ8[1];

    for (i = 0; i < Frames; i++) {
        if ((Rd32(g_Hw.Vbc, VBC_AUDPLY_FIFO0_ST) & VBC_FIFO_FULL_BIT) != 0)
            break;
        LONG l = ((LONG)StereoPcm[2 * i]     * (LONG)gL) >> 8;
        LONG r = ((LONG)StereoPcm[2 * i + 1] * (LONG)gR) >> 8;
        Wr32(g_Hw.Vbc, VBC_AUDPLY_FIFO_WR0, (ULONG)(USHORT)(SHORT)l);
        Wr32(g_Hw.Vbc, VBC_AUDPLY_FIFO_WR1, (ULONG)(USHORT)(SHORT)r);
        g_Hw.FifoWrites++;
    }
    KeReleaseSpinLock(&g_Hw.FeedLock, irql);
}

void SprdAudHwCleanup(void)
{
    if (!g_Hw.Initialized)
        return;
    if (g_Hw.WorkerThread != NULL) {
        PKTHREAD t = g_Hw.WorkerThread;
        g_Hw.WorkerStop = TRUE;
        KeSetEvent(&g_Hw.StateEvent, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(t, Executive, KernelMode, FALSE, NULL);
        g_Hw.WorkerThread = NULL;
        ObDereferenceObject(t);
    } else if (g_Hw.CurRun) {
        HwStopStreamInternal();
        g_Hw.CurRun = 0;
    }
    if (g_Hw.DigCodec) { MmUnmapIoSpace(g_Hw.DigCodec, 0x1000); g_Hw.DigCodec = NULL; }
    if (g_Hw.Vbc)      { MmUnmapIoSpace(g_Hw.Vbc,      0x1000); g_Hw.Vbc = NULL; }
    if (g_Hw.AgcpAhb)  { MmUnmapIoSpace(g_Hw.AgcpAhb,  0x2000); g_Hw.AgcpAhb = NULL; }
    if (g_Hw.Gpio)     { MmUnmapIoSpace(g_Hw.Gpio,     0x1000); g_Hw.Gpio = NULL; }
    if (g_Hw.AdiSlave) { MmUnmapIoSpace(g_Hw.AdiSlave, 0x2000); g_Hw.AdiSlave = NULL; }
    if (g_Hw.Adi)      { MmUnmapIoSpace(g_Hw.Adi,      0x1000); g_Hw.Adi = NULL; }
    if (g_Hw.Shm)      { MmUnmapIoSpace(g_Hw.Shm, AUD_SHM_MAP_SIZE); g_Hw.Shm = NULL; }
    if (g_Hw.MboxIn)   { MmUnmapIoSpace(g_Hw.MboxIn,   0x1000); g_Hw.MboxIn = NULL; }
    if (g_Hw.Pmu)      { MmUnmapIoSpace(g_Hw.Pmu,      0x1000); g_Hw.Pmu = NULL; }
    if (g_Hw.Aon)      { MmUnmapIoSpace(g_Hw.Aon,      0x2000); g_Hw.Aon = NULL; }
    g_Hw.AgcpReady = FALSE;
    g_Hw.Initialized = FALSE;
}
