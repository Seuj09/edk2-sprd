/** @file
  SprdUfsDxe.h

  Register map and constants for the Unisoc UMS9230 (T606 / QogirL6) UFS host
  controller.

  Everything here comes from the stock Infinix X669 V562 firmware:
    - addresses, syscon fields and clock gates: device tree (ufs@20200000) and
      ums9230-clk.ko
    - init/reset sequence: ufs-sprd_qogirl6.ko (ufs_sprd_reset_pre,
      ufs_sprd_reset, ufs_sprd_hce_enable_notify,
      ufs_sprd_link_startup_notify)

  SPDX-License-Identifier: GPL-2.0-only
**/

#ifndef SPRD_UFS_DXE_H_
#define SPRD_UFS_DXE_H_

//
// Register blocks ("reg-names" of the ufs@20200000 DT node).
//
#define UFS_HCI_BASE       0x20200000UL   // ufshci_reg
#define UFS_HCI_SIZE       0x00010000UL
#define UFS_ANALOG_BASE    0x64560000UL   // ufs_analog_reg (PHY)

//
// Syscon banks referenced by the UFS node.
//
#define AP_APB_BASE        0x20000000UL   // syscon@20000000
#define AP_CLK_BASE        0x20010000UL   // clock-controller@20010000
#define AP_AHB_BASE        0x20400000UL   // syscon@20400000
#define AON_APB_BASE       0x64000000UL   // syscon@64000000

//
// SoC version register (sprd_get_soc_id (4, ...) == "version_id").
//
#define AON_APB_VERSION_ID_OFFSET  0xF8

//
// AP_APB clock gates (ums9230-clk.ko: ufs_eb / ufs_reg_eb).
// Both live in AP_APB + 0xC.
//
#define AP_APB_UFS_GATE_OFFSET     0x0C
#define AP_APB_UFS_EB_MASK         0x1    // "ufs_en"
#define AP_APB_UFS_REG_EB_MASK     0x2    // "ufs_reg_eb"

//
// AP clock-controller muxes (ufs_pck_clk / ufs_hck_clk), bits [2:0].
// Not programmed here: the stock bootloader leaves them configured.
//
#define AP_CLK_UFS_PCLK_SEL_OFFSET 0xA0
#define AP_CLK_UFS_HCLK_SEL_OFFSET 0x8C

//
// Standard UFSHCI registers / vendor registers used by the Sprd driver.
//
#define UFS_REG_HCE_OFFSET         0x34
#define UFS_REG_VENDOR_FC_OFFSET   0xFC   // written with 0x100 after HCE
#define UFS_REG_VENDOR_FC_VALUE    0x100

//
// The Sprd driver sets BROKEN_UFS_HCI_VERSION and reports a fixed version.
//
#define SPRD_UFS_HCI_VERSION       0x210

//
// UIC DME opcodes / attributes.
//
#define UFS_UIC_DME_GET            0x01
#define UFS_UIC_DME_SET            0x02
#define UFS_ATTR_SET_NOR           0
#define SPRD_UFS_VS_ATTR_D0A0      0xD0A0  // vendor attribute set in pre link startup
#define SPRD_UFS_VS_ATTR_D0A0_VAL  0x13
#define PA_LOCAL_TX_LCC_ENABLE     0x155E

//
// One "syscon field" of the DT node: { regmap (bank), reg, mask }.
//
typedef struct {
  UINTN     Base;
  UINT32    Reg;
  UINT32    Mask;
} SPRD_UFS_SYSCON;

//
// Fields as found in the DT (aon_apb_ufs_en = <&bank reg mask>, ...).
//
#define SYSCON_AON_APB_UFS_EN      { AON_APB_BASE, 0x0004, 0x00001800 }
#define SYSCON_AP_AHB_UFS_CLK      { AP_AHB_BASE,  0x3124, 0x00000040 }
#define SYSCON_AP_APB_UFS_RST      { AP_APB_BASE,  0x0004, 0x01000000 }
#define SYSCON_AP_APB_UFS_EN       { AP_APB_BASE,  0x000C, 0x00000001 }
#define SYSCON_UFS_REFCLK_ON       { AP_AHB_BASE,  0x311C, 0x00000001 }
#define SYSCON_AHB_UFS_LP          { AP_AHB_BASE,  0x3104, 0x37000000 }
#define SYSCON_AHB_UFS_FORCE_ISOL  { AP_AHB_BASE,  0x3104, 0x08000000 }
#define SYSCON_AHB_UFS_CB          { AP_AHB_BASE,  0x311C, 0x00000006 }
#define SYSCON_AHB_UFS_IES_EN      { AP_AHB_BASE,  0x3108, 0x00000001 }
#define SYSCON_AHB_UFS_CG_PCLKREQ  { AP_AHB_BASE,  0x3124, 0x00000001 }
#define SYSCON_AP_APB_UFS_GLB_RST  { AP_APB_BASE,  0x0000, 0x00000010 }

#endif // SPRD_UFS_DXE_H_
