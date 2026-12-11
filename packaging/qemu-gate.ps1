# QEMU ship gate (P3 M3.6-F, owner 2026-12-08): the packaged qemu-system-x86_64.exe must be the
# pinned, Pascal-patched build in qemu-manifest.json, and QEMU-SOURCES.txt must list the required
# patch as applied (not under "Pending"). Throws on any mismatch; a placeholder SHA fails closed.
# -QemuExe: the stripped qemu-system-x86_64.exe against stripped_sha256 (after build-release.ps1's
# llvm-strip). -QemuDir: the staged QEMU folder before strip (security review L1): every other
# file must be listed in "files" with its SHA-256, and every listed file must be there.
param(
    [string]$QemuExe,
    [string]$QemuDir,
    [string]$Manifest,
    [string]$Sources,
    [string]$PatchDir
)
$ErrorActionPreference = 'Stop'
# Defaults resolved here: Windows PowerShell 5.1 leaves $PSScriptRoot empty in param defaults under -File.
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Manifest) { $Manifest = Join-Path $here 'qemu-manifest.json' }
if (-not $Sources) { $Sources = Join-Path $here 'patches\QEMU-SOURCES.txt' }
if (-not $PatchDir) { $PatchDir = Join-Path $here 'patches' }
if (-not $QemuExe -and -not $QemuDir) { throw 'qemu-gate.ps1 needs -QemuExe and/or -QemuDir' }
$m = Get-Content -LiteralPath $Manifest -Raw | ConvertFrom-Json
# Provenance (owner 2026-12-10). A runner pin names two or more qemu-build.yml runs that built
# stripped_sha256. A local pin records two or more local builds whose stripped exe and staged
# file list both match this manifest. Both record their patches (FL1, below). A build's files_sha256 is the SHA-256 of "<sha256>  <path>`n" lines (sha256sum
# format, lowercase, '/' paths, sorted by ordinal path) over "files". Neither relaxes the checks below.
$hex = '^[0-9a-fA-F]{64}$'
switch ([string]$m.provenance) {
    { $_ -in '', 'runner' } {
        $runs = @($m.source_runs | ForEach-Object { [string]$_ } | Where-Object { $_ -match '^[0-9]+$' } | Select-Object -Unique)
        if ($runs.Count -lt 2) { throw 'qemu-manifest.json runner pin needs two or more source_runs that built stripped_sha256: packaging refused' }
    }
    'local' {
        if ($m.source_runs) { throw 'qemu-manifest.json local pin must not list source_runs: packaging refused' }
        $builds = @($m.local_pin.builds)
        if ($builds.Count -lt 2 -or @($builds | ForEach-Object { [string]$_.name } | Select-Object -Unique).Count -ne $builds.Count) {
            throw 'qemu-manifest.json local pin needs two or more distinct local builds: packaging refused'
        }
        $names = [string[]]@($m.files.PSObject.Properties | ForEach-Object { $_.Name })
        [Array]::Sort($names, [StringComparer]::Ordinal)
        $list = -join ($names | ForEach-Object { "$(([string]$m.files.$_).ToLowerInvariant())  $_`n" })
        $digest = -join ([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($list)) | ForEach-Object { $_.ToString('x2') })
        foreach ($b in $builds) {
            if ([string]$b.stripped_sha256 -notmatch $hex -or [string]$b.stripped_sha256 -ne [string]$m.stripped_sha256) { throw "local build $($b.name): stripped SHA-256 does not match stripped_sha256: packaging refused" }
            if ([string]$b.files_sha256 -ne $digest) { throw "local build $($b.name): staged file list does not match the pinned files: packaging refused" }
            if ([string]$b.build_log_sha256 -notmatch $hex) { throw "local build $($b.name) has no build-log SHA-256: packaging refused" }
        }
    }
    default { throw "qemu-manifest.json provenance '$($m.provenance)' is not runner or local: packaging refused" }
}
# Security review FL1: every pin records the patches it was built with (runner_pin.patches or
# local_pin.patches: name and SHA-256 each, in "patches" order), checked against $PatchDir. The
# GPL source bundle takes "patches", so a pin built with any other patch set is refused, such as
# the runner pin 45e34d4a, built before the reset-state and UsbDk patches.
$kind = if ([string]$m.provenance -eq 'local') { 'local' } else { 'runner' }
$built = @(if ($kind -eq 'local') { $m.local_pin.patches } else { $m.runner_pin.patches })
if ((@($built | ForEach-Object { [string]$_.name }) -join '|') -ne (@($m.patches) -join '|')) {
    throw "qemu-manifest.json $kind pin was built with patches that differ from `"patches`" (names or order): packaging refused"
}
foreach ($p in $built) {
    $f = Join-Path $PatchDir $p.name
    if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { throw "patch listed in qemu-manifest.json is missing: $($p.name)" }
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $f).Hash -ne ([string]$p.sha256).ToUpperInvariant()) { throw "patch $($p.name) is not the one the $kind pin was built with: packaging refused" }
}
if ($QemuExe) {
    $want = [string]$m.stripped_sha256
    if ($want -notmatch '^[0-9a-fA-F]{64}$') { throw "qemu-manifest.json has no approved QEMU SHA-256 yet ('$want'): packaging refused" }
    $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $QemuExe).Hash
    if ($got -ne $want.ToUpperInvariant()) {
        throw "packaged QEMU $QemuExe (SHA-256 $got) is not the approved build ($want): build it with the Pascal fix (M3.6-F)"
    }
}
if ($QemuDir) {
    if (-not $m.files) { throw 'qemu-manifest.json pins no QEMU files: packaging refused' }
    $pinned = @{}   # relative path with '/' -> SHA-256 (keys compare case-insensitively, as Windows paths do)
    foreach ($p in $m.files.PSObject.Properties) {
        if ([string]$p.Value -notmatch '^[0-9a-fA-F]{64}$') { throw "qemu-manifest.json has no SHA-256 for $($p.Name)" }
        $pinned[$p.Name] = ([string]$p.Value).ToUpperInvariant()
    }
    $root = (Resolve-Path -LiteralPath $QemuDir).Path.TrimEnd('\')
    if (-not (Test-Path -LiteralPath (Join-Path $root 'bin\qemu-system-x86_64.exe') -PathType Leaf)) { throw "no bin\qemu-system-x86_64.exe in $root" }
    $seen = @{}
    foreach ($f in Get-ChildItem -LiteralPath $root -Recurse -File -Force) {
        $rel = $f.FullName.Substring($root.Length + 1).Replace('\', '/')
        if ($rel -eq 'bin/qemu-system-x86_64.exe') { continue }   # pinned after strip (-QemuExe)
        if (-not $pinned.ContainsKey($rel)) { throw "QEMU file $rel is not pinned in qemu-manifest.json: packaging refused" }
        $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $f.FullName).Hash
        if ($got -ne $pinned[$rel]) { throw "QEMU file $rel (SHA-256 $got) is not the pinned build ($($pinned[$rel]))" }
        $seen[$rel] = $true
    }
    foreach ($k in $pinned.Keys) { if (-not $seen.ContainsKey($k)) { throw "pinned QEMU file is missing: $k" } }
}
foreach ($p in $m.patches) {
    if (-not (Test-Path -LiteralPath (Join-Path $PatchDir $p) -PathType Leaf)) { throw "patch listed in qemu-manifest.json is missing: $p" }
}
$required = [string]$m.required_patch
if (-not $required -or $m.patches -notcontains $required) { throw 'qemu-manifest.json must list its required patch' }
# Only the text before a "Pending" heading counts as applied.
$text = Get-Content -LiteralPath $Sources -Raw
$applied = ($text -split '(?m)^Pending', 2)[0]
if (-not $applied.Contains($required)) { throw "QEMU-SOURCES.txt does not list $required as applied" }
