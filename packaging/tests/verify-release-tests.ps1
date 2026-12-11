# verify-release.ps1 against fake release assets built in a fresh temp folder: a good set passes,
# each broken set fails the check it breaks. Nothing outside the temp folder is created or deleted.
$ErrorActionPreference = 'Stop'
$packaging = Split-Path -Parent $PSScriptRoot
$repo = Split-Path -Parent $packaging
. (Join-Path $packaging 'stage-utils.ps1')
Add-Type -AssemblyName System.IO.Compression.FileSystem
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('wsmac-verify-release-tests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
$failures = 0

$cmake = [regex]::Match((Get-Content -LiteralPath (Join-Path $repo 'CMakeLists.txt') -Raw), 'project\(WSMac VERSION ([0-9.]+)').Groups[1].Value
$good = "$cmake-alpha.99"

function Write-File([string]$path, [string]$text) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
    [IO.File]::WriteAllText($path, $text)
}

try {
    # A stand-in wsmac.exe with the ProductVersion the real one carries. verify-release.ps1 must
    # never run it (A2-7 L3): running it creates $ranMarker.
    $ranMarker = Join-Path $tmp 'fake-wsmac-ran'
    function New-FakeWsmac([string]$path, [string]$version) {
        Add-Type -OutputType ConsoleApplication -OutputAssembly $path -TypeDefinition `
            ("[assembly: System.Reflection.AssemblyInformationalVersion(""$version"")]`n" +
             "public static class P { public static void Main() { System.IO.File.WriteAllText(@""$ranMarker"", ""ran""); } }")
    }
    $wsmacGood = Join-Path $tmp 'wsmac-good.exe'; New-FakeWsmac $wsmacGood $good
    $wsmacBad = Join-Path $tmp 'wsmac-bad.exe'; New-FakeWsmac $wsmacBad '9.9.9'

    # The real manifest, with the stripped pin and the files pinned to the fake QEMU below.
    $qemuExe = [byte[]](1, 2, 3, 4)
    $kvmvapic = [byte[]](5, 6)
    $sha = { param([byte[]]$b) ([Security.Cryptography.SHA256]::Create().ComputeHash($b) | ForEach-Object { $_.ToString('x2') }) -join '' }
    $m = Get-Content -LiteralPath (Join-Path $packaging 'qemu-manifest.json') -Raw | ConvertFrom-Json
    $m.stripped_sha256 = & $sha $qemuExe
    $m.files = [pscustomobject]@{ 'share/kvmvapic.bin' = (& $sha $kvmvapic); 'bin/qemu-img.exe' = ('0' * 64) }
    # The fake pin is a runner pin: a real local pin's build records name the real QEMU, not this one.
    # It was built with the real pin's patches except the WHPX reset-state patch, so a bundle that
    # carries that patch must fail (security review FL1).
    $pinPatches = @(if ($m.provenance -eq 'local') { $m.local_pin.patches } else { $m.runner_pin.patches }) |
        Where-Object { $_.name -ne 'qemu-whpx-win10-reset-state.patch' }
    if ($m.provenance -eq 'local') { $m.provenance = 'runner'; $m.PSObject.Properties.Remove('local_pin'); $m | Add-Member source_runs @('1', '2') }
    $m | Add-Member -Force runner_pin ([pscustomobject]@{ patches = @($pinPatches) })
    $m.patches = @($pinPatches | ForEach-Object { $_.name })
    # verify-release.ps1 takes no override (A2-7 L1), so the tests run a copy of the packaging
    # folder whose qemu-manifest.json and release-key-pins.psd1 are the test ones.
    $copyRepo = Join-Path $tmp 'repo'
    $copy = Join-Path $copyRepo 'packaging'
    New-Item -ItemType Directory -Path $copy | Out-Null
    Copy-Item -LiteralPath (Join-Path $repo 'CMakeLists.txt') -Destination $copyRepo
    # The notices step compares LICENSES\third-party with the checkout's copy (L-802).
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSES') -Destination $copyRepo -Recurse
    foreach ($f in 'verify-release.ps1', 'stage-utils.ps1', 'qemu-gate.ps1', 'make-source-bundle.ps1', 'source-map.txt', 'patches') {
        Copy-Item -LiteralPath (Join-Path $packaging $f) -Destination $copy -Recurse
    }
    $manifest = Join-Path $copy 'qemu-manifest.json'
    $m | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $manifest -Encoding ASCII
    $pinsFile = Join-Path $copy 'release-key-pins.psd1'
    # The real pins file parses and holds the 11 pins, each bound to its file (L-811, A2-7 L2).
    $real = Import-PowerShellDataFile -LiteralPath (Join-Path $packaging 'release-key-pins.psd1')
    if ($real.Count -ne 2 -or @($real['cache\cargo\bin\reims-ctl.exe']).Count -ne 3 -or
        @($real['runtime\reims-ctl\qemu\current\bin\libgnutls-30.dll']).Count -ne 8) {
        Write-Host 'FAIL release-key-pins.psd1 does not hold the 3 reims-ctl.exe and 8 libgnutls-30.dll pins'; $failures++
    }
    $revs = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $packaging 'make-source-bundle.ps1') -Raw), "Rev = '([0-9a-f]{40})'") |
              ForEach-Object { $_.Groups[1].Value })
    # The fake archives all hold 'archive': the copy's make-source-bundle.ps1 pins that SHA-256 (A2-7 I3).
    $archiveText = 'archive'
    $copyBundle = Join-Path $copy 'make-source-bundle.ps1'
    [IO.File]::WriteAllText($copyBundle, ((Get-Content -LiteralPath $copyBundle -Raw) -replace "Sha256 = '[0-9a-f]{64}'", ("Sha256 = '" + (& $sha ([Text.Encoding]::ASCII.GetBytes($archiveText))) + "'")))
    # Two fake MSYS2 source packages, pinned in the copy's msys2-sources.lock (no -Msys2Lock, A2-7 L1).
    $srcPkgs = [ordered]@{ 'mingw-w64-aaa-1.0-1.src.tar.zst' = 'source a'; 'mingw-w64-bbb-2.0-1.src.tar.zst' = 'source b' }
    $msys2Lock = Join-Path $copy 'msys2-sources.lock'
    $lockLines = @('# fake') + @($srcPkgs.Keys | ForEach-Object { '{0}  {1}' -f (& $sha ([Text.Encoding]::ASCII.GetBytes($srcPkgs[$_]))), $_ })
    Set-Content -LiteralPath $msys2Lock -Value $lockLines -Encoding ASCII

    # Builds the four assets for version $v; $Package and $Bundle change the staged folders, $Assets
    # the asset folder after SHA256SUMS is written. Returns the asset folder.
    function New-Release([string]$name, [string]$v = $good, [string]$wsmac = $wsmacGood,
                         [scriptblock]$Package = {}, [scriptblock]$Bundle = {}, [scriptblock]$Assets = {}) {
        $base = Join-Path $tmp $name
        $pkg = Join-Path $base "stage\WSMac-$v-win64"
        $q = Join-Path $pkg 'runtime\reims-ctl\qemu\current'
        New-Item -ItemType Directory -Force -Path "$q\bin", "$q\share", "$pkg\bin" | Out-Null
        [IO.File]::WriteAllBytes("$q\bin\qemu-system-x86_64.exe", $qemuExe)
        [IO.File]::WriteAllBytes("$q\bin\qemu-img.exe", [byte[]](9))   # stripped after the gate: not pinned here
        [IO.File]::WriteAllBytes("$q\share\kvmvapic.bin", $kvmvapic)
        Copy-Item -LiteralPath $wsmac -Destination "$pkg\bin\wsmac.exe"
        foreach ($rel in @(Get-ReleaseNoticeFiles)) {
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent (Join-Path $pkg $rel)) | Out-Null
            Copy-Item -LiteralPath (Join-Path $repo $rel) -Destination (Join-Path $pkg $rel)
        }
        foreach ($rel in @('licenses/GPL-SOURCES.txt', 'licenses/edk2-licenses.txt')) { Write-File (Join-Path $pkg $rel) 'notice' }
        Write-File "$pkg\ui\app.js" 'const password = form.password.value; // id_ed25519 api-token -----BEGIN'
        & $Package $pkg

        $src = Join-Path $base "stage\WSMac-$v-gpl-sources"
        New-Item -ItemType Directory -Force -Path "$src\patches", "$src\archives" | Out-Null
        Get-BundlePatchFiles (Join-Path $packaging 'patches') $manifest | ForEach-Object { Copy-Item -LiteralPath $_ -Destination "$src\patches\" }
        foreach ($r in $revs) { Write-File "$src\archives\x-$r.tar.gz" $archiveText }
        foreach ($n in $srcPkgs.Keys) { Write-File "$src\msys2-sources\$n" $srcPkgs[$n] }
        Copy-Item -LiteralPath (Join-Path $packaging 'source-map.txt') -Destination $src
        Write-File "$src\SOURCES.txt" ($revs -join "`r`n")
        & $Bundle $src

        $out = Join-Path $base 'assets'
        New-Item -ItemType Directory -Path $out | Out-Null
        [IO.Compression.ZipFile]::CreateFromDirectory($pkg, "$out\WSMac-$v-win64.zip", 'Optimal', $true)
        [IO.Compression.ZipFile]::CreateFromDirectory($src, "$out\WSMac-$v-gpl-sources.zip", 'Optimal', $true)
        Write-File "$out\WSMac-Setup-$v.exe" 'installer'
        $lines = foreach ($f in "WSMac-$v-win64.zip", "WSMac-Setup-$v.exe", "WSMac-$v-gpl-sources.zip") {
            '{0}  {1}' -f (Get-FileHash -LiteralPath "$out\$f" -Algorithm SHA256).Hash.ToLowerInvariant(), $f
        }
        Set-Content -LiteralPath "$out\SHA256SUMS-$v.txt" -Value $lines -Encoding ASCII
        & $Assets $out
        $out
    }

    # $fails: the check names (FAIL line prefixes) that must fail; none means every check passes.
    function Expect([string]$name, [string]$dir, [string[]]$fails = @(), [string]$tag = "v$good", [string]$mustNotPrint = '', [string[]]$known = @(), [string]$pinFile = 'bin\lib.dll') {
        $ErrorActionPreference = 'Continue'
        Set-Content -LiteralPath $pinsFile -Encoding ASCII -Value ("@{ '$pinFile' = @(" + (($known | ForEach-Object { "'$_'" }) -join ', ') + ') }')
        $text = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $copy 'verify-release.ps1') `
            -Dir $dir -Tag $tag 2>&1 | Out-String
        $code = $LASTEXITCODE
        $failed = @([regex]::Matches($text, '(?m)^FAIL (\w+)') | ForEach-Object { $_.Groups[1].Value })
        $ok = (($failed | Sort-Object) -join ',') -eq (($fails | Sort-Object) -join ',') -and $code -eq [int][bool]$fails.Count
        if ($mustNotPrint -and $text.Contains($mustNotPrint)) { $ok = $false }
        if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name (exit $code)`n$text"; $script:failures++ }
    }

    $goodDir = New-Release 'good'
    Expect 'good release passes' $goodDir
    # A2-7 L1: the old test overrides are gone, so a run with one never passes.
    foreach ($o in @('-Manifest', $manifest), @('-KnownKeySha256', ('0' * 64)), @('-Msys2Lock', $msys2Lock)) {
        & { $ErrorActionPreference = 'Continue'
            $null = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $copy 'verify-release.ps1') -Dir $goodDir -Tag "v$good" @o 2>&1 }
        if ($LASTEXITCODE -eq 0) { Write-Host "FAIL override $($o[0]) is accepted"; $failures++ } else { Write-Host "PASS override $($o[0]) is refused" }
    }

    Expect 'checksum mismatch fails' (New-Release 'sum' -Assets { param($o) Add-Content -LiteralPath "$o\WSMac-Setup-$good.exe" 'x' }) @('checksums')
    Expect 'unlisted asset fails' (New-Release 'extra' -Assets { param($o) Write-File "$o\notes.txt" 'x' }) @('checksums')
    Expect 'missing SHA256SUMS fails' (New-Release 'nosums' -Assets { param($o) Remove-Item -LiteralPath "$o\SHA256SUMS-$good.txt" }) @('checksums')

    Expect 'unpinned QEMU fails the gate' (New-Release 'qemu' -Package { param($p) [IO.File]::WriteAllBytes("$p\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe", [byte[]](9, 9)) }) @('package')
    Expect 'unpinned QEMU file fails' (New-Release 'qfile' -Package { param($p) Write-File "$p\runtime\reims-ctl\qemu\current\share\extra.rom" 'x' }) @('package')
    Expect 'changed QEMU firmware fails' (New-Release 'qfw' -Package { param($p) Write-File "$p\runtime\reims-ctl\qemu\current\share\kvmvapic.bin" 'x' }) @('package')

    $token = 'ghp_' + ('A1b2C3d4E5' * 4).Substring(0, 36)
    Expect 'GitHub token fails, value not printed' (New-Release 'ghp' -Package { param($p) Write-File "$p\ui\cfg.js" "t='$token'" }) @('secrets') -mustNotPrint $token
    $pat = 'github_pat_' + ('Zz9_' * 10)
    Expect 'fine-grained token fails, value not printed' (New-Release 'pat' -Package { param($p) Write-File "$p\ui\cfg.js" $pat }) @('secrets') -mustNotPrint $pat
    $key = "-----BEGIN OPENSSH PRIVATE KEY-----`n" + ('b3BlbnNzaC1rZXktdjEAAAAA' * 3)
    Expect 'private key block fails' (New-Release 'key' -Package { param($p) Write-File "$p\src\k.txt" $key }) @('secrets') -mustNotPrint 'b3BlbnNzaC1rZXktdjEA'
    # A published private key the package must carry (gnutls self-tests, reims-ctl's built-in LocalPolicy keys)
    # passes only when its whole block's SHA-256 (whitespace removed) is pinned; the key is never printed.
    $pub = "-----BEGIN PRIVATE KEY-----`n" + ('MIG2AgEAMBAGByqGSM49' * 3) + "`n-----END PRIVATE KEY-----"
    $pubSha = & $sha ([Text.Encoding]::ASCII.GetBytes(($pub -replace '\s', '')))
    Expect 'pinned published key block passes' (New-Release 'pub' -Package { param($p) Write-File "$p\bin\lib.dll" "x$pub`0y" }) -known $pubSha
    Expect 'unpinned key block fails' (New-Release 'pubno' -Package { param($p) Write-File "$p\bin\lib.dll" $pub }) @('secrets') -mustNotPrint 'MIG2AgEAMBAG'
    Expect 'pinned key block in another file fails' (New-Release 'pubmove' -Package { param($p) Write-File "$p\bin\other.dll" $pub }) @('secrets') -known $pubSha -mustNotPrint 'MIG2AgEAMBAG'
    Expect 'pinned key block passes at its package path' (New-Release 'pubsub' -Package { param($p) Write-File "$p\runtime\x\lib.dll" $pub }) -known $pubSha -pinFile 'runtime\x\lib.dll'
    Expect 'unknown key next to a pinned one fails' (New-Release 'pubmix' -Package { param($p) Write-File "$p\bin\lib.dll" ($pub + "`n" + $pub.Replace('MIG2', 'MIG3')) }) @('secrets') -known $pubSha -mustNotPrint 'MIG3AgEAMBAG'
    # A2-7 I1: UTF-16LE text at either byte alignment, encrypted PEM keys and PuTTY keys.
    $u16 = { param([string]$s, [int]$pad) ,[byte[]]((@(0) * $pad) + [Text.Encoding]::Unicode.GetBytes($s)) }
    Expect 'UTF-16LE token fails, value not printed' (New-Release 'u16' -Package { param($p) [IO.File]::WriteAllBytes("$p\bin\res.dll", (& $u16 "t=$token" 0)) }) @('secrets') -mustNotPrint $token
    Expect 'UTF-16LE token at an odd offset fails' (New-Release 'u16odd' -Package { param($p) [IO.File]::WriteAllBytes("$p\bin\res.dll", (& $u16 "t=$token" 1)) }) @('secrets')
    Expect 'UTF-16LE key block fails' (New-Release 'u16key' -Package { param($p) [IO.File]::WriteAllBytes("$p\bin\lib.dll", (& $u16 $pub 0)) }) @('secrets')
    Expect 'pinned UTF-16LE key block passes' (New-Release 'u16pin' -Package { param($p) [IO.File]::WriteAllBytes("$p\bin\lib.dll", (& $u16 $pub 0)) }) -known $pubSha
    $body = 'MIIFHzBJBgkqhkiG9w0BBQ0wPDAbBgkqhkiG9w0BBQwwDgQI' * 2
    Expect 'ENCRYPTED PRIVATE KEY block fails' (New-Release 'p8enc' -Package { param($p) Write-File "$p\k.pem" "-----BEGIN ENCRYPTED PRIVATE KEY-----`n$body`n" }) @('secrets') -mustNotPrint 'MIIFHzBJBgkq'
    $legacy = "-----BEGIN RSA PRIVATE KEY-----`r`nProc-Type: 4,ENCRYPTED`r`nDEK-Info: AES-128-CBC,0123456789ABCDEF0123456789ABCDEF`r`n`r`n$body`r`n"
    Expect 'Proc-Type: 4,ENCRYPTED key fails' (New-Release 'pemenc' -Package { param($p) Write-File "$p\k.pem" $legacy }) @('secrets') -mustNotPrint 'MIIFHzBJBgkq'
    Expect 'PuTTY key fails' (New-Release 'ppk' -Package { param($p) Write-File "$p\ui\k.txt" "PuTTY-User-Key-File-3: ssh-ed25519`nEncryption: none" }) @('secrets')
    Expect '.ppk file fails' (New-Release 'ppkname' -Package { param($p) Write-File "$p\deploy.ppk" 'k' }) @('secrets')
    Expect 'id_ed25519 file fails' (New-Release 'ssh' -Package { param($p) Write-File "$p\id_ed25519" 'k' }) @('secrets')
    Expect 'runtime\config fails' (New-Release 'cfg' -Package { param($p) Write-File "$p\runtime\config\api-token" 'k' }) @('secrets')
    Expect '.wsmacconfig fails' (New-Release 'wcfg' -Package { param($p) Write-File "$p\.wsmacconfig" 'k' }) @('secrets')
    Expect 'diagnostics file fails' (New-Release 'diag' -Package { param($p) Write-File "$p\WSM-diagnostics-20261209.txt" 'k' }) @('secrets')
    Expect 'secret in the source bundle fails' (New-Release 'srckey' -Bundle { param($s) Write-File "$s\patches\..\notes.txt" $token }) @('secrets')

    # The fake pin was built without the reset-state patch (see the manifest above, FL1).
    Expect 'reset-state patch the pin lacks in the bundle fails' (New-Release 'reset' -Bundle { param($s) Copy-Item -LiteralPath (Join-Path $packaging 'patches\qemu-whpx-win10-reset-state.patch') -Destination "$s\patches\" }) @('GPL')
    Expect 'missing Pascal patch fails' (New-Release 'pascal' -Bundle { param($s) Remove-Item -LiteralPath "$s\patches\metal2vulkan-pascal.patch" }) @('GPL')
    Expect 'missing reims-ctl patch fails' (New-Release 'rctl' -Bundle { param($s) Remove-Item -LiteralPath "$s\patches\reims-ctl-windows-arm64-tcg.patch" }) @('GPL')
    Expect 'SOURCES.txt without a pinned revision fails' (New-Release 'srcs' -Bundle { param($s) Write-File "$s\SOURCES.txt" 'nothing' }) @('GPL')
    Expect 'missing archive fails' (New-Release 'arch' -Bundle { param($s) Remove-Item -LiteralPath "$s\archives\x-$($revs[0]).tar.gz" }) @('GPL')
    Expect 'changed archive fails' (New-Release 'archx' -Bundle { param($s) Write-File "$s\archives\x-$($revs[5]).tar.gz" 'truncated' }) @('GPL')
    Expect 'missing firmware archive (seabios) fails' (New-Release 'archfw' -Bundle { param($s) Remove-Item -LiteralPath "$s\archives\x-$($revs[4]).tar.gz" }) @('GPL')
    Expect 'missing MSYS2 source package fails' (New-Release 'msys' -Bundle { param($s) Remove-Item -LiteralPath "$s\msys2-sources\mingw-w64-aaa-1.0-1.src.tar.zst" }) @('GPL')
    Expect 'changed MSYS2 source package fails' (New-Release 'msysx' -Bundle { param($s) Write-File "$s\msys2-sources\mingw-w64-bbb-2.0-1.src.tar.zst" 'other' }) @('GPL')
    Expect 'unpinned MSYS2 source package fails' (New-Release 'msyse' -Bundle { param($s) Write-File "$s\msys2-sources\mingw-w64-ccc-1-1.src.tar.zst" 'x' }) @('GPL')
    Expect 'missing source-map.txt fails' (New-Release 'smap' -Bundle { param($s) Remove-Item -LiteralPath "$s\source-map.txt" }) @('GPL')
    Expect 'changed source-map.txt fails' (New-Release 'smapx' -Bundle { param($s) Add-Content -LiteralPath "$s\source-map.txt" 'bin/x.dll | x | MIT | notice' }) @('GPL')

    Expect 'tag not matching CMakeLists.txt fails' (New-Release 'tagv' -v '9.9.9') @('version') -tag 'v9.9.9'
    Expect 'wsmac.exe ProductVersion mismatch fails' (New-Release 'wver' -wsmac $wsmacBad) @('version')
    # The build carries the full tag version (WSM_VERSION_LABEL); the bare CMake number is a build without it.
    $wsmacNum = Join-Path $tmp 'wsmac-num.exe'; New-FakeWsmac $wsmacNum $cmake
    Expect 'wsmac.exe ProductVersion without the tag suffix fails' (New-Release 'wnum' -wsmac $wsmacNum) @('version')
    $wsmacOther = Join-Path $tmp 'wsmac-other.exe'; New-FakeWsmac $wsmacOther "$cmake-alpha.98"
    Expect 'wsmac.exe ProductVersion of another pre-release fails' (New-Release 'wother' -wsmac $wsmacOther) @('version')
    $noVer = Join-Path $tmp 'wsmac-nover.exe'; New-FakeWsmac $noVer ''
    Expect 'wsmac.exe without ProductVersion fails' (New-Release 'wnover' -wsmac $noVer) @('version')
    if (Test-Path -LiteralPath $ranMarker) { Write-Host 'FAIL verify-release.ps1 ran the downloaded wsmac.exe'; $failures++ }
    else { Write-Host 'PASS the downloaded wsmac.exe is never run' }

    Expect 'missing third-party notices fails' (New-Release 'notice' -Package { param($p) Remove-Item -LiteralPath "$p\THIRD_PARTY_NOTICES.md" }) @('notices')
    Expect 'missing DLL licence text fails' (New-Release 'dlllic' -Package { param($p) Remove-Item -LiteralPath "$p\LICENSES\third-party\qemu-libs\glib2\COPYING" }) @('notices')
    Expect 'missing firmware licence text fails' (New-Release 'fwlic' -Package { param($p) Remove-Item -LiteralPath "$p\LICENSES\third-party\firmware\seabios\COPYING.LESSER" }) @('notices')
    Expect 'changed licence text fails' (New-Release 'liclic' -Package { param($p) Set-Content -LiteralPath "$p\LICENSES\third-party\qemu-libs\zlib\LICENSE" 'x' }) @('notices')
    Expect 'missing LGPL-2.1 text fails' (New-Release 'lgpl21' -Package { param($p) Remove-Item -LiteralPath "$p\LICENSES\third-party\LGPL-2.1.txt" }) @('notices')
    Expect 'missing GPL-SOURCES.txt fails' (New-Release 'gplsrc' -Package { param($p) Remove-Item -LiteralPath "$p\licenses\GPL-SOURCES.txt" }) @('notices')
}
catch {
    Write-Host "FAIL unexpected error: $($_.Exception.Message)"
    $failures++
}
finally {
    Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
}

if ($failures) { Write-Host "$failures verify-release check(s) failed"; exit 1 }
Write-Host 'All verify-release checks passed'
exit 0
