# P3 M3.6-F Step G2: the QEMU ship gate refuses anything but the pinned, Pascal-patched build.
# Runs on a temp folder only; never on a real dist or runtime folder.
$ErrorActionPreference = 'Stop'
$gate = Join-Path (Split-Path -Parent $PSScriptRoot) 'qemu-gate.ps1'
$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("wsmac-qemu-gate-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$tmp\patches" | Out-Null
$failures = 0
# A scanner (Defender, indexer) can hold a just-written temp file, so Set-Content on it fails at random
# ("Stream was not readable", "cannot access the file"). Write the bytes Set-Content wrote (ASCII + CRLF)
# with a bounded retry, and give every manifest version a new path.
function Write-Text([string]$path, [string]$text) {
    for ($i = 1; ; $i++) {
        try { [System.IO.File]::WriteAllText($path, "$text`r`n", (New-Object System.Text.UTF8Encoding $false)); return }
        catch [System.IO.IOException], [System.UnauthorizedAccessException] { if ($i -ge 10) { throw }; Start-Sleep -Milliseconds 50 }
    }
}
function Write-Manifest([string]$json) { $script:manifest = Join-Path $tmp ('manifest-' + [guid]::NewGuid().ToString('N') + '.json'); Write-Text $script:manifest $json }
function Expect([string]$name, [bool]$shouldPass, [scriptblock]$run) {
    $passed = $true
    try { & $run } catch { $passed = $false; $why = $_.Exception.Message }
    if ($passed -ne $shouldPass) { Write-Output "FAIL ${name}: passed=$passed $why"; $script:failures++ }
}
try {
    $patched = "$tmp\patched.exe"; [System.IO.File]::WriteAllBytes($patched, [byte[]](1, 2, 3, 4))
    $unpatched = "$tmp\unpatched.exe"; [System.IO.File]::WriteAllBytes($unpatched, [byte[]](9, 9, 9))   # stands in for WSM's QEMU (SHA ae59363d...)
    $sha = (Get-FileHash -Algorithm SHA256 $patched).Hash.ToLowerInvariant()
    foreach ($p in 'qemu-a.patch', 'metal2vulkan-pascal.patch') { Write-Text "$tmp\patches\$p" 'x' }
    # The patches a pin was built with (FL1): name and SHA-256 each, in "patches" order.
    $recorded = @(foreach ($p in 'qemu-a.patch', 'metal2vulkan-pascal.patch') { [ordered]@{ name = $p; sha256 = (Get-FileHash -Algorithm SHA256 "$tmp\patches\$p").Hash.ToLowerInvariant() } })
    $write = { param($s) @{ patches = @('qemu-a.patch', 'metal2vulkan-pascal.patch'); required_patch = 'metal2vulkan-pascal.patch'; stripped_sha256 = $s; source_runs = @('101', '102')
                            runner_pin = @{ patches = $recorded } } |
               ConvertTo-Json -Depth 6 | ForEach-Object { Write-Manifest $_ } }
    & $write $sha
    $applied = "$tmp\applied.txt"; Write-Text $applied "Applied in this order:`nqemu-a.patch`nmetal2vulkan-pascal.patch`n"
    $pending = "$tmp\pending.txt"; Write-Text $pending "Applied in this order:`nqemu-a.patch`n`nPending, not yet in any shipped QEMU:`nmetal2vulkan-pascal.patch`n"

    Expect 'matching build passes' $true { & $gate -QemuExe $patched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    Expect 'unpatched QEMU fails' $false { & $gate -QemuExe $unpatched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    Expect 'Pascal patch only pending fails' $false { & $gate -QemuExe $patched -Manifest $manifest -Sources $pending -PatchDir "$tmp\patches" }
    Remove-Item "$tmp\patches\metal2vulkan-pascal.patch"
    Expect 'missing patch file fails' $false { & $gate -QemuExe $patched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    Write-Text "$tmp\patches\metal2vulkan-pascal.patch" 'x'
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
    $writeFiles = { param($f, $rec = $recorded)
        $o = @{ patches = @('qemu-a.patch', 'metal2vulkan-pascal.patch'); required_patch = 'metal2vulkan-pascal.patch'; stripped_sha256 = $sha; files = $f; source_runs = @('101', '102') }
        if ($null -ne $rec) { $o.runner_pin = @{ patches = @($rec) } }
        Write-Manifest ($o | ConvertTo-Json -Depth 6) }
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

    # Provenance (owner 2026-12-10): a runner pin needs two runs; a local pin needs two local builds
    # that match stripped_sha256 and the pinned file list, and the patches it was built with.
    $sha256 = { param([string]$t) -join ([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($t)) | ForEach-Object { $_.ToString('x2') }) }
    $listSha = & $sha256 (-join (@('bin/libva.dll', 'bin/qemu-img.exe', 'share/firmware/fw.json') | ForEach-Object { "$($files[$_])  $_`n" }))
    $patchSha = @{}; foreach ($p in 'qemu-a.patch', 'metal2vulkan-pascal.patch') { $patchSha[$p] = (Get-FileHash -Algorithm SHA256 "$tmp\patches\$p").Hash.ToLowerInvariant() }
    $build = { param($n, $s = $sha, $l = $listSha) [ordered]@{ name = $n; stripped_sha256 = $s; files_sha256 = $l; build_log_sha256 = ('a' * 64) } }
    $writePin = { param($builds, $extra = @{})
        $o = [ordered]@{ provenance = 'local'; patches = @('qemu-a.patch', 'metal2vulkan-pascal.patch'); required_patch = 'metal2vulkan-pascal.patch'
                         stripped_sha256 = $sha; files = $files
                         local_pin = [ordered]@{ build_host = 'test'; patches = @(foreach ($p in 'qemu-a.patch', 'metal2vulkan-pascal.patch') { [ordered]@{ name = $p; sha256 = $patchSha[$p] } }); builds = @($builds) } }
        foreach ($k in $extra.Keys) { $o[$k] = $extra[$k] }
        Write-Manifest ($o | ConvertTo-Json -Depth 6) }
    $runBoth = { & $gate -QemuExe $patched -QemuDir $q -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    & $writePin @((& $build 'build-a'), (& $build 'build-b'))
    Expect 'local pin with two matching builds passes' $true $runBoth
    Expect 'local pin still refuses an unpinned exe' $false { & $gate -QemuExe $unpatched -Manifest $manifest -Sources $applied -PatchDir "$tmp\patches" }
    & $writePin @((& $build 'build-a'), (& $build 'build-b' ('b' * 64)))
    Expect 'local pin with a mismatched stripped SHA fails' $false $runBoth
    & $writePin @((& $build 'build-a'), (& $build 'build-b' $sha ('c' * 64)))
    Expect 'local pin with a mismatched file list fails' $false $runBoth
    & $writePin @((& $build 'build-a'))
    Expect 'local pin missing its second build fails' $false $runBoth
    & $writePin @((& $build 'build-a'), (& $build 'build-a'))
    Expect 'local pin with the same build twice fails' $false $runBoth
    & $writePin @((& $build 'build-a'), (& $build 'build-b')) @{ source_runs = @('101', '102') }
    Expect 'local pin that also lists source_runs fails' $false $runBoth
    & $writePin @((& $build 'build-a'), (& $build 'build-b'))
    Write-Text "$tmp\patches\qemu-a.patch" 'changed'
    Expect 'local pin with a changed patch fails' $false $runBoth
    Write-Text "$tmp\patches\qemu-a.patch" 'x'
    Expect 'local pin with the patch restored passes' $true $runBoth
    & $writePin @((& $build 'build-a'), (& $build 'build-b')) @{ provenance = 'mirror' }
    Expect 'unknown provenance fails' $false $runBoth
    & $writeFiles $files
    Expect 'runner pin with two runs passes' $true $runBoth
    @{ patches = @('qemu-a.patch', 'metal2vulkan-pascal.patch'); required_patch = 'metal2vulkan-pascal.patch'; stripped_sha256 = $sha; files = $files; source_runs = @('101')
       runner_pin = @{ patches = $recorded } } |
        ConvertTo-Json -Depth 6 | ForEach-Object { Write-Manifest $_ }
    Expect 'runner pin with one run fails' $false $runBoth

    # FL1: a pin, runner or local, must have been built with exactly the patches "patches" lists
    # (names, order, SHA-256), since the GPL source bundle takes "patches". A runner pin built
    # before a patch was added (45e34d4a, before reset-state and UsbDk) is refused.
    & $writeFiles $files @($recorded[1])
    Expect 'runner pin with a differing patch list fails' $false $runBoth
    & $writeFiles $files @($recorded[1], $recorded[0])
    Expect 'runner pin with its patches in another order fails' $false $runBoth
    & $writeFiles $files @([ordered]@{ name = 'qemu-a.patch'; sha256 = ('b' * 64) }, $recorded[1])
    Expect 'runner pin built with another version of a patch fails' $false $runBoth
    & $writeFiles $files $null
    Expect 'runner pin without a patch record fails' $false $runBoth
    & $writePin @((& $build 'build-a'), (& $build 'build-b'))
    Expect 'local pin with matching patches passes' $true $runBoth
    & $writePin @((& $build 'build-a'), (& $build 'build-b')) @{ runner_pin = @{ patches = @($recorded[1]) } }
    Expect 'local pin with matching patches passes beside an old runner record' $true $runBoth

    # The real manifest pins the shipped helpers and firmware, and keeps the approved stripped SHA.
    foreach ($rel in 'bin/qemu-img.exe', 'bin/reims-vgpu-compile.exe', 'bin/libva.dll', 'bin/vaon12_drv_video.dll', 'share/kvmvapic.bin', 'share/efi-virtio.rom') {
        if ([string]$real.files.$rel -notmatch '^[0-9a-f]{64}$') { Write-Output "FAIL real manifest does not pin $rel"; $failures++ }
    }
    if (-not ($real.provenance -eq 'runner' -and @($real.source_runs).Count -ge 2) -and
        -not ($real.provenance -eq 'local' -and @($real.local_pin.builds).Count -ge 2 -and -not $real.source_runs)) { Write-Output 'FAIL real manifest provenance is not a runner pin with 2+ runs or a local pin with 2+ builds'; $failures++ }
    if ($real.stripped_sha256 -ne '2215cb106ad1df216d622b909b6aabb04207d581cdc37c4d99a819e072c89871') { Write-Output 'FAIL real manifest stripped_sha256 changed'; $failures++ }
    # FL1: the runner pin 45e34d4a records the patches it was built with, which lack reset-state and
    # UsbDk, so the gate refuses it with today's patch list: the release ships on the local re-pin.
    if ($real.provenance -eq 'runner') {
        $realDir = Split-Path -Parent $PSScriptRoot
        $why = try { & $gate -QemuExe $patched -Manifest (Join-Path $realDir 'qemu-manifest.json') -Sources (Join-Path $realDir 'patches\QEMU-SOURCES.txt') -PatchDir (Join-Path $realDir 'patches'); '' } catch { $_.Exception.Message }
        if ($why -notmatch 'patches') { Write-Output "FAIL real runner pin 45e34d4a is not refused for its patch list: '$why'"; $failures++ }
    }
} finally { Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue }
if ($failures) { Write-Output "qemu-gate-tests: $failures failure(s)"; exit 1 }
Write-Output 'qemu-gate-tests passed'
exit 0
