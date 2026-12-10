# X6525 (Unisoc UMS9230): make "8 Cores 4GB" the default Windows boot entry.
#
# Entries are found by description, never by {current}, so the script gives the
# same result whether you run it from the 1-core or from the 8-core entry.
#   "Windows 11 - 8 Cores 4GB"   numproc 8, full 4 GB (no truncatememory) -> DEFAULT
#   "Windows 11 - 1 Core Safe"   numproc 1, stays in the menu as the fallback
#   "Windows 11 - 6 Cores A55"   numproc 6, for boot_6cores.cmd
# If 8 cores ever hangs, force-reboot and pick "1 Core Safe" in the boot menu.
#
# Run as administrator. Safe to run more than once.
param(
  [switch]$Pause,    # wait for Enter at the end (double-click use)
  [switch]$Reboot    # reboot in 5 seconds when done
)

$ErrorActionPreference = "Continue"

$SafeDesc = "Windows 11 - 1 Core Safe"
$Desc8    = "Windows 11 - 8 Cores 4GB"
$Desc6    = "Windows 11 - 6 Cores A55"

function Get-OsEntries {
  $text = (bcdedit /enum osloader) -join "`n"
  $list = @()
  foreach ($blk in ($text -split "(?m)^\s*$")) {
    if ($blk -match "(?m)^identifier\s+(\{[^}\s]+\})") {
      $id = $Matches[1]
      $desc = ""
      if ($blk -match "(?m)^description\s+(.*?)\s*$") { $desc = $Matches[1] }
      $np = $null
      if ($blk -match "(?m)^numproc\s+(\d+)") { $np = [int]$Matches[1] }
      $list += [pscustomobject]@{ Id = $id; Desc = $desc; NumProc = $np }
    }
  }
  return $list
}

function Get-DefaultId {
  $bm = (bcdedit /enum "{bootmgr}") -join "`n"
  if ($bm -match "(?m)^default\s+(\{[^}\s]+\})") { return $Matches[1] }
  return $null
}

function Copy-Entry([string]$From, [string]$Desc) {
  $out = (bcdedit /copy $From /d $Desc) -join " "
  if ($out -match "\{[0-9a-fA-F-]+\}") { return $Matches[0] }
  Write-Host "ERROR: could not copy $From -> $Desc"
  Write-Host $out
  return $null
}

function Fail([string]$Msg) {
  Write-Host "ERROR: $Msg"
  if ($Pause) { Read-Host "Press Enter to close" }
  exit 1
}

Write-Host "=== X6525: 8 Cores 4GB as default boot entry ==="
Write-Host "Current boot: $env:NUMBER_OF_PROCESSORS core(s)"
Write-Host ""

$entries = Get-OsEntries
$defId   = Get-DefaultId

# --- 1 Core Safe -----------------------------------------------------------
$safe = $entries | Where-Object { $_.Desc -match "1 Core Safe" } | Select-Object -First 1
if ($safe) {
  $safeId = $safe.Id
  Write-Host "Safe entry: $($safe.Desc) ($safeId)"
} else {
  $cand = $entries | Where-Object { $_.Id -eq $defId } | Select-Object -First 1
  if (-not $cand) { Fail "cannot find the current default boot entry." }
  if ($cand.NumProc -eq 1) {
    $safeId = $cand.Id
    bcdedit /set $safeId description $SafeDesc | Out-Null
    Write-Host "Renamed the 1-core default entry to: $SafeDesc ($safeId)"
  } else {
    $safeId = Copy-Entry $cand.Id $SafeDesc
    if (-not $safeId) { Fail "no 1 Core Safe entry could be created." }
    bcdedit /set $safeId numproc 1 | Out-Null
    Write-Host "Created: $SafeDesc ($safeId)"
  }
}
bcdedit /set $safeId bootmenupolicy Legacy | Out-Null

# --- 8 Cores 4GB -----------------------------------------------------------
$e8 = $entries | Where-Object { $_.Desc -eq $Desc8 } | Select-Object -First 1
if ($e8) {
  $id8 = $e8.Id
  Write-Host "Reusing: $Desc8 ($id8)"
} else {
  $id8 = Copy-Entry $safeId $Desc8
  if (-not $id8) { Fail "no 8 Cores entry could be created." }
  Write-Host "Created: $Desc8 ($id8)"
}
bcdedit /set $id8 numproc 8 | Out-Null
bcdedit /deletevalue $id8 truncatememory 2>$null | Out-Null
bcdedit /deletevalue $id8 removememory 2>$null | Out-Null
bcdedit /set $id8 bootmenupolicy Legacy | Out-Null
bcdedit /set $id8 testsigning on | Out-Null
bcdedit /set $id8 nointegritychecks on | Out-Null
bcdedit /set $id8 highestmode yes | Out-Null

# --- 6 Cores A55 (used by boot_6cores.cmd) -----------------------------------
$e6 = $entries | Where-Object { $_.Desc -match "6 Cores" } | Select-Object -First 1
if (-not $e6) {
  $id6 = Copy-Entry $safeId $Desc6
  if ($id6) {
    bcdedit /set $id6 numproc 6 | Out-Null
    bcdedit /set $id6 bootmenupolicy Legacy | Out-Null
    Write-Host "Created: $Desc6 ($id6)"
  }
} else {
  $id6 = $e6.Id
}

# --- menu order: 8 cores first, then the safe entry, then 6 cores ---------------
foreach ($id in @($id6, $safeId, $id8)) {
  if ($id) {
    bcdedit /displayorder $id /remove 2>$null | Out-Null
    bcdedit /displayorder $id /addfirst | Out-Null
  }
}
bcdedit /default $id8 | Out-Null
bcdedit /deletevalue "{bootmgr}" bootsequence 2>$null | Out-Null
bcdedit /set "{bootmgr}" displaybootmenu yes | Out-Null
bcdedit /set "{bootmgr}" timeout 5 | Out-Null

Write-Host ""
Write-Host "=== Boot manager ==="
bcdedit /enum "{bootmgr}"
Write-Host ""
Write-Host "=== Default entry ==="
bcdedit /enum $id8
Write-Host ""
Write-Host "Done. 8 Cores 4GB is now the default."
Write-Host "If it hangs: force-reboot and choose '$SafeDesc' in the boot menu (5 s timeout)."

if ($Reboot) {
  Write-Host "Rebooting in 5 seconds..."
  Start-Sleep -Seconds 5
  shutdown /r /t 0
} elseif ($Pause) {
  Read-Host "Press Enter to close"
}
