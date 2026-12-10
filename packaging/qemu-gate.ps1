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
