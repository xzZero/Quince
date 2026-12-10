# Helpers shared by the packaging scripts. Dot-source this file.

# Lists the reparse points (junctions, symlinks) under $Path without following any of them.
function Get-StageLinks([string]$Path) {
    foreach ($item in Get-ChildItem -LiteralPath $Path -Force) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { $item.FullName }
        elseif ($item.PSIsContainer) { Get-StageLinks $item.FullName }
    }
}

# Deletes an old stage. Refuses when the stage is or holds a link: Windows PowerShell 5.1's
# recursive Remove-Item can follow a junction and delete the runtime storage behind it (L-13).
function Remove-Stage([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return }
    $links = @()
    if ((Get-Item -LiteralPath $Path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { $links = @($Path) }
    else { $links = @(Get-StageLinks $Path) }
    if ($links.Count) {
        $links | ForEach-Object { Write-Host "  link: $_" }
        throw "Refusing to delete $Path`: it contains links (junctions or symlinks) that may point at runtime data. Remove each link with 'rmdir <link>' (this removes only the link), then run again."
    }
    Remove-Item -LiteralPath $Path -Recurse -Force
}

# The llvm-strip for QEMU: $Explicit (-Strip), then $EnvValue ($env:WSM_STRIP), then the first
# of $Defaults that exists. A named path that does not exist, or no tool at all, throws: an
# unstripped QEMU does not match the gate's stripped_sha256 and is ~170 MB larger.
function Find-LlvmStrip([string]$Explicit, [string]$EnvValue, [string[]]$Defaults) {
    if ($Explicit) {
        if (-not (Test-Path -LiteralPath $Explicit -PathType Leaf)) { throw "llvm-strip not found at -Strip $Explicit" }
        return $Explicit
    }
    if ($EnvValue) {
        if (-not (Test-Path -LiteralPath $EnvValue -PathType Leaf)) { throw "llvm-strip not found at WSM_STRIP=$EnvValue" }
        return $EnvValue
    }
    foreach ($p in $Defaults) { if (Test-Path -LiteralPath $p -PathType Leaf) { return $p } }
    throw "llvm-strip not found: pass -Strip, set WSM_STRIP, or install MSYS2 CLANG64 at $($Defaults -join ' or ')"
}

# release-local.ps1's QEMU (owner 2026-12-10): $Packaging\qemu-manifest.json's provenance picks
# exactly one source. "runner" takes $QemuArtifact, a backed-up qemu-build.yml artifact
# (<run id>\<name>\, the run one of source_runs, every file as its SHA256SUMS lists). "local" takes
# $QemuDir, the staged local build (bin\qemu-system-x86_64.exe and the pinned files). The other
# source is refused. A stripped copy of qemu-system-x86_64.exe (in $WorkDir) passes
# $Packaging\qemu-gate.ps1, and a local folder's file list too, before anything is staged.
# Returns the folder build-release.ps1 stages (its -QemuDir).
function Select-ReleaseQemu([string]$Packaging, [string]$Strip, [string]$WorkDir, [string]$QemuArtifact, [string]$QemuDir) {
    $m = Get-Content -LiteralPath (Join-Path $Packaging 'qemu-manifest.json') -Raw | ConvertFrom-Json
    $local = [string]$m.provenance -eq 'local'
    if ($local) {
        if ($QemuArtifact) { throw "qemu-manifest.json is a local pin: give the local build as -QemuDir, not the runner artifact $QemuArtifact" }
        if (-not $QemuDir) { throw 'qemu-manifest.json is a local pin: give the local build as -QemuDir' }
        $qemu = (Resolve-Path -LiteralPath $QemuDir).Path.TrimEnd('\')
    } else {
        if ($QemuDir) { throw "qemu-manifest.json is a runner pin: give a source_runs artifact as -QemuArtifact, not -QemuDir $QemuDir" }
        if (-not $QemuArtifact) { throw 'qemu-manifest.json is a runner pin: give a source_runs artifact as -QemuArtifact' }
        $qemu = (Resolve-Path -LiteralPath $QemuArtifact).Path.TrimEnd('\')
        $run = Split-Path -Leaf (Split-Path -Parent $qemu)
        if (@($m.source_runs) -notcontains $run) { throw "QEMU artifact run '$run' is not in qemu-manifest.json source_runs ($(@($m.source_runs) -join ', '))" }
        $listed = @{}
        foreach ($line in Get-Content -LiteralPath (Join-Path $qemu 'SHA256SUMS')) {
            if ($line -notmatch '^([0-9a-f]{64})  (\S.*)$') { throw "malformed SHA256SUMS line in the QEMU artifact: $line" }
            $listed[$Matches[2]] = $Matches[1]
        }
        foreach ($f in Get-ChildItem -LiteralPath $qemu -Recurse -File -Force) {
            $rel = $f.FullName.Substring($qemu.Length + 1).Replace('\', '/')
            if ($rel -eq 'SHA256SUMS') { continue }
            if (-not $listed.ContainsKey($rel)) { throw "QEMU artifact file $rel is not in its SHA256SUMS" }
            $got = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($got -ne $listed[$rel]) { throw "SHA-256 mismatch for $($f.FullName): $got, SHA256SUMS lists $($listed[$rel])" }
            $listed.Remove($rel)
        }
        if ($listed.Count) { throw "QEMU artifact lacks files its SHA256SUMS lists: $($listed.Keys -join ', ')" }
    }
    New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
    $exe = Join-Path $WorkDir 'qemu-system-x86_64.exe'
    Copy-Item -LiteralPath (Join-Path $qemu 'bin\qemu-system-x86_64.exe') -Destination $exe
    & $Strip --strip-debug $exe
    if ($LASTEXITCODE -ne 0) { throw "llvm-strip failed ($LASTEXITCODE)" }
    $gate = Join-Path $Packaging 'qemu-gate.ps1'
    # A runner artifact is gated file by file later, after build-release.ps1's exclusions; a local
    # folder is already the staged set.
    if ($local) { & $gate -QemuExe $exe -QemuDir $qemu } else { & $gate -QemuExe $exe }
    $qemu
}

# The files the GPL source bundle takes from packaging\patches: the patches qemu-manifest.json
# `patches` names (the shipped QEMU build), reims-ctl's own patch (scripts/build-qemu-reims.sh
# applies it to the reims-ctl that is shipped, not to QEMU) and QEMU-SOURCES.txt. A patch kept
# in the folder but not built, such as a deferred one, stays out. A named file that is missing throws.
function Get-BundlePatchFiles([string]$PatchDir, [string]$ManifestPath) {
    $names = @((Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json).patches) +
             @('reims-ctl-windows-arm64-tcg.patch', 'QEMU-SOURCES.txt')
    foreach ($n in $names) {
        $p = Join-Path $PatchDir $n
        if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Source bundle file missing: $p" }
        $p
    }
}

# The MSYS2 source packages the GPL source bundle holds: msys2-sources.lock (sha256sum format,
# # comments). Returns @{ File; Sha256 } per line; a malformed line throws.
function Get-Msys2SourcePins([string]$LockPath) {
    foreach ($line in Get-Content -LiteralPath $LockPath) {
        if (-not $line.Trim() -or $line.StartsWith('#')) { continue }
        if ($line -notmatch '^([0-9a-f]{64})  (mingw-w64-[A-Za-z0-9+._-]+\.src\.tar\.zst)$') { throw "malformed line in ${LockPath}: $line" }
        @{ File = $Matches[2]; Sha256 = $Matches[1] }
    }
}

# The notices every package holds at these paths: copy-licenses.ps1 copies them from the
# repository, verify-release.ps1 checks a downloaded package for them.
function Get-ReleaseNoticeFiles {
    @('LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md', 'LICENSES/GPL-2.0-or-later.txt',
      'LICENSES/third-party/GPL-2.0.txt', 'LICENSES/third-party/GPL-3.0.txt',
      'LICENSES/third-party/LGPL-3.0.txt', 'LICENSES/third-party/QEMU-COPYING.txt',
      'LICENSES/third-party/QEMU-LICENSE.txt', 'LICENSES/third-party/reims-vgpu-NOTICE.txt',
      'LICENSES/third-party/metal2vulkan-NOTICE.txt', 'LICENSES/third-party/maclator-LICENSE.txt',
      'LICENSES/third-party/rebar-LICENSE.txt', 'LICENSES/third-party/WebView2-LICENSE.txt',
      'LICENSES/third-party/WebView2-NOTICE.txt', 'LICENSES/third-party/LGPL-2.1.txt',
      'LICENSES/third-party/MPL-2.0.txt')
    # The licence texts of the DLLs and firmware beside QEMU (packaging\source-map.txt, L-802):
    # every file under these repository folders. A missing folder throws.
    $root = Split-Path -Parent $PSScriptRoot
    foreach ($d in 'qemu-libs', 'firmware') {
        Get-ChildItem -LiteralPath (Join-Path $root "LICENSES\third-party\$d") -Recurse -File -ErrorAction Stop | Sort-Object FullName |
            ForEach-Object { $_.FullName.Substring($root.Length + 1).Replace('\', '/') }
    }
}
