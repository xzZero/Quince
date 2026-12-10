# WSMac release packager.
#
# Builds dist\WSMac-<ver>-win64\ (and a .zip of it): everything a clean Windows PC needs to set up
# the macOS runtime and run Mac apps, and nothing from this machine (no runtime disk, no apps
# list, no browser cache, no keys). macOS itself is never shipped: setup downloads it from Apple
# on the user's PC.
#
# Layout (paths the code resolves relative to the install root):
#   bin\                      wsmacdbg.exe, wsmacd.exe, WsmacManager.exe, wsmaclaunch.exe, wsmac.exe
#                             (the installer puts bin\ on the user PATH for wsmac.exe)
#   ui\                       the WSMac library and setup wizard
#   src\wsm-guest\...         scripts WSMac copies into macOS (install, trim, shrink, first boot)
#   cache\cargo\bin\          reims-ctl.exe + reims-util.exe (runtime owner, OpenCore builder)
#   runtime\reims-ctl\qemu\current\   QEMU with reims-vgpu, x86-64 only, debug info stripped
#   runtime\reims-ctl\prebuilt\       the GPU option ROM and macOS GPU kexts
#   licenses\                 notices; GPL-SOURCES.txt names the source bundle
#
# Needs dist\WSMac-<ver>-gpl-sources.zip from make-source-bundle.ps1 (or -SourceBundle).
# -Iscc <path to ISCC.exe> also builds dist\WSMac-Setup-<ver>.exe from this stage.
# llvm-strip: -Strip, else $env:WSM_STRIP, else toolchains\msys64 or H:\Tools\msys64 (clang64\bin); none fails.
param([string]$Version = ([regex]::Match((Get-Content (Join-Path (Split-Path -Parent $PSScriptRoot) 'CMakeLists.txt') -Raw), 'project\(WSMac VERSION ([0-9.]+)').Groups[1].Value), [switch]$NoZip, [string]$BinDir = "", [string]$QemuDir = "", [string]$SourceBundle = "", [string]$Iscc = "", [string]$Strip = "")

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'stage-utils.ps1')
$root  = Split-Path -Parent $PSScriptRoot
if ($Version -notmatch '^[0-9A-Za-z][0-9A-Za-z._-]*$') { throw 'Invalid package version' }

# P8.2: no package without the GPL source bundle (packaging\make-source-bundle.ps1), checked
# before anything is staged. Its manifest must name the QEMU baseline in QEMU-SOURCES.txt.
if (-not $SourceBundle) { $SourceBundle = Join-Path $root "dist\WSMac-$Version-gpl-sources.zip" }
if (-not (Test-Path -LiteralPath $SourceBundle -PathType Leaf)) { throw "missing GPL source bundle $SourceBundle - run packaging\make-source-bundle.ps1 -Version $Version" }
$qemuBaseline = [regex]::Match((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'patches\QEMU-SOURCES.txt') -Raw), 'qemu-reims-vgpu, ([0-9a-f]{40})').Groups[1].Value
Add-Type -AssemblyName System.IO.Compression.FileSystem
$bundleZip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $SourceBundle).Path)
try {
    $entry = $bundleZip.Entries | Where-Object { $_.FullName -match '^[^/]+/SOURCES\.txt$' } | Select-Object -First 1
    if (-not $entry) { throw "GPL source bundle $SourceBundle has no SOURCES.txt" }
    $reader = New-Object IO.StreamReader($entry.Open())
    try { $bundleManifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
} finally { $bundleZip.Dispose() }
if (-not $qemuBaseline -or -not $bundleManifest.Contains($qemuBaseline)) { throw "GPL source bundle $SourceBundle does not name QEMU baseline '$qemuBaseline' (QEMU-SOURCES.txt)" }
$stage = Join-Path $root "dist\WSMac-$Version-win64"
$zip   = Join-Path $root "dist\WSMac-$Version-win64.zip"
$strip = Find-LlvmStrip $Strip $env:WSM_STRIP @((Join-Path $root 'toolchains\msys64\clang64\bin\llvm-strip.exe'), 'H:\Tools\msys64\clang64\bin\llvm-strip.exe')
if (-not $BinDir) { $BinDir = Join-Path $root 'build\native\bin' }

function Copy-Dir($from, $to, [string[]]$excludeFiles = @(), [string[]]$excludeDirs = @()) {
    New-Item -ItemType Directory -Force -Path $to | Out-Null
    $args = @($from, $to, '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP', '/R:1', '/W:1')
    if ($excludeFiles.Count) { $args += '/XF'; $args += $excludeFiles }
    if ($excludeDirs.Count)  { $args += '/XD'; $args += $excludeDirs }
    & robocopy @args | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "copy failed: $from -> $to (robocopy $LASTEXITCODE)" }
}

# Fresh stage every time: an old stage once picked up a WebView2 browser cache.
$distRoot = [IO.Path]::GetFullPath((Join-Path $root 'dist')) + [IO.Path]::DirectorySeparatorChar
if (-not [IO.Path]::GetFullPath($stage).StartsWith($distRoot, [StringComparison]::OrdinalIgnoreCase)) { throw 'Stage must remain inside dist' }
Remove-Stage $stage
New-Item -ItemType Directory -Force -Path "$stage\bin", "$stage\ui", "$stage\licenses" | Out-Null

# 1. WSMac itself.
foreach ($exe in 'wsmacdbg.exe', 'wsmacd.exe', 'WsmacManager.exe', 'wsmaclaunch.exe', 'wsmac.exe') {
    $p = Join-Path $BinDir $exe
    if (-not (Test-Path $p)) { throw "missing $exe - build first (cmake --build build\native)" }
    Copy-Item $p "$stage\bin\" -Force
}
Copy-Dir (Join-Path $root 'src\wsm-manager') "$stage\ui"
foreach ($d in 'agent', 'provision') {
    Copy-Dir (Join-Path $root "src\wsm-guest\$d") "$stage\src\wsm-guest\$d"
}

# 2. The runtime owner.
New-Item -ItemType Directory -Force -Path "$stage\cache\cargo\bin" | Out-Null
foreach ($exe in 'reims-ctl.exe', 'reims-util.exe') { Copy-Item (Join-Path $root "cache\cargo\bin\$exe") "$stage\cache\cargo\bin\" -Force }
Copy-Dir (Join-Path $root 'runtime\reims-ctl\prebuilt') "$stage\runtime\reims-ctl\prebuilt"

# 3. QEMU, as a real folder (reims-ctl loads qemu\current\bin\qemu-system-x86_64.exe).
#    Only what an x86-64 macOS guest uses: no firmware for other CPUs, no second (windowless)
#    QEMU build, no developer tools.
if (-not $QemuDir) { $QemuDir = Join-Path $root 'runtime\reims-ctl\qemu\current' }
$qemu = (Get-Item -LiteralPath $QemuDir).FullName
$t = (Get-Item $qemu).Target; if ($t) { $qemu = @($t)[0] }
$otherCpus = @('edk2-aarch64-*', 'edk2-riscv64-*', 'edk2-loongarch64-*', 'hexagon*', 'hppa-firmware*', 'openbios-*',
               's390-ccw.img', 'slof.bin', 'skiboot.lid', 'u-boot*', 'palcode-clipper', 'opensbi-*', 'npcm*',
               'ast27x0_bootrom.bin', 'QEMU,*.bin', 'vof*.bin', 'pnv-pnor.bin', 'qemu_vga.ndrv', 'dtb')
$devTools  = @('qemu-system-x86_64w.exe', 'qemu-io.exe', 'qemu-nbd.exe', 'qemu-storage-daemon.exe', 'qemu-edid.exe',
               'elf2dmp.exe', '*.exe.debug-orig', '*.pdb', '*.log', '*.jsonl')
Copy-Dir $qemu "$stage\runtime\reims-ctl\qemu\current" ($otherCpus + $devTools + @('SHA256SUMS')) @('include', 'stripped')
# Ship gate, whole set (security review L1): every other staged QEMU file (helpers, DLLs, firmware)
# is the pinned runner build, checked before llvm-strip changes the .exe files.
# qemu-system-x86_64.exe is gated after the strip, below.
& (Join-Path $PSScriptRoot 'qemu-gate.ps1') -QemuDir "$stage\runtime\reims-ctl\qemu\current"
# These two files are required by the bundled x86-64 QEMU command line. A package
# without them starts reims-ctl but fails before the guest is created (issue #38).
foreach ($asset in 'share\kvmvapic.bin', 'share\efi-virtio.rom') {
    $p = Join-Path "$stage\runtime\reims-ctl\qemu\current" $asset
    if (-not (Test-Path $p -PathType Leaf)) { throw "missing required QEMU runtime asset in package: $asset" }
}
# The QEMU build must carry WSMac's WHPX fixes (nested-virtualization fallback, startup IPIs for
# the extra vCPUs). 0.2.5 was packaged from an older build without them and failed with
# "WHPX: Failed to create a virtual processor" on some PCs (issue #138).
$qexe = [System.IO.File]::ReadAllBytes("$stage\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe")
$qtext = [System.Text.Encoding]::ASCII.GetString($qexe)
foreach ($marker in 'whpx_forward_startup_ipis', 'continuing without nested virt') {
    if (-not $qtext.Contains($marker)) { throw "bundled QEMU lacks the WHPX fix '$marker': build from the fixed QEMU (-QemuDir)" }
}
Get-ChildItem "$stage\runtime\reims-ctl\qemu\current\bin\*.exe" | ForEach-Object {
    & $strip --strip-debug $_.FullName
    if ($LASTEXITCODE -ne 0) { throw "llvm-strip failed on $($_.Name) ($LASTEXITCODE)" }
}
# Ship gate (P3 M3.6-F): only the pinned, Pascal-patched QEMU may be packaged (qemu-manifest.json).
& (Join-Path $PSScriptRoot 'qemu-gate.ps1') -QemuExe "$stage\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe"

# 4. Licences (QEMU is GPL-2.0: its source is the reims-vgpu checkout's QEMU tree).
& (Join-Path $PSScriptRoot 'copy-licenses.ps1') -Root $root -Stage $stage -QemuDir $qemu
foreach ($l in @(@('upstream\reims-vgpu\LICENSE', 'LICENSE-reims-vgpu.txt'), @('upstream\metal2vulkan\LICENSE', 'LICENSE-metal2vulkan.txt'),
                 @('upstream\maclator\LICENSE', 'LICENSE-maclator.txt'), @('upstream\rebar\LICENSE', 'LICENSE-rebar.txt'))) {
    $p = Join-Path $root $l[0]; if (Test-Path $p) { Copy-Item $p (Join-Path "$stage\licenses" $l[1]) }
}
foreach ($l in Get-ChildItem $qemu -File -Filter 'COPYING*' -ErrorAction SilentlyContinue) { Copy-Item $l.FullName "$stage\licenses\QEMU-$($l.Name).txt" }
foreach ($l in @('edk2-licenses.txt')) { $p = Join-Path $qemu "share\$l"; if (Test-Path $p) { Copy-Item $p "$stage\licenses\$l" } }
# The package names its corresponding source; the bundle itself ships beside it in the release.
Set-Content -LiteralPath "$stage\licenses\GPL-SOURCES.txt" -Value $bundleManifest -Encoding ASCII
if ($QemuDir -and (Test-Path (Join-Path $PSScriptRoot 'patches\QEMU-SOURCES.txt'))) {
    Copy-Dir (Join-Path $PSScriptRoot 'patches') "$stage\licenses\qemu-patches"
}

# 5. Nothing personal may be in the package.
$leaks = Get-ChildItem $stage -Recurse -Force | Where-Object {
    $_.FullName -match '\\(webview2|EBWebView|vms|installers|base|snapshots)(\\|$)' -or
    $_.Name -in @('apps.json', 'id_ed25519', 'id_ed25519.pub', 'password', 'runtime-ready.json', 'license-acceptance.json', 'recent-apps.txt') -or
    $_.Extension -in @('.qcow2', '.img', '.dmg')
}
if ($leaks) { $leaks | ForEach-Object { Write-Host "  leak: $($_.FullName)" }; throw "the package contains files from this machine" }

$size = (Get-ChildItem $stage -Recurse -File | Measure-Object Length -Sum).Sum
Write-Host ("Staged {0} ({1:N0} MB)" -f $stage, ($size / 1MB))
if (-not $NoZip) {
    if (Test-Path $zip) { Remove-Item -Force $zip }
    & "$env:SystemRoot\System32\tar.exe" -a -cf $zip -C (Split-Path $stage) (Split-Path $stage -Leaf)
    if ($LASTEXITCODE -ne 0) { throw "zip failed" }
    Write-Host ("Packaged {0} ({1:N0} MB)" -f $zip, ((Get-Item $zip).Length / 1MB))
}
# The installer gets the same version as the stage (L-16): dist\WSMac-Setup-<ver>.exe.
if ($Iscc) {
    & $Iscc "/DMyAppVersion=$Version" "/DStageDir=$stage" (Join-Path $PSScriptRoot 'wsm-setup.iss')
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }
}
