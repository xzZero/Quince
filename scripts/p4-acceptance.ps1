# P4 acceptance (Task A1): builds the sample iOS app in tests\fixtures\ios-sample with xcodebuild in
# the macOS guest, driven only through wsmac, for the iOS Simulator and for device with signing off.
# It installs nothing: Xcode (wsmac --xcode-install) and its iOS platform must be there already.
# Prints one PASS or FAIL line per build with its exit code; exits 0 only when both pass.
#
#   powershell -File scripts\p4-acceptance.ps1 -Instance p4-fresh [-Wsmac <path to wsmac.exe>]
param(
    [Parameter(Mandatory = $true)][ValidatePattern('^[a-z0-9][a-z0-9-]{0,31}$')][string]$Instance,
    [string]$Wsmac = 'wsmac'
)
$ErrorActionPreference = 'Stop'
$fixtures = Join-Path (Split-Path $PSScriptRoot -Parent) 'tests\fixtures'

# The instance must be the default one: wsmac runs commands there.
$default = (& $Wsmac -l | Where-Object { $_ -like '`* *' }) -replace '^\* ', ''
if ($default -ne $Instance) { throw "Run 'wsmac --set-default $Instance' first (the default is '$default')." }

# Copy the project: tar on Windows, tar in the guest, through wsmac's stdin.
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
$copy = Start-Process -FilePath 'cmd.exe' -NoNewWindow -Wait -PassThru -ArgumentList '/c',
    "`"`"$tar`" -cf - -C `"$fixtures`" ios-sample | `"$Wsmac`" --cd ~ tar -xf -`""
if ($copy.ExitCode -ne 0) { throw "Copying the sample project into macOS failed (exit $($copy.ExitCode))." }

$common = @('--cd', '~/ios-sample', 'xcodebuild', '-project', 'WSMacSample.xcodeproj', '-scheme', 'WSMacSample',
            '-derivedDataPath', '/tmp/wsmac-dd')
$builds = [ordered]@{
    'simulator' = @('-destination', 'generic/platform=iOS Simulator', 'build')
    'device'    = @('-destination', 'generic/platform=iOS', 'CODE_SIGNING_ALLOWED=NO', 'build')
}
$failed = 0
foreach ($name in $builds.Keys) {
    $out = & $Wsmac @common @($builds[$name]) 2>&1 | Out-String
    $code = $LASTEXITCODE
    $ok = $code -eq 0 -and $out -match '\*\* BUILD SUCCEEDED \*\*'
    if (-not $ok) { $failed++; Write-Host ($out -split "`n" | Select-Object -Last 30 | Out-String) }
    Write-Host ("{0} {1} (exit {2})" -f ($(if ($ok) { 'PASS' } else { 'FAIL' })), $name, $code)
}
exit $(if ($failed) { 1 } else { 0 })
