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

# The notices every package holds at these paths: copy-licenses.ps1 copies them from the
# repository, verify-release.ps1 checks a downloaded package for them.
function Get-ReleaseNoticeFiles {
    @('LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md', 'LICENSES/GPL-2.0-or-later.txt',
      'LICENSES/third-party/GPL-2.0.txt', 'LICENSES/third-party/GPL-3.0.txt',
      'LICENSES/third-party/LGPL-3.0.txt', 'LICENSES/third-party/QEMU-COPYING.txt',
      'LICENSES/third-party/QEMU-LICENSE.txt', 'LICENSES/third-party/reims-vgpu-NOTICE.txt',
      'LICENSES/third-party/metal2vulkan-NOTICE.txt', 'LICENSES/third-party/maclator-LICENSE.txt',
      'LICENSES/third-party/rebar-LICENSE.txt', 'LICENSES/third-party/WebView2-LICENSE.txt',
      'LICENSES/third-party/WebView2-NOTICE.txt')
}
