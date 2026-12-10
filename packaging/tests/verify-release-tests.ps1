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
    # A stand-in wsmac.exe that prints what the real one prints for --version.
    function New-FakeWsmac([string]$path, [string]$version) {
        Add-Type -OutputType ConsoleApplication -OutputAssembly $path -TypeDefinition `
            "public static class P { public static void Main() { System.Console.WriteLine(""WSMac version: $version""); } }"
    }
    $wsmacGood = Join-Path $tmp 'wsmac-good.exe'; New-FakeWsmac $wsmacGood $cmake
    $wsmacBad = Join-Path $tmp 'wsmac-bad.exe'; New-FakeWsmac $wsmacBad '9.9.9'

    # The real manifest, with the stripped pin and the files pinned to the fake QEMU below.
    $qemuExe = [byte[]](1, 2, 3, 4)
    $kvmvapic = [byte[]](5, 6)
    $sha = { param([byte[]]$b) ([Security.Cryptography.SHA256]::Create().ComputeHash($b) | ForEach-Object { $_.ToString('x2') }) -join '' }
    $m = Get-Content -LiteralPath (Join-Path $packaging 'qemu-manifest.json') -Raw | ConvertFrom-Json
    $m.stripped_sha256 = & $sha $qemuExe
    $m.files = [pscustomobject]@{ 'share/kvmvapic.bin' = (& $sha $kvmvapic); 'bin/qemu-img.exe' = ('0' * 64) }
    $manifest = Join-Path $tmp 'manifest.json'
    $m | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $manifest -Encoding ASCII
    $revs = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $packaging 'make-source-bundle.ps1') -Raw), "Rev = '([0-9a-f]{40})'") |
              ForEach-Object { $_.Groups[1].Value })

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
        foreach ($rel in @(Get-ReleaseNoticeFiles) + @('licenses/GPL-SOURCES.txt', 'licenses/edk2-licenses.txt')) { Write-File (Join-Path $pkg $rel) 'notice' }
        Write-File "$pkg\ui\app.js" 'const password = form.password.value; // id_ed25519 api-token -----BEGIN'
        & $Package $pkg

        $src = Join-Path $base "stage\WSMac-$v-gpl-sources"
        New-Item -ItemType Directory -Force -Path "$src\patches", "$src\archives" | Out-Null
        Get-BundlePatchFiles (Join-Path $packaging 'patches') $manifest | ForEach-Object { Copy-Item -LiteralPath $_ -Destination "$src\patches\" }
        foreach ($r in $revs) { Write-File "$src\archives\x-$r.tar.gz" 'archive' }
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
    function Expect([string]$name, [string]$dir, [string[]]$fails = @(), [string]$tag = "v$good", [string]$mustNotPrint = '', [string[]]$known = @()) {
        $ErrorActionPreference = 'Continue'
        # powershell -File drops an empty argument, so the pin list goes only when there is one.
        $extra = if ($known.Count) { @('-KnownKeySha256', ($known -join ',')) } else { @() }
        $text = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $packaging 'verify-release.ps1') `
            -Dir $dir -Tag $tag -Manifest $manifest @extra 2>&1 | Out-String
        $code = $LASTEXITCODE
        $failed = @([regex]::Matches($text, '(?m)^FAIL (\w+)') | ForEach-Object { $_.Groups[1].Value })
        $ok = (($failed | Sort-Object) -join ',') -eq (($fails | Sort-Object) -join ',') -and $code -eq [int][bool]$fails.Count
        if ($mustNotPrint -and $text.Contains($mustNotPrint)) { $ok = $false }
        if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name (exit $code)`n$text"; $script:failures++ }
    }

    Expect 'good release passes' (New-Release 'good')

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
    # A public key the package must carry (gnutls self-tests, reims-ctl's built-in LocalPolicy keys)
    # passes only when its whole block's SHA-256 (whitespace removed) is pinned; the key is never printed.
    $pub = "-----BEGIN PRIVATE KEY-----`n" + ('MIG2AgEAMBAGByqGSM49' * 3) + "`n-----END PRIVATE KEY-----"
    $pubSha = & $sha ([Text.Encoding]::ASCII.GetBytes(($pub -replace '\s', '')))
    Expect 'pinned public key block passes' (New-Release 'pub' -Package { param($p) Write-File "$p\bin\lib.dll" "x$pub`0y" }) -known $pubSha
    Expect 'unpinned key block fails' (New-Release 'pubno' -Package { param($p) Write-File "$p\bin\lib.dll" $pub }) @('secrets') -mustNotPrint 'MIG2AgEAMBAG'
    Expect 'unknown key next to a pinned one fails' (New-Release 'pubmix' -Package { param($p) Write-File "$p\bin\lib.dll" ($pub + "`n" + $pub.Replace('MIG2', 'MIG3')) }) @('secrets') -known $pubSha -mustNotPrint 'MIG3AgEAMBAG'
    Expect 'id_ed25519 file fails' (New-Release 'ssh' -Package { param($p) Write-File "$p\id_ed25519" 'k' }) @('secrets')
    Expect 'runtime\config fails' (New-Release 'cfg' -Package { param($p) Write-File "$p\runtime\config\api-token" 'k' }) @('secrets')
    Expect '.wsmacconfig fails' (New-Release 'wcfg' -Package { param($p) Write-File "$p\.wsmacconfig" 'k' }) @('secrets')
    Expect 'diagnostics file fails' (New-Release 'diag' -Package { param($p) Write-File "$p\WSM-diagnostics-20261209.txt" 'k' }) @('secrets')
    Expect 'secret in the source bundle fails' (New-Release 'srckey' -Bundle { param($s) Write-File "$s\patches\..\notes.txt" $token }) @('secrets')

    Expect 'deferred reset-state patch in the bundle fails' (New-Release 'reset' -Bundle { param($s) Write-File "$s\patches\qemu-whpx-win10-reset-state.patch" 'x' }) @('GPL')
    Expect 'missing Pascal patch fails' (New-Release 'pascal' -Bundle { param($s) Remove-Item -LiteralPath "$s\patches\metal2vulkan-pascal.patch" }) @('GPL')
    Expect 'missing reims-ctl patch fails' (New-Release 'rctl' -Bundle { param($s) Remove-Item -LiteralPath "$s\patches\reims-ctl-windows-arm64-tcg.patch" }) @('GPL')
    Expect 'SOURCES.txt without a pinned revision fails' (New-Release 'srcs' -Bundle { param($s) Write-File "$s\SOURCES.txt" 'nothing' }) @('GPL')
    Expect 'missing archive fails' (New-Release 'arch' -Bundle { param($s) Remove-Item -LiteralPath "$s\archives\x-$($revs[0]).tar.gz" }) @('GPL')

    Expect 'tag not matching CMakeLists.txt fails' (New-Release 'tagv' -v '9.9.9') @('version') -tag 'v9.9.9'
    Expect 'wsmac --version mismatch fails' (New-Release 'wver' -wsmac $wsmacBad) @('version')

    Expect 'missing third-party notices fails' (New-Release 'notice' -Package { param($p) Remove-Item -LiteralPath "$p\THIRD_PARTY_NOTICES.md" }) @('notices')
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
