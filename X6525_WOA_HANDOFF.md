# Infinix Smart 8 (`X6525` / Unisoc Tiger T606 `UMS9230`) — Complete Session Memory & Resume Handoff

> **For the next AI session:** Read this file in full at the start of the conversation. It contains the complete hardware map, verified architecture decisions, debugging history, exact partition layout, CI run IDs, and next-step plan so you can continue seamlessly as if this were the same session.

---

## 1. User Preferences, Environment & Hard Constraints

- **User's Goal:** Port EDK2 (UEFI) and **full Windows 11 23H2 ARM64** dual-booting alongside Android (`slot_b`) on an **Infinix Smart 8 (`X6525`)**, doing everything **phone-only + GitHub Actions** (`Seuj09/edk2-sprd`), keeping `slot_b` Android intact.
- **CI-First Builds:** Always build EDK2, WDK ARM64 drivers, WinPE, and Windows 11 ARM64 images on **GitHub Actions** (`Seuj09/edk2-sprd`), never locally on the phone.
- **Stage Downloads to `/storage/emulated/0/`:** When running inside a phone Linux container, always copy built `.img`/`.tar`/`.bin` files directly into `/storage/emulated/0/` so the user can reference `/sdcard/...` in Termux root (`su`).
- **Termux Root Quirks:**
  - Termux `su` runs in a child mount namespace — to unmount Android system mounts like `/blackbox`, use `nsenter -t 1 -m -- umount /blackbox`.
  - Formatting `blackbox` (500 MiB) as FAT32 requires `-c 8` (`newfs_msdos -F 32 -c 8 -L WINESP /dev/block/by-name/blackbox` → 127,746 clusters; default fails with too few clusters).
  - The phone's Linux kernel (`5.4.302-Helix-Tweaked+`) has `fuse`, `fuseblk`, `vfat`, and `exfat` built in, so Termux `ntfs-3g` (`pkg install root-repo && pkg install ntfs-3g`) natively creates (`mkfs.ntfs -Q`) and mounts (`ntfs-3g`) NTFS partitions!
- **Active Slots:**
  - **`boot_a`** (`p36`): Flashed with verified EDK2 UEFI (`Seuj09/edk2-sprd`, commit `2aee5ad`, CI run `47671602966`).
  - **`boot_b`** (`p37`): Android (LunarisOS 3.13 / Android 16 QPR2) — keep intact!
- **User's Chosen Dual-Boot Split:** **65.00 GiB Android (`p73` `userdata`) + 45.08 GiB Windows 11 23H2 ARM64 (`p74` `windows`, NTFS)** + **500 MiB `WINESP` (`p48` `blackbox`, FAT32)**.

---

## 2. Complete Target Hardware Map (`X6525` / `UMS9230` / `qogirl6`)

- **Device:** Infinix Smart 8 (`X6525`, `androidboot.hardware=X6525`, `androidboot.dtbo_idx=18`, bootloader unlocked)
- **SoC:** Unisoc Tiger T606 (`UMS9230` / `qogirl6`), ARMv8.2-A (`aarch64`, LSE/FP16/DotProd)
- **CPU Topology:** 8 cores, single DynamIQ cluster, PSCI 0.2 (`smc`):
  - `cpu@0`..`cpu@500` (MPIDR `0x000`..`0x500`): 6× Cortex-A55
  - `cpu@600`..`cpu@700` (MPIDR `0x600`, `0x700`): 2× Cortex-A75
  - **CRITICAL:** Windows BCD **MUST** include `numproc 1` (Unisoc power management limitation).
- **RAM:** 4 GB LPDDR4X (`memory@80000000`, size `0xfffff000`, range `0x80000000`–`0x17ffff000`)
- **PMIC:** SC2730 (`androidboot.pmic.chipid=2730`, SPI4 `@ 0x64200000`, watchdog disarmed in UEFI)
- **Storage (eMMC):** 128 GB eMMC (`mmcblk0` = `122,254,848 KiB` = `244,509,696` sectors = `116.5 GiB` usable)
  - Controller: `201d0000.sdio` (`sprd,sdhci-r11`, 8-bit, SPI 42 → GIC GSIV `74` / `0x4A`), microSD at `201a0000.sdio` (SPI 51).
  - Clocks: `AP_APB_SET` (`0x20001000`) `BIT25` (`emmc_eb`), `AON_APB_SET` (`0x6400113C`) `BIT8 | BIT9` (`emmc 2x/1x`).
  - **Hardware Quirk:** `SDHCI_SOFTWARE_RESET` (`0x2F`) `BIT3` (`SDHCI_HW_RESET_CARD`) MUST be preserved when writing software reset, or the eMMC chip is held in hardware reset!
- **Display:**
  - Panel: `lcd_td4160_hx_mipi_hdp_x6525` (`TD4160` HX MIPI DSI, 4-lane, `rgb888`), `720 × 1612` portrait (`logo_bpix=24`).
  - DPU: `0x31000000` / `0x31001000` (SPI 59); DSI: `0x31100000`.
  - UEFI Framebuffer (`logobuffer@9e000000`): Base `0x9e000000`, Size `0x00ab0000`.
- **Touchscreen:**
  - IC: OmniVision **`TD4160`** (TCM protocol, flashless TDDI — requires Host Download firmware `HdlFirmware01.c`).
  - Bus: **AP_SPI3** (`0x20150000`), SPI Mode 3 (`CPOL=1, CPHA=1`), 8-bit, 4-wire, CS0.
  - Clocks: `AP_APB_SET` (`0x20001000`) `BIT8` (`spi3_eb`) **AND** `BIT21` (`spi3_lfin_eb`); `AP_CLK_SPI3` (`0x20010058`) = `0` (`ext-26m` 26 MHz, `CLKD=1` → 6.5 MHz).
  - Reset: AP GPIO `145` (`0x91`, `0x641B0000`, active-low).
  - IRQ/ATTN: `EIC_ASYNC 16` → Bank 2 (`0x641200A0`), `DATA` offset `+0x1C`, `BIT0`, active-low.
- **USB:** Mentor Graphics MUSB HDRC (`sprd,qogirl6-musb`) @ `0x64900000` (size `0x2000`, SPI 101).
- **GPU:** Mali-G57 (`0x23100000`, SPI 92).
- **GICv3:** GICD `0x10000000` (`0x20000`), GICR `0x10040000` (`0x100000`, 8 × `0x20000`).
- **Timer:** `arm,armv8-timer`, 26 MHz, PPIs: Secure Phys 29, Non-Secure Phys 30, Virtual 27, Hypervisor 26.
- **UARTs:** `serial0` `0x200a0000`, `serial1` (`ttyS1` 115200n8) `0x200b0000`, `serial2` `0x200c0000`.
- **Key Reserved Memory Regions (never overwrite in EDK2):**
  - `0x80000000` (`0x2000`): ddrbist + sysdumpinfo
  - `0x87000000` (`0x800000`): wcn-mem
  - `0x88000000` (`0x300000`): sp-ddr-mem
  - `0x89000000` (`0x4f00000`): audiodsp + cp-modem
  - `0x8e000000` (`0x900000`): sipc-mem
  - `0x94100000` (`0x300000`): audio-mem
  - `0x9de80000` (`0x80000`): uboot_log
  - `0x9e000000` (`0xab0000`): **logobuffer (UEFI framebuffer)**
  - `0x9f727000` (`0x8000`, no-map): tkv-mem
  - `0xb0000000` (`0x40000`): **sml-mem (ARM Trusted Firmware / EL3)**
  - `0xb0060000` (`0x5fa0000`): **tos-mem (Trusty TEE)**
  - `0xb6000000` (`0x100000`): sh-mem
  - `0xf0000000` (`0x3000000`): cma_share
  - `0xffa70000` (`0x500000`): faceid-mem
  - `0xfff70000` (`0x10000`, no-map): rebootescrow
  - `0xfff80000` (`0x40000`): ramoops
- **Boot Image Format:** Android Boot Header v4 (`pagesize=4096`, `kernel_offset=0x8000`, `ramdisk_offset=0x05400000`, `tags_offset=0x100`, `dtb_offset=0x01f00000`; kernel loads at `0x80080000`).

---

## 3. Completed & Hardware-Verified Milestones

Every single prerequisite for booting full Windows 11 ARM64 has been verified on the user's real X6525 hardware:

1. **EDK2 UEFI on `boot_a` (CI run `47671602966`, commit `2aee5ad`):**
   - Display (`720×1612`), hardware buttons, PMIC watchdog disarm, `SprdTd4160TouchDxe` (UEFI touch), `SprdEmmcDxe` (128 GB eMMC + GPT + FAT32 `WINESP`), and ACPI DSDT (`ACPI\OVT4160` in `touch.asl` with unique `_CRS 0x20150000/0x1000` + `ACPI\SPRD7140` in `emmc.asl` with GSIV `0x4A`) — **ALL VERIFIED ON HARDWARE**.
2. **Custom Windows 11 ARM64 Touchscreen Driver (`WindowsDrivers/td4160hid/`):**
   - Pure WDM HID minidriver (`HidRegisterMinidriver`, zero KMDF dependency, 10 ms `PASSIVE_LEVEL` worker thread, cancel-safe `IO_CSQ` read queue, reuses UEFI-loaded TD4160 firmware with embedded `hdl_fw.c` fallback). **VERIFIED WORKING ON HARDWARE (first flash!)**.
3. **Custom Windows 11 ARM64 eMMC Driver (`WindowsDrivers/sprdsdhc/`, commit `a2a413a`):**
   - Virtual Storport miniport registering **`AdapterInterfaceType = (INTERFACE_TYPE)0x11` (`ACPIBus`)**, `StartType = 0` (`SERVICE_BOOT_START`), `PnpInterface\17 = 1`, explicit AP/AON clock enable, `MmMapIoSpaceEx(0x201D0000)`, `< 4 GiB` non-cached contiguous ADMA2 + automatic PIO fallback.
   - **VERIFIED ON HARDWARE:** Boot-start loads with ZERO BSODs, **`Disk 0` Online (`116 GB`, `GPT *`)**, all 72 volumes enumerated, `WINESP` mounted!
4. **Unisoc Factory GPT Signature Collision Fixed (Verified on Hardware):**
   - Unisoc's factory GPT puts the first 16 ASCII bytes of each partition name into `UniquePartitionGUID`, causing `p57` (`vbmeta_system_ext_a`) and `p58` (`vbmeta_system_ext_b`) to both have `"vbmeta_system_ex"` → Windows `partmgr.sys` forced `Disk 0` to `Offline (Signature Collision)`.
   - Patched `p58`'s 16th GUID byte (`'x'` → `'b'`, `"vbmeta_system_eb"`) in both primary & backup GPT with recalculated CRC32s. **Verified:** `Disk 0` booted **Online**, all 72 volumes + `WINESP` mounted, and Android `slot_b` still boots normally!
5. **Pre-Injected Windows 11 23H2 ARM64 Image Built & Published (CI run `47751333517`, commit `59aded2`):**
   - GitHub Release **`win11-arm64-x6525`** on `Seuj09/edk2-sprd` (built from genuine Microsoft `22631.7714` ARM64 via UUP Dump, `AddUpdates=0`, `SkipWinRE=1`, `SkipApps=1`, `3.10 GB` total):
     - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install.swm` (1399 MB)
     - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install2.swm` (1392 MB)
     - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install3.swm` (314 MB)
     - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install_win11.cmd` (hands-free auto-installer)
   - Pre-injected with: `sprdsdhc.sys` (`StartType = 0`), `td4160hid.sys`, `SanPolicy = 1`, `CrashControl\AutoReboot = 0`, `DisplayParameters = 1`, `PreventDeviceEncryption = 1`, `BypassNRO = 1`, `EnableDesktopModeAutoInvoke = 1`, `TipbandDesiredVisibility = 1`, and `Windows\Panther\unattend.xml` (`arm64`: skips OOBE/MSA/Wi-Fi, creates local Administrator **`X6525`** with blank password + AutoLogon).
6. **Hands-Free WinPE Auto-Installer Built (CI run `47749381852`, commit `7457328`):**
   - `startnet.cmd` automatically detects `install_win11.cmd` on any mounted volume and runs it hands-free (zero USB keyboard needed!).
   - Extracted to `/storage/emulated/0/x6525-winpe-arm64.tar` (308M).
7. **Verified 65 GiB / 45.08 GiB Dual-Boot GPT Generated (`/storage/emulated/0/gpt_{pri,bak}_dualboot.bin`):**
   - `p1..p72`: identical to fixed GPT (including `p48` `WINESP` and fixed `p58`).
   - `p73` `userdata`: LBA `13641728..149956607` (**65.00 GiB**, 1 MiB aligned).
   - `p74` `windows`: LBA `149956608..244505599` (**45.08 GiB**, 1 MiB aligned, TypeGUID `EBD0A0A2-B9E5-4433-87C0-68B6B72699C7`, UniqueGUID `"windows_x6525\0\0\0"`).
   - CRC32s: `EntriesCRC=0x8E6FF72D`, `PriCRC=0xE489BC97`, `BakCRC=0x83BCEA64`, `Active=74`, `Dups=0`, `Overlaps=0`.

---

## 4. Hard-Won Debugging Lessons (DO NOT REPEAT THESE MISTAKES!)

1. **`ACPI\SPRD7140` PDO BusType is `0x11` (`ACPIBus`), NOT `Internal (0)` or `PNPBus (15)`:**
   - Registering `Internal (0)` or `PNPBus (15)` in `StorPortInitialize` causes `storport!RaidAddDevice` to fail with `CM_PROB_FAILED_ADD (31)` / `STATUS_NO_SUCH_DEVICE (0xC000000E)`. Always use `(INTERFACE_TYPE)0x11` (`ACPIBus`) + `PnpInterface\17 = 1`.
2. **No KMDF on WinPE `22621`:** WDK `10.0.26100` builds against KMDF `1.33` while WinPE `22621` ships KMDF `1.31` (version mismatch). Always write pure WDM (`HidRegisterMinidriver`) or Storport miniports for cross-build compatibility.
3. **Never install unsigned `.inf` drivers online via `pnputil` or `dism /Image:X:\`:** Always sign `.sys`/`.cat` (`Inf2Cat /os:10_VB_ARM64` + `signtool` SHA256 test cert) and inject **offline** with `dism /Mount-Image` + `dism /Add-Driver /ForceUnsigned` on `windows-latest`.
4. **No `findstr.exe` in WinPE:** WinPE 22621 does not include `findstr.exe`; use plain `diskpart`, `pnputil`, `reg query`, `for`.
5. **WDK `sprdsdhc.c` include/link rules:** Include `<ntddk.h>` before `<storport.h>`, do NOT include `<scsi.h>` (conflicts with `<storport.h>`), link `storport.lib ntoskrnl.lib hal.lib`, and do not access `HwInit.VirtualDevice` (only exists on `ConfigInfo`).
6. **UUP Dump `get_aria2.ps1` on `windows-latest`:** Legacy `powershell.exe` spawned from `cmd.exe` inside a `pwsh` step loses `Get-FileHash`. Run `& .\files\get_aria2.ps1` directly under `pwsh`, then stub `files\get_aria2.ps1` to `exit 0` before calling `cmd.exe /c "uup_download_windows.cmd 49127c4b-02dc-482e-ac4f-ec4d659b7547"`.
7. **ACPI `_CRS` PnP Code 12:** Never give two ACPI devices overlapping `Memory32Fixed` ranges. `touch.asl` (`OVT4160`) claims only `0x20150000` (`0x1000`); drivers map shared `AP_APB`/`AON_APB`/`GPIO` directly via `MmMapIoSpaceEx`.

---

## 5. Exact Where-We-Left-Off State & Immediate Next Steps

The user has finished backing up their apps & memory and is **about to execute Steps A → B → C below** (container will be wiped during Step A's `Format Data`).

### Step A — Stage WinPE Auto-Installer on `WINESP` & Write Dual-Boot GPT (Termux `su`)
```sh
su
mkdir -p /data/local/tmp/winesp
mount /dev/block/by-name/blackbox /data/local/tmp/winesp
tar -xf /sdcard/x6525-winpe-arm64.tar -C /data/local/tmp/winesp --no-same-owner
touch /data/local/tmp/winesp/EMMC_OK.TXT
sync
umount /data/local/tmp/winesp

dd if=/sdcard/gpt_pri_dualboot.bin of=/dev/block/mmcblk0 bs=512 seek=1 count=33 conv=notrunc
dd if=/sdcard/gpt_bak_dualboot.bin of=/dev/block/mmcblk0 bs=512 seek=244509663 count=33 conv=notrunc
sync
reboot recovery
```
In Recovery: **Format Data** (reformats new 65 GiB `p73` `userdata`), then boot Android `slot_b`.
*(Rollback anytime: restore `gpt_head.bin` at `seek=0 count=34` and `gpt_bak_orig.bin` at `seek=244509663 count=33`.)*

### Step B — Format `p74` (`windows`) as NTFS & Download Windows 11 (Fresh Android `slot_b` Termux)
```sh
pkg update -y && pkg install -y root-repo && pkg install -y ntfs-3g curl
su
mkfs.ntfs -Q -L WINDOWS /dev/block/by-name/windows
mkdir -p /data/local/tmp/win
ntfs-3g /dev/block/by-name/windows /data/local/tmp/win
cd /data/local/tmp/win
BASE="https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525"
curl -L -C - -O "$BASE/install.swm"
curl -L -C - -O "$BASE/install2.swm"
curl -L -C - -O "$BASE/install3.swm"
curl -L -C - -O "$BASE/install_win11.cmd"
ls -lh
sync
cd / && umount /data/local/tmp/win
```

### Step C — Hands-Free Install & First Boot into Full Windows 11 ARM64
1. Boot **`slot_a` → `WINESP` → `EFI\Boot\bootaa64.efi`**.
2. WinPE auto-runs `install_win11.cmd`: applies all 3 `.swm` files (~4–8 min), runs `bcdboot`, configures `numproc 1` + `testsigning on` + `nointegritychecks on` + `highestmode yes`, renames `install_win11.cmd` → `install_win11.done`, and reboots after 15s.
3. On reboot, boot **`slot_a` → `WINESP` → `EFI\Microsoft\Boot\bootmgfw.efi`** → Full Windows 11 23H2 ARM64 Desktop (auto-login `X6525`, touchscreen + auto touch keyboard enabled)!

---

## 6. Post-Boot Troubleshooting & Future Drivers (For Next Session)

- **If first boot hits a BSOD** (`AutoReboot = 0`, `DisplayParameters = 1` are already enabled so the exact stop code & 4 params will stay on screen!):
  - `INACCESSIBLE_BOOT_DEVICE (0x7B)`: check `bcdedit` `osdevice` / `device` points to `p74`, verify `sprdsdhc` `Start = 0` + `Group = SCSI Miniport` + `SanPolicy = 1` in `W:\Windows\System32\config\SYSTEM`, or check if `sprdsdhc` needs `PnpInterface\17` / `CriticalDeviceDatabase` / `ACPI\SPRD7140` boot-start flag (`BootFlags = 0x10` or `StartOverride`).
  - `0xC0000428` (unsigned driver at boot): confirm `testsigning on` and `nointegritychecks on` on both `{bootmgr}` and `{default}` in `WINESP\EFI\Microsoft\Boot\BCD`.
  - To re-enter WinPE anytime: re-extract `x6525-winpe-arm64.tar` onto `blackbox` (`WINESP`) from Android `slot_b` Termux (`su`).
- **Next Windows 11 Drivers to Build Once Desktop Boots:**
  1. **USB (`sprd,qogirl6-musb` @ `0x64900000`, SPI 101)** — USB host/OTG or USB RNDIS/tethering for internet/ADB/keyboard.
  2. **Battery / Charging / Fuel Gauge (`SC2730` PMIC over ADI SPI4 `@ 0x64200000`)** — ACPI `_BST`/`_BIF` or battery miniclass driver.
  3. **microSD (`201a0000.sdio`, SPI 51)** — easy port of `sprdsdhc.sys` (`ACPI\SPRD7141`) for expandable Windows storage.
  4. **Audio / Wi-Fi / Display Backlight / Multi-core PSCI bring-up.**

---

## 7. Related Repo & Community Contribution

- **User's Repo:** `https://github.com/Seuj09/edk2-sprd` (`main`)
  - EDK2 UEFI (flashed on `boot_a`): Run `47671602966` (`2aee5ad`)
  - WinPE Auto-Installer: Run `47749381852` (`7457328`)
  - Windows 11 23H2 ARM64 Release (`win11-arm64-x6525`): Run `47751333517` (`59aded2`)
- **Side Contribution (FreeYond M5A `Kyros70/edk2_m5a`):**
  - Opened **PR #1** (`https://github.com/Kyros70/edk2_m5a/pull/1`, branch `Seuj09:fix-chipone-touch-sram-fw`) implementing stock ICNL9916/ICNL9916C SRAM firmware download + SPI3 `BIT8|BIT21`/`ext-26m` + UEFI finger-up release. Kyros confirmed touch worked; also diagnosed their WinPE `pnputil`/`DISM Error 87` (need offline `dism /Add-Driver /ForceUnsigned` + test-signed `.cat` on `windows-latest`).
