@echo -off
echo "========================================"
echo " X669 UEFI storage check (startup.nsh)"
echo "========================================"
echo ""
echo "[1/2] map -r:"
map -r
echo ""
echo "[2/2] dblk blk0 1 1 (GPT header of first block device):"
dblk blk0 1 1
echo ""
echo "=== Done! Look for BLK0..BLKn and EFI PART above ==="
echo "=== If no BLK devices appear, the UFS driver is not loaded yet ==="
