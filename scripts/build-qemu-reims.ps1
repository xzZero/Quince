# Builds the native parts from the pins in scripts\reims-pins.env (P3 B1) by running
# scripts/build-qemu-reims.sh in MSYS2's CLANG64 environment:
#   qemu  QEMU 11.1.90 with reims-vgpu and the WSMac patch set (packaging/patches/QEMU-SOURCES.txt,
#         including metal2vulkan-pascal.patch), plus its stripped copy for packaging
#   ctl   reims-ctl;  util  reims-util
# The result is build\qemu-reims (gitignored) with SHA256SUMS; nothing is installed or shipped.
# The global PATH is not read or changed: the environment is set for this process only.
param(
    [string[]]$Parts = @('qemu', 'ctl', 'util'),
    [string]$Msys = 'H:\Tools\msys64',
    [string]$RustHome = 'H:\Tools\Rust',
    [int]$Jobs = 2
)

$ErrorActionPreference = 'Stop'
$bash = Join-Path $Msys 'usr\bin\bash.exe'
if (-not (Test-Path $bash)) { throw "MSYS2 not found at $Msys" }
if (-not (Test-Path (Join-Path $RustHome 'cargo\bin\rustup.exe'))) { throw "rustup not found in $RustHome" }
# -Parts qemu,ctl arrives as one string from powershell -File; accept both forms.
$Parts = @($Parts | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
foreach ($p in $Parts) { if ($p -notin 'qemu', 'ctl', 'util') { throw "unknown part: $p (use qemu, ctl, util)" } }

$env:MSYSTEM = 'CLANG64'
$env:CHERE_INVOKING = '1'
$env:MSYS2_PATH_TYPE = 'minimal'
$env:RUSTUP_HOME = Join-Path $RustHome 'rustup'
$env:CARGO_HOME = Join-Path $RustHome 'cargo'
$env:JOBS = "$Jobs"
$env:PARTS = $Parts -join ','

$script = (Join-Path $PSScriptRoot 'build-qemu-reims.sh') -replace '\\', '/'
& $bash -lc "exec bash '$script'"
if ($LASTEXITCODE -ne 0) { throw "build-qemu-reims.sh failed with exit code $LASTEXITCODE" }
