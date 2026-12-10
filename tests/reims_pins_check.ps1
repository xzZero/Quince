# P3 B1 (TD-07, TD-08): the native build's pins. scripts/reims-pins.env must give REIMS_REV,
# QEMU_REV, M2V_REV and UTIL_REV as 40 hex characters each, and REIMS_REV must equal kReimsRev in
# wsm/reims_contract.hpp (the reims-ctl WSMac is written against). Exits 1 on any mismatch.
param(
    [string]$Env = (Join-Path (Split-Path -Parent $PSScriptRoot) 'scripts\reims-pins.env'),
    [string]$Header = (Join-Path (Split-Path -Parent $PSScriptRoot) 'src\wsm-runtime\include\wsm\reims_contract.hpp')
)
$ErrorActionPreference = 'Stop'
$bad = @()
if (-not (Test-Path -LiteralPath $Env -PathType Leaf)) {
    Write-Output "reims_pins_check: $Env is missing"
    exit 1
}
$pins = @{}
foreach ($line in Get-Content -LiteralPath $Env) {
    if ($line -match '^\s*(#|$)') { continue }
    if ($line -match '^([A-Z0-9_]+)=(.*)$') { $pins[$Matches[1]] = $Matches[2].Trim() } else { $bad += "unreadable line: $line" }
}
foreach ($k in 'REIMS_REV', 'QEMU_REV', 'M2V_REV', 'UTIL_REV') {
    if (-not $pins.ContainsKey($k)) { $bad += "$k is missing" }
    elseif ($pins[$k] -notmatch '^[0-9a-f]{40}$') { $bad += "$k is not 40 hex characters: $($pins[$k])" }
}
$m = [regex]::Match((Get-Content -LiteralPath $Header -Raw), 'kReimsRev\s*=\s*"([^"]*)"')
if (-not $m.Success) { $bad += "kReimsRev not found in $Header" }
elseif ($pins['REIMS_REV'] -ne $m.Groups[1].Value) { $bad += "REIMS_REV ($($pins['REIMS_REV'])) differs from kReimsRev ($($m.Groups[1].Value))" }
if ($bad) { $bad | ForEach-Object { Write-Output "reims_pins_check: $_" }; exit 1 }
Write-Output 'reims_pins_check: clean'
exit 0
