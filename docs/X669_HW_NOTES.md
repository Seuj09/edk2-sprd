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

### UFS bring-up sequence (decoded from ufs-sprd_qogirl6.ko, implemented in SprdUfsDxe)

Syscon fields (`{bank, reg, mask}`): aon_apb_ufs_en {aon_apb 0x4, 0x1800}, ap_ahb_ufs_clk {ap_ahb 0x3124, 0x40},
ap_apb_ufs_rst {ap_apb 0x4, 0x1000000}, ap_apb_ufs_en {ap_apb 0xC, 0x1}, ufs_refclk_on {ap_ahb 0x311C, 0x1},
ahb_ufs_lp {ap_ahb 0x3104, 0x37000000}, ahb_ufs_force_isol {ap_ahb 0x3104, 0x8000000},
ahb_ufs_cb {ap_ahb 0x311C, 0x6}, ahb_ufs_ies_en {ap_ahb 0x3108, 0x1}, ahb_ufs_cg_pclkreq {ap_ahb 0x3124, 0x1},
ap_apb_ufs_glb_rst {ap_apb 0x0, 0x10}. Banks: ap_apb 0x20000000, ap_ahb 0x20400000, aon_apb 0x64000000.

Clock gates (ums9230-clk.ko): `ufs_en` = ap_apb 0xC bit 0, `ufs_reg_eb` = ap_apb 0xC bit 1. The pclk/hclk muxes
(AP_CLK 0xA0 / 0x8C, bits 2:0) are left as the bootloader set them; their values are printed at driver start.

Order of operations (ufs_sprd_reset): glb reset pulse (10 us), enable gates/lp/cb, PHY analog writes
(0x68, 0xC01C/0xC81C, 0xC050, 0xC0C4.., 0xC120/0xC920, 0xC0F0/0xC8F0), release isolation, soft reset pulse (10 us),
ies_en + cg_pclkreq, then 0x40/0xF0/0xC038 tweaks. If aon_apb+0xF8 (version id) == 1, two more PHY writes
(0xC048, 0xC04C). Controller hooks: PRE HCE = that reset; POST HCE = write 0x100 to HCI 0xFC; PRE link startup =
DME_SET(0xD0A0, 0x13) and DME_SET(PA_LOCAL_TX_LCC_ENABLE 0x155E, 0). HCI version is forced to 0x210.
Not ported: HS-gear change, hibern8, device quirks. The vendor code also writes 0 to HCI offset 0 under a lock in
PRE HCE; its purpose is unclear (offset 0 is the read-only CAP register) and it is omitted.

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

- SprdUfsDxe is written but untested on hardware and not yet built (no toolchain in the authoring session; it
  passes a clang -Wall -Wextra syntax check against the pinned EDK2 headers). First test: boot it and check that
  startup.nsh `map -r` shows block devices.
- Touch DXE (new; touch IC unconfirmed)
- Per-device memory map and ACPI DSDT (currently X6525-specific in `Silicon/Spreadtrum/ums9230`)
- Confirm the touch IC of the target unit (panel is NT36528)

## First hardware boot (DEBUG image) - results
- Display, Boot Menu, volume keys and the UEFI Shell all work.
- `map -r` showed UFS block devices (BLK0..BLK5) with GPT partitions, so the UFS host + UfsPassThru + ScsiDisk stack initialised.
- `dblk blk0 1 1` printed zeros: most likely BLK0 is a LUN without a partition table, not a read failure. `X669LogSave` now checks every BLK.

## Retrieving the UEFI log from Android
`startup.nsh` runs `X669LogSave.efi` on every UEFI boot. It prints a report (UFS regs, PMIC reboot reason, every block device) and appends it to a 7-entry ring in the `misc` partition at 512 KiB (`misc` is 1 MiB; Android only uses its first ~32 KiB). Re-flashing `boot` does not touch it. With root in Android:

    su -c "dd if=/dev/block/by-name/misc bs=1k skip=512 count=128 2>/dev/null" | strings > /sdcard/uefi_log.txt

Upload `/sdcard/uefi_log.txt`. Each entry starts with `X669LOG1`; newest = highest counter.

## X669AndroidBoot (chain loader)
`startup.nsh` runs `X669AndroidBoot.efi` after the log app. It reads slot A `boot`, `vendor_boot`, `dtbo`, `init_boot` (read-only), builds the DTB and cmdline, and jumps to the kernel. 5 s countdown, any key cancels.
Log (16 KiB) is saved to `misc` at 768 KiB:
`su -c "dd if=/dev/block/by-name/misc bs=1k skip=768 count=16 2>/dev/null" | strings > /sdcard/androidboot_log.txt`
