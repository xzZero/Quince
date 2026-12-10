# Checks a downloaded release draft before the owner publishes it (docs/release/alpha-checklist.md,
# the agent items: checksums, QEMU gate, secrets, GPL source bundle, version, notices).
#
#   gh release download v<version> -R xzZero/WSMac -D <empty folder>
#   powershell -NoProfile -ExecutionPolicy Bypass -File packaging\verify-release.ps1 -Dir <folder> -Tag v<version>
#
# Run it from a checkout of the release commit: the QEMU manifest, patch set and notice list come
# from this repository. Each check prints PASS or FAIL with its reasons; any FAIL exits 1.
# Everything is unpacked into a fresh temp folder that is deleted at the end. Nothing is installed.
# Secret findings name the file and the pattern, never the matched text.
# -Manifest is for the tests (a QEMU manifest with a fake pin); releases use the default.
# -KnownKeySha256 is for the tests too: comma-separated extra key-block pins (see $knownKeys).
param(
    [Parameter(Mandatory = $true)][string]$Dir,
    [Parameter(Mandatory = $true)][string]$Tag,
    [string]$Manifest,
    [string]$KnownKeySha256 = ''
)
$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 leaves $PSScriptRoot empty in param defaults under -File.
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
if (-not $Manifest) { $Manifest = Join-Path $here 'qemu-manifest.json' }
. (Join-Path $here 'stage-utils.ps1')
Add-Type -AssemblyName System.IO.Compression.FileSystem

$script:failed = 0
# Runs one check. Every string $body outputs is a problem; an exception is one too.
function Step([string]$name, [scriptblock]$body) {
    $problems = @(try { & $body } catch { "error: $($_.Exception.Message)" })
    if ($problems.Count) {
        $script:failed++
        Write-Host "FAIL $name"
        $problems | ForEach-Object { Write-Host "     $_" }
    } else { Write-Host "PASS $name" }
}

$v = $Tag -replace '^v', ''
if ($Tag -notmatch '^v' -or $v -notmatch '^[0-9A-Za-z][0-9A-Za-z._-]*$') { Write-Host "FAIL tag '$Tag' is not v<version>"; exit 1 }
if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { Write-Host "FAIL no asset folder $Dir"; exit 1 }
$Dir = (Resolve-Path -LiteralPath $Dir).Path
$zipName = "WSMac-$v-win64.zip"; $setupName = "WSMac-Setup-$v.exe"; $srcName = "WSMac-$v-gpl-sources.zip"
$sumsName = "SHA256SUMS-$v.txt"
$assets = @($zipName, $setupName, $srcName)
$work = Join-Path ([IO.Path]::GetTempPath()) ('wsmac-verify-release-' + [guid]::NewGuid().ToString('N'))
$pkg = Join-Path $work "pkg\WSMac-$v-win64"
$bundle = Join-Path $work "src\WSMac-$v-gpl-sources"
New-Item -ItemType Directory -Path $work | Out-Null

try {
    Step "checksums: $sumsName lists exactly the three assets and each matches" {
        $sums = Join-Path $Dir $sumsName
        if (-not (Test-Path -LiteralPath $sums -PathType Leaf)) { return "missing $sumsName" }
        $listed = @{}
        foreach ($line in Get-Content -LiteralPath $sums) {
            if (-not $line.Trim()) { continue }
            if ($line -notmatch '^([0-9a-fA-F]{64}) [ *]([^\\/:*?"<>|]+)$') { "malformed line: $line"; continue }
            $listed[$Matches[2]] = $Matches[1].ToUpperInvariant()
        }
        foreach ($n in $assets) { if (-not $listed.ContainsKey($n)) { "$n is not listed" } }
        foreach ($n in $listed.Keys) {
            if ($assets -notcontains $n) { "$n is listed but is not a release asset" }
            $p = Join-Path $Dir $n
            if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { "$n is listed but missing"; continue }
            $got = (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash
            if ($got -ne $listed[$n]) { "$n has SHA-256 $got, $sumsName says $($listed[$n])" }
        }
        foreach ($f in Get-ChildItem -LiteralPath $Dir -Force) {
            if ($f.Name -ne $sumsName -and -not $listed.ContainsKey($f.Name)) { "unlisted asset: $($f.Name)" }
        }
    }

    Step "package: $zipName expands and its QEMU passes the ship gate" {
        $zip = Join-Path $Dir $zipName
        if (-not (Test-Path -LiteralPath $zip -PathType Leaf)) { return "missing $zipName" }
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, (Join-Path $work 'pkg'))
        if (-not (Test-Path -LiteralPath $pkg -PathType Container)) { return "$zipName has no WSMac-$v-win64 folder" }
        $qemu = Join-Path $pkg 'runtime\reims-ctl\qemu\current'
        # The stripped qemu-system-x86_64.exe against stripped_sha256 (throws on a mismatch).
        & (Join-Path $here 'qemu-gate.ps1') -QemuExe (Join-Path $qemu 'bin\qemu-system-x86_64.exe') -Manifest $Manifest
        # Every other QEMU file as qemu-gate.ps1 -QemuDir checks it, except bin\*.exe: build-release.ps1
        # strips those after that gate, so their pinned pre-strip SHA-256 no longer applies.
        $pinned = @{}
        foreach ($p in (Get-Content -LiteralPath $Manifest -Raw | ConvertFrom-Json).files.PSObject.Properties) {
            if ($p.Name -notlike 'bin/*.exe') { $pinned[$p.Name] = ([string]$p.Value).ToUpperInvariant() }
        }
        foreach ($f in Get-ChildItem -LiteralPath $qemu -Recurse -File -Force) {
            $rel = $f.FullName.Substring($qemu.Length + 1).Replace('\', '/')
            if ($rel -like 'bin/*.exe') { continue }
            if (-not $pinned.ContainsKey($rel)) { "QEMU file $rel is not pinned in qemu-manifest.json"; continue }
            if ((Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash -ne $pinned[$rel]) { "QEMU file $rel is not the pinned build" }
            $pinned.Remove($rel)
        }
        foreach ($k in $pinned.Keys) { "pinned QEMU file is missing: $k" }
    }

    # The installer packs the same stage as the zip; it is unpacked only by a tool already on PATH.
    $innoextract = Get-Command innoextract -ErrorAction SilentlyContinue
    if ($innoextract) {
        Step "installer: $setupName unpacks with innoextract" {
            $setup = Join-Path $Dir $setupName
            if (-not (Test-Path -LiteralPath $setup -PathType Leaf)) { return "missing $setupName" }
            & $innoextract.Source --silent --output-dir (Join-Path $work 'setup') $setup | Out-Null
            if ($LASTEXITCODE -ne 0) { "innoextract failed with exit code $LASTEXITCODE" }
        }
    } else {
        Write-Host "SKIP installer: innoextract is not on PATH, so $setupName is not unpacked or scanned (the zip holds the same stage)"
    }

    Step "GPL source bundle: $srcName holds the pinned archives, SOURCES.txt and exactly the built patches" {
        $zip = Join-Path $Dir $srcName
        if (-not (Test-Path -LiteralPath $zip -PathType Leaf)) { return "missing $srcName" }
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, (Join-Path $work 'src'))
        if (-not (Test-Path -LiteralPath $bundle -PathType Container)) { return "$srcName has no WSMac-$v-gpl-sources folder" }
        # The bundle takes what Get-BundlePatchFiles names (make-source-bundle.ps1), no more, no less.
        $want = @(Get-BundlePatchFiles (Join-Path $here 'patches') $Manifest | ForEach-Object { Split-Path -Leaf $_ })
        $have = @(Get-ChildItem -LiteralPath (Join-Path $bundle 'patches') -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
        foreach ($n in $want) { if ($have -notcontains $n) { "patches\$n is missing" } }
        foreach ($n in $have) { if ($want -notcontains $n) { "patches\$n is not part of the shipped build" } }
        # The four revisions pinned in make-source-bundle.ps1: named in SOURCES.txt, archived under archives\.
        $revs = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $here 'make-source-bundle.ps1') -Raw), "Rev = '([0-9a-f]{40})'") |
                  ForEach-Object { $_.Groups[1].Value })
        if ($revs.Count -ne 4) { return "expected 4 pinned revisions in make-source-bundle.ps1, found $($revs.Count)" }
        $sources = Join-Path $bundle 'SOURCES.txt'
        $text = ''
        if (Test-Path -LiteralPath $sources -PathType Leaf) { $text = Get-Content -LiteralPath $sources -Raw } else { 'no SOURCES.txt' }
        $archives = @(Get-ChildItem -LiteralPath (Join-Path $bundle 'archives') -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
        foreach ($r in $revs) {
            if ($text -and -not $text.Contains($r)) { "SOURCES.txt does not name $r" }
            if (@($archives | Where-Object { $_ -like "*-$r.tar.gz" }).Count -ne 1) { "archives\ has no archive of $r" }
        }
        if ($archives.Count -ne $revs.Count) { "archives\ holds $($archives.Count) files, expected $($revs.Count)" }
    }

    Step 'secrets: no keys, tokens, passwords or build-machine data in the unpacked assets' {
        if (-not (Test-Path -LiteralPath $pkg)) { 'the package was not unpacked (see above)' }
        # File and folder names: what a build machine's data root holds. Content would be too noisy
        # for these (the UI and guest scripts handle passwords and ssh keys by name).
        $badNames = @('id_ed25519*', 'id_rsa*', 'password', 'api-token', '.wsmacconfig', 'apps.json', 'runtime-ready.json',
                      'license-acceptance.json', 'recent-apps.txt', 'root.txt', '*diagnostics-*.txt', '*.qcow2', '*.img', '*.dmg')
        $badPath = '\\(runtime\\config|webview2|EBWebView|vms|installers|base|snapshots)(\\|$)'
        # Content: secrets in a form that cannot be legitimate in a package. A PEM header alone is
        # in the TLS DLLs, so a key block needs its base64 body.
        $badText = [ordered]@{
            'ghp_/gho_/ghs_/ghu_/ghr_ GitHub token' = 'gh[pousr]_[A-Za-z0-9]{36}'
            'github_pat_ GitHub token' = 'github_pat_[A-Za-z0-9_]{22,}'
        }
        $keyHead = '-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----\s+[A-Za-z0-9+/=]{40}'
        $keyBlock = $keyHead + '[A-Za-z0-9+/=\s]*?-----END [A-Z0-9 ]*PRIVATE KEY-----'
        # Public keys that upstream binaries embed on purpose (owner decision 2026-12-09, L-811),
        # pinned by the SHA-256 of the whole block with whitespace removed. Any other key block, or
        # one without its END line, fails.
        $knownKeys = @(
            # reims-ctl.exe: reims-vgpu 3731afd crates/reims-restore/keys/project-root.key,
            # project-intermediate.key and project-leaf.key, the LocalPolicy keys anchors.rs builds
            # into every VM (public by design).
            '82c6a4ba76b41dd95bdae7276880ef75fc229d6d27df2e79276a0f1263400afe',
            '6e776caca06a07c2b32ef4071652e0991acf138eb57b14415dc8b549ae6a535e',
            '17414d02effa5cc730b752a57cfe74efbc6fea332d8a5814eedfe40b8e4f2d2d',
            # libgnutls-30.dll: the gnutls 3.8.14 lib/crypto-selftests-pk.c test keys.
            'c3459defde59823bfe13d6edb7f2d776775dc0489de98ca9c4322f948e278730',
            '05d6b9b8355fb9d7e8d6f4f49fa5aab89b23b63e9442f15da8be7894fac07f4b',
            'ea71262809fc57fca49da9608b04e834c1fefb1741262d382aa996b43da86853',
            '795e587670696549d1291e624987ae3a8aa224cd8182b853c3469e751f59afa0',
            'ab992f3966bc6b664d19b9638b88af9b213d4f4be61cd6657de49eff32108c24',
            '66aefba13ce815a6ff26663773b4fdce1faff87be51daa28930b31a63645de8c',
            '7d1af1e9fa2e1dc983e22c66894ef86c21e3e2ce4f8f7660401da96ef3596fcf',
            '003cc63927b31514f9365c3d8d8b279d2fa287617eccdf5eb7f499521c95cc67'
        ) + @($KnownKeySha256 -split ',' | Where-Object { $_ })
        $sha256 = [Security.Cryptography.SHA256]::Create()
        $latin1 = [Text.Encoding]::GetEncoding(28591)   # one char per byte, so binaries scan too
        foreach ($item in Get-ChildItem -LiteralPath $work -Recurse -Force) {
            $rel = $item.FullName.Substring($work.Length + 1)
            if ($rel -match $badPath) { "${rel}: build-machine data folder" }
            foreach ($n in $badNames) { if ($item.Name -like $n) { "${rel}: name matches $n" } }
            if ($item.PSIsContainer) { continue }
            # shortcut: the pinned upstream archives are gzip, so a text scan sees nothing; their names
            # are checked above and make-source-bundle.ps1 checks their SHA-256 when it builds the bundle.
            if ($rel -like 'src\*\archives\*.tar.gz') { continue }
            $text = $latin1.GetString([IO.File]::ReadAllBytes($item.FullName))
            foreach ($k in $badText.Keys) { if ($text -match $badText[$k]) { "${rel}: contains a $k" } }
            # Every key head must sit in a pinned block; the message never shows the key.
            $heads = [regex]::Matches($text, $keyHead).Count
            if ($heads) {
                $pinned = @([regex]::Matches($text, $keyBlock) | Where-Object {
                    $h = ($sha256.ComputeHash($latin1.GetBytes(($_.Value -replace '\s', ''))) | ForEach-Object { $_.ToString('x2') }) -join ''
                    $knownKeys -contains $h }).Count
                if ($heads -gt $pinned) { "${rel}: contains a BEGIN ... PRIVATE KEY block" }
            }
        }
    }

    Step "version: $v matches CMakeLists.txt and bin\wsmac.exe --version" {
        $cmake = [regex]::Match((Get-Content -LiteralPath (Join-Path $repo 'CMakeLists.txt') -Raw), 'project\(WSMac VERSION ([0-9.]+)').Groups[1].Value
        # The rule release.yml applies to the tag.
        if ($v -ne $cmake -and -not $v.StartsWith("$cmake-")) { "tag version $v does not start with the CMakeLists.txt version $cmake" }
        $wsmac = Join-Path $pkg 'bin\wsmac.exe'
        if (-not (Test-Path -LiteralPath $wsmac -PathType Leaf)) { return 'no bin\wsmac.exe in the package' }
        # Only --version. WSMAC_ROOT points at an empty temp folder so it never reads this PC's API
        # token; it still asks 127.0.0.1:17521/api/health, best effort, and prints "wsmacd:" if one answers.
        $psi = New-Object Diagnostics.ProcessStartInfo $wsmac, '--version'
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.CreateNoWindow = $true
        $psi.EnvironmentVariables['WSMAC_ROOT'] = Join-Path $work 'no-root'
        $p = [Diagnostics.Process]::Start($psi)
        $out = $p.StandardOutput.ReadToEndAsync()
        if (-not $p.WaitForExit(15000)) { $p.Kill(); return 'wsmac --version did not exit within 15 s' }
        if ($p.ExitCode -ne 0) { "wsmac --version exited with $($p.ExitCode)" }
        $m = [regex]::Match($out.Result, '(?m)^WSMac version: (\S+)')
        if (-not $m.Success) { 'wsmac --version printed no "WSMac version:" line' }
        elseif ($v -ne $m.Groups[1].Value -and -not $v.StartsWith("$($m.Groups[1].Value)-")) { "wsmac --version reports $($m.Groups[1].Value), the tag is $v" }
    }

    Step 'notices: licences and third-party notices are in the package' {
        if (-not (Test-Path -LiteralPath $pkg)) { return 'the package was not unpacked (see above)' }
        foreach ($rel in @(Get-ReleaseNoticeFiles) + @('licenses/GPL-SOURCES.txt', 'licenses/edk2-licenses.txt')) {
            if (-not (Test-Path -LiteralPath (Join-Path $pkg $rel) -PathType Leaf)) { "missing $rel" }
        }
    }
    Write-Host 'NOTE docs/LEGAL.md is not shipped in the package; its owner sign-off is a separate checklist item.'
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}

if ($script:failed) { Write-Host "$($script:failed) check(s) failed"; exit 1 }
Write-Host 'All release checks passed'
exit 0
