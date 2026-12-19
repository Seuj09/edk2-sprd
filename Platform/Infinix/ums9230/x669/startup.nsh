@echo -off
echo "========================================"
echo " X669 UEFI storage check (startup.nsh)"
echo "========================================"
echo ""
echo "[1/2] map -r:"
map -r
echo ""
echo "[2/2] X669LogSave: scan every BLK, dump UFS regs, save log to misc"
X669LogSave.efi
echo ""
echo "=== Done. Read the log back from Android (see docs/X669_HW_NOTES.md) ==="
echo ""
echo "=== X669AndroidBoot: booting slot A Android (any key = cancel) ==="
X669AndroidBoot.efi
echo "X669AndroidBoot returned (cancelled or failed). Staying in UEFI."
