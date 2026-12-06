#include <Base.h>
#include <Guid/SmBios.h>
#include <IndustryStandard/SmBios.h>
#include <Protocol/Smbios.h>
#include <Library/SOCSmbiosInfoLib.h>

SMBIOS_TABLE_TYPE4 mProcessorInfoType4_a75 = {
    {EFI_SMBIOS_TYPE_PROCESSOR_INFORMATION, sizeof(SMBIOS_TABLE_TYPE4), 0},
    1,
    CentralProcessor,
    ProcessorFamilyIndicatorFamily2,
    2,
    { {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00} },
    3,
    { 0, 0, 0, 0, 0, 1 },
    0,
    1600,
    1600,
    0x41,
    ProcessorUpgradeOther,
    0,
    0,
    0xFFFF,
    0,
    0,
    0,
    2,
    2,
    0,
    0xEC,
    0xC4,
    0, 0, 0
};

SMBIOS_TABLE_TYPE4 mProcessorInfoType4_a55 = {
    {EFI_SMBIOS_TYPE_PROCESSOR_INFORMATION, sizeof(SMBIOS_TABLE_TYPE4), 0},
    1,
    CentralProcessor,
    ProcessorFamilyIndicatorFamily2,
    2,
    { {0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x00, 0x00} },
    3,
    { 0, 0, 0, 0, 0, 1 },
    0,
    1600,
    1600,
    0x41,
    ProcessorUpgradeOther,
    0, 0, 0xFFFF, 0, 0, 0,
    6,
    6,
    0,
    0xEC,
    0xD0,
    0, 0, 0
};

CHAR8 mCpuName[128] = "UNISOC Tiger T606";
CHAR8 *mProcessorInfoType4Strings[] = {
    "BGA",
    "UNISOC",
    "UNISOC Tiger T606",
    NULL
};

SMBIOS_TABLE_TYPE7 mCacheInfoType7_a75_L1I = {
    {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    1, 0x281, 0x0040, 0x0040,
    { 0, 1, 0, 0, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0, 0, 0, 0 },
    0, CacheErrorParity, CacheTypeInstruction, CacheAssociativity4Way
};

SMBIOS_TABLE_TYPE7 mCacheInfoType7_a55_L1I = {
    {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    1, 0x281, 0x0020, 0x0020,
    { 0, 1, 0, 0, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0, 0, 0, 0 },
    0, CacheErrorParity, CacheTypeInstruction, CacheAssociativity4Way
};

SMBIOS_TABLE_TYPE7 mCacheInfoType7_a75_L1D = {
    {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    2, 0x181, 0x0040, 0x0040,
    { 0, 1, 0, 0, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0, 0, 0, 0 },
    0, CacheErrorSingleBit, CacheTypeData, CacheAssociativity4Way
};

SMBIOS_TABLE_TYPE7 mCacheInfoType7_a55_L1D = {
    {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    2, 0x181, 0x0020, 0x0020,
    { 0, 1, 0, 0, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0, 0, 0, 0 },
    0, CacheErrorSingleBit, CacheTypeData, CacheAssociativity4Way
};

SMBIOS_TABLE_TYPE7 mCacheInfoType7_a75_L2 = {
    {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    3, 0x182, 0x0100, 0x0100,
    { 0, 0, 1, 0, 0, 0, 0, 0 }, { 0, 0, 1, 0, 0, 0, 0, 0 },
    0, CacheErrorSingleBit, CacheTypeUnified, CacheAssociativity8Way
};

SMBIOS_TABLE_TYPE7 mCacheInfoType7_a55_L2 = {
    {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    3, 0x182, 0x0080, 0x0080,
    { 0, 0, 1, 0, 0, 0, 0, 0 }, { 0, 0, 1, 0, 0, 0, 0, 0 },
    0, CacheErrorSingleBit, CacheTypeUnified, CacheAssociativity8Way
};

CHAR8 *mCacheInfoType7Strings[] = {
    "L1 Instruction",
    "L1 Data",
    "L2",
    NULL
};

SMBIOS_TABLE_TYPE17 mMemDevInfoType17 = {
    {EFI_SMBIOS_TYPE_MEMORY_DEVICE, sizeof(SMBIOS_TABLE_TYPE17), 0},
    0,
    0xFFFE,
    64, 64,
    0x1000,
    MemoryFormFactorRowOfChips,
    0,
    1,
    2,
    MemoryTypeLpddr4,
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0 },
    1600,
    2,
    0, 0, 0,
    0,
    0,
    0,
    0, 0, 0,
    MemoryTechnologyDram,
    {{ 0, 0, 0, 1, 0, 0, 0 }},
    0, 0, 0, 0, 0,
    0,
    0xFFFFFFFFFFFFFFFFULL,
    0, 0, 0, 0
};

CHAR8 *mMemDevInfoType17Strings[] = {
    "Builtin",
    "BANK 0",
    NULL
};

VOID
RegisterSOCSmbiosInfo (
    SMBIOS_LOG_SMBIOS_DATA LogSmbiosData,
    EFI_SMBIOS_HANDLE      Type16
    )
{
    EFI_SMBIOS_HANDLE SmbiosHandle;

    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_a75_L1I, mCacheInfoType7Strings, NULL);
    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_a75_L1D, mCacheInfoType7Strings, &SmbiosHandle);
    mProcessorInfoType4_a75.L1CacheHandle = (UINT16)SmbiosHandle;

    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_a75_L2, mCacheInfoType7Strings, &SmbiosHandle);
    mProcessorInfoType4_a75.L2CacheHandle = (UINT16)SmbiosHandle;

    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_a55_L1I, mCacheInfoType7Strings, NULL);
    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_a55_L1D, mCacheInfoType7Strings, &SmbiosHandle);
    mProcessorInfoType4_a55.L1CacheHandle = (UINT16)SmbiosHandle;

    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_a55_L2, mCacheInfoType7Strings, &SmbiosHandle);
    mProcessorInfoType4_a55.L2CacheHandle = (UINT16)SmbiosHandle;

    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mProcessorInfoType4_a75, mProcessorInfoType4Strings, NULL);
    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mProcessorInfoType4_a55, mProcessorInfoType4Strings, NULL);

    mMemDevInfoType17.MemoryArrayHandle = Type16;
    LogSmbiosData ((EFI_SMBIOS_TABLE_HEADER *)&mMemDevInfoType17, mMemDevInfoType17Strings, NULL);
}
