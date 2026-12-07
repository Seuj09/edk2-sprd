# Infinix Smart 8 (`X6525` / Unisoc T606 `UMS9230`) — EDK2 & Windows 11 ARM64 Project Handoff

> **Purpose:** Complete, self-contained project state & resume guide. Import this file (and `GEMINI.md`) into a new host/container/session after backing up Android data to continue straight into full Windows 11 23H2 ARM64 installation.

---

## 1. Hardware Summary (`X6525` / `UMS9230` / `qogirl6`)

- **Device:** Infinix Smart 8 (`X6525`, `androidboot.hardware=X6525`, `androidboot.dtbo_idx=18`)
- **SoC:** Unisoc Tiger T606 (`UMS9230` / `qogirl6`), ARMv8.2-A (`aarch64`, LSE/FP16/DotProd)
- **CPUs:** 8 cores (6× Cortex-A55 `0x000..0x500` + 2× Cortex-A75 `0x600..0x700`), PSCI 0.2 (`smc`)
  - **IMPORTANT:** Windows 11 MUST have **`numproc 1`** in BCD (Unisoc power management limitation).
- **RAM:** 4 GB LPDDR4X (`0x80000000`–`0x17ffff000`)
- **Storage:** 128 GB eMMC (`mmcblk0`, 122,254,848 KiB = `244,509,696` 512B sectors, `116.5 GiB` usable)
  - Controller: `201d0000.sdio` (`sprd,sdhci-r11`, 8-bit, SPI 42 → GIC GSIV `74` / `0x4A`)
  - Clocks: `AP_APB` `0x20001000` `BIT25` (`emmc_eb`) + `AON_APB` `0x6400113C` `BIT8|BIT9` (`emmc 2x/1x`)
  - Quirk: `SDHCI_SOFTWARE_RESET` `BIT3` (`SDHCI_HW_RESET_CARD`) MUST be preserved on reset!
- **Display:** `lcd_td4160_hx_mipi_hdp_x6525` (`720×1612` portrait, `rgb888`, 24 bpp), UEFI framebuffer `logobuffer@9e000000` (`0x00ab0000`)
- **Touchscreen:** OmniVision `TD4160` TCM over **AP_SPI3** (`0x20150000`, Mode 3, `AP_APB_SET 0x20001000` `BIT8|BIT21`, `AP_CLK_SPI3 0x20010058 = 0` `ext-26m` 6.5 MHz), Reset = AP GPIO `145` (`0x91`, active-low), IRQ/ATTN = `EIC_ASYNC 16` (`0x641200A0 + 0x1C`, `BIT0`, active-low). Flashless TDDI (requires Host Download firmware `HdlFirmware01.c`).
- **PMIC:** SC2730 (`SPI4 @ 0x64200000`, watchdog disarmed in UEFI)
- **Active Slots:**
  - **`boot_a`** (`mmcblk0p36`): Flashed with our **verified EDK2 UEFI** image (`Seuj09/edk2-sprd`, commit `2aee5ad`, CI run `47671602966`).
  - **`boot_b`** (`mmcblk0p37`): Stock/Android LunarisOS 3.13 (`slot_b`) — kept intact as working Android dual-boot!

---

## 2. Exact Current Status (Everything Hardware-Verified!)

### Completed & Verified on Real Hardware
1. **EDK2 UEFI (`Seuj09/edk2-sprd`, flashed on `boot_a`, CI run `47671602966`, commit `2aee5ad`):**
   - Display (`720×1612`), hardware buttons (Vol+/Vol-/Power), PMIC WDT disarm.
   - **`SprdTd4160TouchDxe`:** UEFI touchscreen working (downloads `TD4160` HDL firmware over SPI3).
   - **`SprdEmmcDxe`:** Internal 128 GB eMMC + GPT + FAT32 (`WINESP` on `blackbox`) working.
   - **ACPI DSDT:** `ACPI\OVT4160` (`touch.asl`, unique `_CRS 0x20150000` size `0x1000`) and `ACPI\SPRD7140` (`emmc.asl`, GSIV `0x4A`) verified.
2. **`WINESP` Partition (`blackbox` = `mmcblk0p48`, LBA `11716608..12740607`, 500 MiB):**
   - Formatted FAT32 (`newfs_msdos -F 32 -c 8 -L WINESP /dev/block/by-name/blackbox`).
   - Safe for Android (`fstab.X6525` has `nofail`, no `formattable`).
   - Already has Microsoft Basic Data `TypeGUID` (`EBD0A0A2-B9E5-4433-87C0-68B6B72699C7`).
3. **Windows 11 22H2 ARM64 Kernel (`ntoskrnl.exe` / WinPE `22621`) + Both Custom ARM64 Drivers (`Seuj09/edk2-sprd`, commit `a2a413a`, CI run `47729297762`):**
   - **`td4160hid.sys`** (`WindowsDrivers/td4160hid/`): Pure WDM HID minidriver (`HidRegisterMinidriver`, zero KMDF dependency, reuses UEFI-loaded TD4160 firmware with embedded HDL fallback). **Status: Started & Touch Working in Windows!**
   - **`sprdsdhc.sys`** (`WindowsDrivers/sprdsdhc/`): Virtual Storport miniport on **`ACPIBus (0x11)`** (matches `ACPI\SPRD7140` `DevicePropertyLegacyBusType = 0x11`), `StartType = 0` (`SERVICE_BOOT_START`), `<4 GiB` non-cached contiguous ADMA2 + PIO fallback. **Status: Boot-start verified with ZERO BSODs; `diskpart` sees `Disk 0` (`116 GB`, `GPT *`)!**
   - **Installer-ready WinPE** (`x6525-winpe-arm64.tar`, 308 MB, CI run `47729297762`): Already includes `StartType = 0`, `SanPolicy = 1`, `CrashControl\AutoReboot = 0`, `DisplayParameters = 1`, BCD `numproc 1` + `testsigning on` + `nointegritychecks on`, and staged drivers inside **`X:\Drivers\sprdsdhc`** & **`X:\Drivers\td4160hid`**.

---

## 3. Critical Discovery: Exact Cause of `Disk 0 Offline (Signature Collision)`

Inspected raw LBA `0..33` (`gpt_head.bin`, backed up on `/sdcard/gpt_head.bin`):
- `DiskGUID = 11111111-2222-3333-4444-000000000000` (valid, non-zero).
- Unisoc's factory flasher sets every partition's `UniquePartitionGUID` to the **first 16 ASCII bytes of its partition name** (`prodnv` → `"prodnv\0..."`).
- Out of all **73 partitions**, **exactly 2 partitions** have names longer than 16 characters and collide:
  - `p57` (`vbmeta_system_ext_a`, 19 chars) → `UniqueGUID = 76626d6574615f73797374656d5f6578` (`"vbmeta_system_ex"`)
  - `p58` (`vbmeta_system_ext_b`, 19 chars) → `UniqueGUID = 76626d6574615f73797374656d5f6578` (`"vbmeta_system_ex"`)
- Windows `partmgr.sys` detects the duplicate `UniquePartitionGUID` between `p57` and `p58` and marks `Disk 0` **`Offline (Signature Collision)`** without mounting any volumes!

### Key Partition Map (from live `gpt_head.bin`)
| # | Name | LBA Range | Size | Notes |
|---|---|---|---|---|
| `p36` | `boot_a` | `575488..706559` | 64.0 MiB | EDK2 UEFI (flashed) |
| `p37` | `boot_b` | `706560..837631` | 64.0 MiB | Android boot (intact) |
| `p46` | `super` | `1345536..11585535` | 5000.0 MiB | Android dynamic partitions |
| `p48` | `blackbox` | `11716608..12740607` | 500.0 MiB | **`WINESP` (FAT32 ESP)** |
| `p57` | `vbmeta_system_ext_a` | (in GPT) | 1 MiB | Colliding UniqueGUID (`"vbmeta_system_ex"`) |
| `p58` | `vbmeta_system_ext_b` | (in GPT) | 1 MiB | Colliding UniqueGUID (**randomize this 1 GUID!**) |
| `p73` | `userdata` | `13641728..244505599` | 110.1 GiB (`112726.5 MiB`) | Encrypted F2FS (`dm-46`); split this for dual-boot |

---

## 4. Exact Step-by-Step Resume Plan (Full Windows 11 23H2 ARM64 Dual-Boot)

### Step 1: Backup (User In Progress)
- Back up Android accounts/app data/files off the phone.
- Copy off `/sdcard/`:
  - `X6525_WOA_HANDOFF.md`
  - `GEMINI.md`
  - `gpt_head.bin` (original 17 KB primary GPT backup)
  - `x6525-winpe-arm64.tar` (or re-download anytime via `gh run download 47729297762 -R Seuj09/edk2-sprd -n x6525-winpe-arm64` or re-run `.github/workflows/winpe-arm64.yml`)
- Note: EDK2 UEFI on `boot_a` is already flashed and archived in CI run `47671602966` (`Seuj09/edk2-sprd`).

### Step 2: Fix `p58` Duplicate `UniquePartitionGUID` + Partition eMMC for Dual-Boot
In Recovery (TWRP/OrangeFox) or Linux/Termux root (after backup, since shrinking FBE `userdata` requires reformatting `userdata`):
1. **Fix the Signature Collision (non-destructive, required for Windows to bring `Disk 0` Online):**
   - Randomize `p58` (`vbmeta_system_ext_b`)'s `UniquePartitionGUID` (`sgdisk -u 58:R /dev/block/mmcblk0`).
   - Verify with `sgdisk -v /dev/block/mmcblk0` (Android mounts by `/dev/block/by-name/vbmeta_system_ext_b`, unaffected!).
2. **Split `p73` (`userdata`, 110.1 GiB) for Android + Windows 11 23H2 ARM64:**
   - Delete `p73` (`userdata`), recreate:
     - `p73` `userdata`: e.g. **65–70 GiB** (reformat in recovery / Android first boot)
     - `p74` `windows`: **40–45 GiB**, TypeGUID `EBD0A0A2-B9E5-4433-87C0-68B6B72699C7` (Microsoft Basic Data), formatted **NTFS** (`mkfs.ntfs -f -L WINDOWS` or in WinPE `format fs=ntfs quick label=WINDOWS`).
   - Keep `p48` (`blackbox` / `WINESP`, 500 MiB FAT32) as the UEFI ESP! (Can optionally set its TypeGUID to EFI System Partition `C12A7328-F81F-11D2-BA4B-00A0C93EC93B` or leave as Basic Data — `bootaa64.efi` boots from either.)

### Step 3: Obtain Windows 11 23H2 ARM64 (`22631`) Image
- User chose **Windows 11 22H2/23H2 ARM64** (matches proven `22621` kernel, lighter on 4 GB RAM).
- Source: **UUP Dump (`uupdump.net`, build `22631` `arm64`, English, Home or Pro)** → produces genuine official Microsoft `install.wim` (or `install.esd`).
- Can build/download on a PC or via a GitHub Actions workflow in `Seuj09/edk2-sprd`.

### Step 4: Deploy Windows 11 23H2 ARM64 onto `p74` (`WINDOWS`) + Inject Drivers & BCD
1. Boot `slot_a` → `WINESP` → WinPE (`x6525-winpe-arm64.tar` from run `47729297762`).
   - Verify `Disk 0` is now **Online**, `WINESP` and `WINDOWS` volumes appear!
2. Apply `install.wim` to `W:` (`p74` NTFS):
   ```cmd
   dism /Apply-Image /ImageFile:<path>\install.wim /Index:1 /ApplyDir:W:\
   ```
3. Inject our two verified ARM64 drivers (already staged inside WinPE at `X:\Drivers\`!):
   ```cmd
   dism /Image:W:\ /Add-Driver /Driver:X:\Drivers\sprdsdhc\sprdsdhc.inf /ForceUnsigned
   dism /Image:W:\ /Add-Driver /Driver:X:\Drivers\td4160hid\td4160hid.inf /ForceUnsigned
   ```
4. Apply offline registry tweaks to `W:\Windows\System32\config\SYSTEM`:
   ```cmd
   reg load HKLM\WIN_SYS W:\Windows\System32\config\SYSTEM
   reg add "HKLM\WIN_SYS\ControlSet001\Services\partmgr\Parameters" /v SanPolicy /t REG_DWORD /d 1 /f
   reg add "HKLM\WIN_SYS\ControlSet001\Control\CrashControl" /v AutoReboot /t REG_DWORD /d 0 /f
   reg add "HKLM\WIN_SYS\ControlSet001\Control\CrashControl" /v DisplayParameters /t REG_DWORD /d 1 /f
   reg unload HKLM\WIN_SYS
   ```
5. (Recommended) Add `W:\Windows\Panther\unattend.xml` (OOBE bypass + local user account + auto-login + skip MSA/Wi-Fi so no USB keyboard is needed on first boot!).
6. Create UEFI boot files & mandatory `numproc 1` BCD on `S:` (`WINESP` = `p48`):
   ```cmd
   bcdboot W:\Windows /s S: /f UEFI
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} numproc 1
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} testsigning on
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} nointegritychecks on
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} highestmode yes
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} bootstatuspolicy IgnoreAllFailures
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} recoveryenabled no
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {bootmgr} testsigning on
   bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {bootmgr} nointegritychecks on
   ```
7. Reboot `slot_a` → `WINESP` → `EFI\Microsoft\Boot\bootmgfw.efi` → **Windows 11 23H2 ARM64 boots from internal eMMC with working touchscreen!**

---

## 5. Key Repositories & Artifacts

- **Main Repo (EDK2 + ARM64 Windows Drivers + WinPE CI):** `https://github.com/Seuj09/edk2-sprd` (`main` @ `a2a413a`)
  - EDK2 UEFI Build (flashed on `boot_a`): Run `47671602966` (commit `2aee5ad`)
  - WinPE Installer + Boot-Start `sprdsdhc.sys` + `td4160hid.sys`: Run `47729297762` (commit `a2a413a`)
- **Side Contribution (FreeYond M5A Chipone Touch PR):** `https://github.com/Kyros70/edk2_m5a/pull/1` (`Seuj09:fix-chipone-touch-sram-fw`)
- **Pre-Injected Windows 11 23H2 ARM64 Release (`win11-arm64-x6525`, CI run `47751333517`, 3.10 GB total):**
  - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install.swm` (1399 MB)
  - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install2.swm` (1392 MB)
  - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install3.swm` (314 MB)
  - `https://github.com/Seuj09/edk2-sprd/releases/download/win11-arm64-x6525/install_win11.cmd` (hands-free auto-installer)
- **WinPE Auto-Installer CI Run:** `47749381852` (auto-runs `install_win11.cmd` on boot — no USB keyboard needed!)

---

## 6. Post-Format Android Termux Commands (Format `p74` NTFS & Download Win11)

After writing `gpt_pri_dualboot.bin` + `gpt_bak_dualboot.bin` and formatting `userdata` in Recovery (so Android boots fresh with 65 GiB `p73` and 45.08 GiB `p74` `/dev/block/by-name/windows`), run in Termux:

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

Then reboot **`slot_a` → `WINESP` → `EFI\Boot\bootaa64.efi`**:
- WinPE auto-detects `install_win11.cmd`, applies all 3 `.swm` files to `WINDOWS`, writes UEFI boot files + `numproc 1` / `testsigning on` BCD to `WINESP`, renames `install_win11.cmd` → `install_win11.done`, and reboots after 15s!
- Next boot: **`slot_a` → `WINESP` → `EFI\Microsoft\Boot\bootmgfw.efi`** → Full Windows 11 ARM64 Desktop (auto-login `X6525`, touch + on-screen keyboard enabled)!
- **Build & Dev Environment Rules:**
  - Always build EDK2, WDK ARM64 drivers, and WinPE on GitHub Actions (`windows-latest` / `ubuntu-latest`).
  - Avoid KMDF in WinPE `22621` drivers (WDK 26100 KMDF 1.33 mismatches 22621's 1.31); pure WDM (`td4160hid.sys`) + Storport (`sprdsdhc.sys`) work cleanly.
  - Keep `slot_b` Android intact when dual-booting.
