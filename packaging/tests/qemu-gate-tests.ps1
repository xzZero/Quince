# P3 M3.6-F Step G2: the QEMU ship gate refuses anything but the pinned, Pascal-patched build.
# Runs on a temp folder only; never on a real dist or runtime folder.
$ErrorActionPreference = 'Stop'
$gate = Join-Path (Split-Path -Parent $PSScriptRoot) 'qemu-gate.ps1'
$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("wsmac-qemu-gate-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$tmp\patches" | Out-Null
$failures = 0
function Expect([string]$name, [bool]$shouldPass, [scriptblock]$run) {
    $passed = $true
    try { & $run } catch { $passed = $false; $why = $_.Exception.Message }
    if ($passed -ne $shouldPass) { Write-Output "FAIL ${name}: passed=$passed $why"; $script:failures++ }
}
try {
    $patched = "$tmp\patched.exe"; [System.IO.File]::WriteAllBytes($patched, [byte[]](1, 2, 3, 4))
    $unpatched = "$tmp\unpatched.exe"; [System.IO.File]::WriteAllBytes($unpatched, [byte[]](9, 9, 9))   # stands in for WSM's QEMU (SHA ae59363d...)
    $sha = (Get-FileHash -Algorithm SHA256 $patched).Hash.ToLowerInvariant()
    foreach ($p in 'qemu-a.patch', 'metal2vulkan-pascal.patch') { Set-Content "$tmp\patches\$p" 'x' }
    $manifest = "$tmp\manifest.json"
    $write = { param($s) @{ patches = @('qemu-a.patch', 'metal2vulkan-pascal.patch'); required_patch = 'metal2vulkan-pascal.patch'; stripped_sha256 = $s } |
               ConvertTo-Json | Set-Content $manifest }
    & $write $sha
    $applied = "$tmp\applied.txt"; Set-Content $applied "Applied in this order:`nqemu-a.patch`nmetal2vulkan-pascal.patch`n"
    $pending = "$tmp\pending.txt"; Set-Content $pending "Applied in this order:`nqemu-a.patch`n`nPending, not yet in any shipped QEMU:`nmetal2vulkan-pascal.patch`n"

    Expect 'matching build passes' $true { & $gate -QemuExe $patched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    Expect 'unpatched QEMU fails' $false { & $gate -QemuExe $unpatched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    Expect 'Pascal patch only pending fails' $false { & $gate -QemuExe $patched -Manifest $manifest -Sources $pending -PatchDir "$tmp\patches" }
    Remove-Item "$tmp\patches\metal2vulkan-pascal.patch"
    Expect 'missing patch file fails' $false { & $gate -QemuExe $patched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    Set-Content "$tmp\patches\metal2vulkan-pascal.patch" 'x'
    & $write 'PLACEHOLDER-until-M3.6-F-Step-3'
    Expect 'placeholder SHA fails closed' $false { & $gate -QemuExe $patched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    # The real manifest names the Pascal patch, and every patch it lists exists in packaging\patches.
    $real = Get-Content (Join-Path (Split-Path -Parent $PSScriptRoot) 'qemu-manifest.json') -Raw | ConvertFrom-Json
    if ($real.required_patch -ne 'metal2vulkan-pascal.patch' -or $real.patches -notcontains 'metal2vulkan-pascal.patch') { Write-Output 'FAIL real manifest lacks the Pascal patch'; $failures++ }
    foreach ($p in $real.patches) {
        if (-not (Test-Path (Join-Path (Split-Path -Parent $PSScriptRoot) "patches\$p"))) { Write-Output "FAIL real manifest patch missing: $p"; $failures++ }
    }

    # Security review L1: every other staged QEMU file (before strip) must be pinned in "files", and
    # no unpinned file may be staged. qemu-system-x86_64.exe is gated after strip (-QemuExe).
    $q = "$tmp\qemu"
    New-Item -ItemType Directory -Path "$q\bin", "$q\share\firmware" | Out-Null
    [System.IO.File]::WriteAllBytes("$q\bin\qemu-system-x86_64.exe", [byte[]](7, 7))   # not stripped yet
    [System.IO.File]::WriteAllBytes("$q\bin\qemu-img.exe", [byte[]](1))
    [System.IO.File]::WriteAllBytes("$q\bin\libva.dll", [byte[]](2))
    [System.IO.File]::WriteAllBytes("$q\share\firmware\fw.json", [byte[]](3))
    $files = @{}
    foreach ($rel in 'bin/qemu-img.exe', 'bin/libva.dll', 'share/firmware/fw.json') {
        $files[$rel] = (Get-FileHash -Algorithm SHA256 (Join-Path $q $rel)).Hash.ToLowerInvariant()
    }
    $writeFiles = { param($f) @{ patches = @('qemu-a.patch', 'metal2vulkan-pascal.patch'); required_patch = 'metal2vulkan-pascal.patch'; stripped_sha256 = $sha; files = $f } |
                    ConvertTo-Json | Set-Content $manifest }
    $runDir = { & $gate -QemuDir $q -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    & $writeFiles $files
    Expect 'pinned QEMU folder passes' $true $runDir
    Expect 'folder and stripped exe together pass' $true { & $gate -QemuExe $patched -QemuDir $q -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    [System.IO.File]::WriteAllBytes("$q\bin\libva.dll", [byte[]](2, 0))
    Expect 'changed DLL fails' $false $runDir
    [System.IO.File]::WriteAllBytes("$q\bin\libva.dll", [byte[]](2))
    [System.IO.File]::WriteAllBytes("$q\bin\extra.dll", [byte[]](4))
    Expect 'unpinned extra file fails' $false $runDir
    Remove-Item "$q\bin\extra.dll"
    Remove-Item "$q\share\firmware\fw.json"
    Expect 'missing pinned file fails' $false $runDir
    [System.IO.File]::WriteAllBytes("$q\share\firmware\fw.json", [byte[]](3))
    Expect 'restored folder passes' $true $runDir
    & $write $sha
    Expect 'manifest without files fails closed' $false $runDir
    Expect 'no QEMU given fails' $false { & $gate -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    # The real manifest pins the shipped helpers and firmware, and keeps the approved stripped SHA.
    foreach ($rel in 'bin/qemu-img.exe', 'bin/reims-vgpu-compile.exe', 'bin/libva.dll', 'bin/vaon12_drv_video.dll', 'share/kvmvapic.bin', 'share/efi-virtio.rom') {
        if ([string]$real.files.$rel -notmatch '^[0-9a-f]{64}$') { Write-Output "FAIL real manifest does not pin $rel"; $failures++ }
    }
    if ($real.stripped_sha256 -ne '45e34d4ad50deb03a4da05768b1e64789b29627bb91d80f3ff1cc1e073bddb8c') { Write-Output 'FAIL real manifest stripped_sha256 changed'; $failures++ }
} finally { Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue }
if ($failures) { Write-Output "qemu-gate-tests: $failures failure(s)"; exit 1 }
Write-Output 'qemu-gate-tests passed'
exit 0
