# Infinix HOT 30i (X669) hardware notes

Source: DTB in `vendor_boot.img` and `dtbo.img` of firmware X669 V562 (decompiled), plus an on-device check
(`/dev/block/by-name/boot_a -> /dev/block/sda40`, i.e. UFS).

SoC: Unisoc T606 / UMS9230 (`sprd,ums9230`), same as the Infinix Smart 8 (X6525) this tree was started from.
Stock boot.img: Android 12, Boot Header v4, patch level 2025-02. Storage: **UFS** (the X6525 is eMMC).

## Storage (UFS)

DT node `ufs@20200000`, compatible `sprd,ufshc`, status okay, IRQ SPI 0x93 (147).

| reg-name        | base         | size    |
|-----------------|--------------|---------|
| ufshci_reg      | 0x20200000   | 0x10000 |
| ap_ahb_reg      | 0x20400000   | 0x10000 |
| aon_apb_reg     | 0x64000000   | 0x100   |
| ufs_analog_reg  | 0x64560000   | 0x10000 |

Clock/reset/power syscon controls (phandle, offset, mask) are listed in the DT node:
`aon_apb_ufs_en`, `ap_ahb_ufs_clk`, `ap_apb_ufs_rst`, `ap_apb_ufs_en`, `ufs_refclk_on`, `ahb_ufs_lp`,
`ahb_ufs_force_isol`, `ahb_ufs_lp_1`, `ahb_ufs_cb`, `ahb_ufs_ies_en`, `ahb_ufs_cg_pclkreq`, `ap_apb_ufs_glb_rst`.
Kernel driver to port from: `ufs-sprd_qogirl6.ko` (in the stock vendor_boot ramdisk, `lib/modules/`; it is not in
the GKI kernel source tree). Variant ops to reproduce: `ufs_sprd_hw_init`, `ufs_sprd_hce_enable_notify`,
`ufs_sprd_link_startup_notify`, `ufs_sprd_pwr_change_notify`, `ufs_sprd_device_reset`, pwm-to-hs gear switch.

Confirmed on the target unit's kernel command line: `boot_device_type=ufs`,
`androidboot.boot_devices=soc/soc:ap-apb/20200000.ufs`, `FlashID=Ymtc+YMUS8B2TE2A2C1`, 4096M RAM, boot slot `_a`.

## Display

MIPI DSI, 4 lanes, 720 x 1612, 68 x 152 mm. Two panel variants in the stock DT:
`lcd_ft8057_mipi_hd` (FT8057) and `lcd_nt36xxx_mipi_hd` (NT36528). The stock bootloader picks one.
Logo/framebuffer reservation `logobuffer@9e000000`, size 0xab0000 (same as X6525).

Target unit (from its kernel command line): `lcd_id=ID36528 lcd_name=lcd36528@36528`, `lcd_base=9e000000`,
`lcd_size=1612x720`, `pixel_clock=153600000`, `logo_bpix=24`. So the target panel is the **NT36528** variant.
`SprdDisplayDxe` relies on the stock bootloader having initialised the panel, so no panel init sequence is needed
as long as that holds.

## Touch

`adaptive-touchscreen@0` on `spi@20150000` (AP_SPI3), controller string `focaltech,FT8722`,
reset GPIO 0x91 (145), IRQ GPIO 0x10 on the EIC controller. Pins and bus match the X6525 wiring, but the IC
differs from the X6525's TD4160, so `SprdTd4160TouchDxe` does not apply.
Target unit command line reports `tp_vendor_id=0x2010`; the actual touch IC for the NT36528 panel still needs
to be confirmed (the DT controller string alone may not match this unit).

## Reserved memory (differences from X6525 in bold)

| region         | base         | size       |
|----------------|--------------|------------|
| ddrbist-mem    | 0x80000000   | 0x1000     |
| sysdumpinfo    | 0x80001000   | 0x1000     |
| sp-ddr-mem     | 0x88000000   | 0x300000   |
| audiodsp-mem   | 0x89000000   | 0x600000   |
| cp-modem       | 0x89600000   | 0x4900000  |
| sipc-mem       | 0x8e000000   | 0x900000   |
| **iq-mem**     | 0x90000000   | 0x4000000  |
| audio-mem      | 0x94100000   | 0x300000   |
| uboot_log-mem  | 0x9de80000   | 0x80000    |
| **cma_share_1**| 0x9f000000   | 0x1000000  |
| sml-mem        | 0xb0000000   | 0x40000    |
| **tos-mem**    | 0xb0040000   | 0x5fc0000  |
| sh-mem         | 0xb6000000   | 0x100000   |
| cma_share      | 0xf0000000   | 0x3000000  |
| rebootescrow   | 0xfff70000   | 0x10000    |
| ramoops        | 0xfff80000   | 0x40000    |

## Open items

- UFS host controller DXE (new)
- FT8722 touch DXE (new)
- Per-device memory map and ACPI DSDT (currently X6525-specific in `Silicon/Spreadtrum/ums9230`)
- Confirm the touch IC of the target unit (panel is NT36528)
