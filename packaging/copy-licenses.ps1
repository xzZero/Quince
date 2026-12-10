# Copies the reviewed, version-controlled notice bundle into a release stage.
# No downloads, runtime changes or deletion. Missing required texts fail packaging.
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Stage,
    [Parameter(Mandatory = $true)][string]$QemuDir
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'stage-utils.ps1')
$required = Get-ReleaseNoticeFiles
foreach ($relative in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $Root $relative) -PathType Leaf)) {
        throw "Missing required release license/notice: $relative"
    }
}
$edk = Join-Path $QemuDir 'share/edk2-licenses.txt'
if (-not (Test-Path -LiteralPath $edk -PathType Leaf)) { throw 'Missing required firmware notices: edk2-licenses.txt' }
foreach ($relative in $required) {
    $destination = Join-Path $Stage $relative
    New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $Root $relative) -Destination $destination -Force
}
New-Item -ItemType Directory -Path (Join-Path $Stage 'licenses') -Force | Out-Null
Copy-Item -LiteralPath $edk -Destination (Join-Path $Stage 'licenses/edk2-licenses.txt') -Force
