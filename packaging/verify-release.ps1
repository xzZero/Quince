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
# There is no override parameter: the pins are always the files next to this script
# (qemu-manifest.json, release-key-pins.psd1, msys2-sources.lock), so a pass is always a real
# verification. The tests run a copy of the packaging folder that holds their own pin files (A2-7 L1).
param(
    [Parameter(Mandatory = $true)][string]$Dir,
    [Parameter(Mandatory = $true)][string]$Tag
)
$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 leaves $PSScriptRoot empty in param defaults under -File.
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
$Manifest = Join-Path $here 'qemu-manifest.json'
$Msys2Lock = Join-Path $here 'msys2-sources.lock'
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

    Step "GPL source bundle: $srcName holds the pinned archives, the MSYS2 source packages, source-map.txt, SOURCES.txt and exactly the built patches" {
        $zip = Join-Path $Dir $srcName
        if (-not (Test-Path -LiteralPath $zip -PathType Leaf)) { return "missing $srcName" }
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, (Join-Path $work 'src'))
        if (-not (Test-Path -LiteralPath $bundle -PathType Container)) { return "$srcName has no WSMac-$v-gpl-sources folder" }
        # The bundle takes what Get-BundlePatchFiles names (make-source-bundle.ps1), no more, no less.
        $want = @(Get-BundlePatchFiles (Join-Path $here 'patches') $Manifest | ForEach-Object { Split-Path -Leaf $_ })
        $have = @(Get-ChildItem -LiteralPath (Join-Path $bundle 'patches') -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
        foreach ($n in $want) { if ($have -notcontains $n) { "patches\$n is missing" } }
        foreach ($n in $have) { if ($want -notcontains $n) { "patches\$n is not part of the shipped build" } }
        # The nine revisions pinned in make-source-bundle.ps1 (QEMU, reims-vgpu, metal2vulkan, reims-util
        # and the firmware sources seabios, ipxe, qboot, edk2, openssl; L-802): named in SOURCES.txt,
        # archived under archives\ with the SHA-256 pinned next to each Rev (A2-7 I3).
        $pinsRaw = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $here 'make-source-bundle.ps1') -Raw), "Rev = '([0-9a-f]{40})'\s+Sha256 = '([0-9a-f]{64})'"))
        $revs = @($pinsRaw | ForEach-Object { $_.Groups[1].Value })
        $revSha = @{}; foreach ($m in $pinsRaw) { $revSha[$m.Groups[1].Value] = $m.Groups[2].Value }
        if ($revs.Count -ne 9) { return "expected 9 pinned revisions with SHA-256 in make-source-bundle.ps1, found $($revs.Count)" }
        # The MSYS2 source packages of msys2-sources.lock, exactly, each with its pinned SHA-256.
        $msys2 = @(Get-Msys2SourcePins $Msys2Lock)
        $srcDir = Join-Path $bundle 'msys2-sources'
        $haveSrc = @(Get-ChildItem -LiteralPath $srcDir -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
        foreach ($p in $msys2) {
            $f = Join-Path $srcDir $p.File
            if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { "msys2-sources\$($p.File) is missing"; continue }
            if ((Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash -ne $p.Sha256.ToUpperInvariant()) { "msys2-sources\$($p.File) is not the pinned source package" }
        }
        foreach ($n in $haveSrc) { if (@($msys2 | Where-Object { $_.File -eq $n }).Count -eq 0) { "msys2-sources\$n is not in msys2-sources.lock" } }
        $map = Join-Path $bundle 'source-map.txt'
        if (-not (Test-Path -LiteralPath $map -PathType Leaf)) { 'no source-map.txt' }
        # Line endings ignored: the bundle and this checkout may differ in git's autocrlf.
        elseif (((Get-Content -LiteralPath $map) -join "`n") -cne ((Get-Content -LiteralPath (Join-Path $here 'source-map.txt')) -join "`n")) { 'source-map.txt differs from packaging\source-map.txt' }
        $sources = Join-Path $bundle 'SOURCES.txt'
        $text = ''
        if (Test-Path -LiteralPath $sources -PathType Leaf) { $text = Get-Content -LiteralPath $sources -Raw } else { 'no SOURCES.txt' }
        $archives = @(Get-ChildItem -LiteralPath (Join-Path $bundle 'archives') -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.Name })
        foreach ($r in $revs) {
            if ($text -and -not $text.Contains($r)) { "SOURCES.txt does not name $r" }
            $a = @($archives | Where-Object { $_ -like "*-$r.tar.gz" })
            if ($a.Count -ne 1) { "archives\ has no archive of $r"; continue }
            if ((Get-FileHash -LiteralPath (Join-Path $bundle "archives\$($a[0])") -Algorithm SHA256).Hash -ne $revSha[$r].ToUpperInvariant()) { "archives\$($a[0]) is not the pinned archive of $r" }
        }
        if ($archives.Count -ne $revs.Count) { "archives\ holds $($archives.Count) files, expected $($revs.Count)" }
    }

    Step 'secrets: no keys, tokens, passwords or build-machine data in the unpacked assets' {
        if (-not (Test-Path -LiteralPath $pkg)) { 'the package was not unpacked (see above)' }
        # File and folder names: what a build machine's data root holds. Content would be too noisy
        # for these (the UI and guest scripts handle passwords and ssh keys by name).
        $badNames = @('id_ed25519*', 'id_rsa*', 'password', 'api-token', '.wsmacconfig', 'apps.json', 'runtime-ready.json',
                      'license-acceptance.json', 'recent-apps.txt', 'root.txt', '*diagnostics-*.txt', '*.qcow2', '*.img', '*.dmg', '*.ppk')
        $badPath = '\\(runtime\\config|webview2|EBWebView|vms|installers|base|snapshots)(\\|$)'
        # Content: secrets in a form that cannot be legitimate in a package. A PEM header alone is
        # in the TLS DLLs, so a key block needs its base64 body.
        $badText = [ordered]@{
            'ghp_/gho_/ghs_/ghu_/ghr_ GitHub token' = 'gh[pousr]_[A-Za-z0-9]{36}'
            'github_pat_ GitHub token' = 'github_pat_[A-Za-z0-9_]{22,}'
            'PuTTY private key' = 'PuTTY-User-Key-File-[0-9]+: '
        }
        # [A-Z0-9 ]* takes ENCRYPTED PRIVATE KEY too; the optional "Name: value" lines are the
        # RFC 1421 headers of a legacy encrypted key (Proc-Type: 4,ENCRYPTED, DEK-Info: ...).
        $keyHead = '-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----\s+(?:[A-Za-z-]+: [^\r\n]*\s+)*[A-Za-z0-9+/=]{40}'
        $keyBlock = $keyHead + '[A-Za-z0-9+/=\s]*?-----END [A-Z0-9 ]*PRIVATE KEY-----'
        # The key blocks upstream binaries embed on purpose: release-key-pins.psd1, each bound to
        # its file's path in the package. Any other key block, a pinned one in another file, or one
        # without its END line, fails.
        $keyPins = Import-PowerShellDataFile -LiteralPath (Join-Path $here 'release-key-pins.psd1')
        $pkgRoots = @($pkg, (Join-Path $work 'setup\app'))   # the zip's folder, the installer's {app}
        $sha256 = [Security.Cryptography.SHA256]::Create()
        $latin1 = [Text.Encoding]::GetEncoding(28591)   # one char per byte, so binaries scan too
        foreach ($item in Get-ChildItem -LiteralPath $work -Recurse -Force) {
            $rel = $item.FullName.Substring($work.Length + 1)
            $inPkg = @($pkgRoots | Where-Object { $item.FullName.StartsWith("$_\", [StringComparison]::OrdinalIgnoreCase) } |
                       ForEach-Object { $item.FullName.Substring($_.Length + 1) })
            $knownKeys = @($keyPins.Keys | Where-Object { $inPkg -contains $_ } | ForEach-Object { $keyPins[$_] })
            if ($rel -match $badPath) { "${rel}: build-machine data folder" }
            foreach ($n in $badNames) { if ($item.Name -like $n) { "${rel}: name matches $n" } }
            if ($item.PSIsContainer) { continue }
            # shortcut: the pinned upstream archives are gzip or zstd, so a text scan sees nothing; each
            # one's SHA-256 is checked against its pin in the GPL step above.
            if ($rel -like 'src\*\archives\*.tar.gz' -or $rel -like 'src\*\msys2-sources\*.src.tar.zst') { continue }
            $bytes = [IO.File]::ReadAllBytes($item.FullName)
            # Latin-1, then UTF-16LE at both byte alignments (Windows resources, .reg exports).
            $views = @($latin1.GetString($bytes))
            if ($bytes.Length -gt 2) { $views += [Text.Encoding]::Unicode.GetString($bytes), [Text.Encoding]::Unicode.GetString($bytes, 1, $bytes.Length - 1) }
            $found = @(foreach ($text in $views) {
                foreach ($k in $badText.Keys) { if ($text -match $badText[$k]) { "${rel}: contains a $k" } }
                # Every key head must sit in a pinned block; the message never shows the key.
                $heads = [regex]::Matches($text, $keyHead).Count
                if ($heads) {
                    $pinned = @([regex]::Matches($text, $keyBlock) | Where-Object {
                        $h = ($sha256.ComputeHash($latin1.GetBytes(($_.Value -replace '\s', ''))) | ForEach-Object { $_.ToString('x2') }) -join ''
                        $knownKeys -contains $h }).Count
                    if ($heads -gt $pinned) { "${rel}: contains a BEGIN ... PRIVATE KEY block" }
                }
            })
            $found | Select-Object -Unique
        }
    }

    Step "version: $v matches CMakeLists.txt and bin\wsmac.exe's ProductVersion" {
        $cmake = [regex]::Match((Get-Content -LiteralPath (Join-Path $repo 'CMakeLists.txt') -Raw), 'project\(WSMac VERSION ([0-9.]+)').Groups[1].Value
        # The rule release.yml applies to the tag.
        if ($v -ne $cmake -and -not $v.StartsWith("$cmake-")) { "tag version $v does not start with the CMakeLists.txt version $cmake" }
        $wsmac = Join-Path $pkg 'bin\wsmac.exe'
        if (-not (Test-Path -LiteralPath $wsmac -PathType Leaf)) { return 'no bin\wsmac.exe in the package' }
        # Read from the version resource (src/wsmac-cli/wsmac-version.rc.in), never by running the
        # downloaded file: it may be the replaced binary this script exists to catch (A2-7 L3).
        # ProductVersion is the full tag version (WSM_VERSION_LABEL, set by release-local.ps1).
        $pv = (Get-Item -LiteralPath $wsmac).VersionInfo.ProductVersion
        if (-not $pv) { 'bin\wsmac.exe has no ProductVersion' }
        elseif ($v -cne $pv) { "bin\wsmac.exe ProductVersion is $pv, the tag is $v" }
    }

    Step 'notices: licences and third-party notices, including every QEMU DLL and firmware licence text, are in the package' {
        if (-not (Test-Path -LiteralPath $pkg)) { return 'the package was not unpacked (see above)' }
        # Get-ReleaseNoticeFiles includes LICENSES/third-party/qemu-libs and firmware (L-802), each
        # file compared with this checkout's copy so a truncated or swapped text fails too.
        foreach ($rel in @(Get-ReleaseNoticeFiles)) {
            $f = Join-Path $pkg $rel
            if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { "missing $rel"; continue }
            if ($rel -like 'LICENSES/third-party/*' -and
                ([IO.File]::ReadAllText($f) -replace "`r`n", "`n") -cne ([IO.File]::ReadAllText((Join-Path $repo $rel)) -replace "`r`n", "`n")) { "$rel differs from the repository's" }
        }
        foreach ($rel in @('licenses/GPL-SOURCES.txt', 'licenses/edk2-licenses.txt')) {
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
