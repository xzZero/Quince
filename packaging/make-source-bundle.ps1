# Makes the GPL source bundle for a release: dist\WSMac-<ver>-gpl-sources.zip.
#
# It holds the pinned source archives of the GPL/LGPL code in the package (QEMU, reims-vgpu with
# reims-ctl, metal2vulkan, reims-util, and the QEMU roms/ submodules its firmware comes from), the
# MSYS2 source packages of the GPL/LGPL/MPL DLLs beside QEMU (msys2-sources.lock), the patches
# applied (Get-BundlePatchFiles), packaging\source-map.txt and a manifest (SOURCES.txt).
# build-release.ps1 refuses to package without it. Archives are downloaded once into
# cache\gpl-sources (not in git) and every archive must match its pinned SHA-256.
param([string]$Version = ([regex]::Match((Get-Content (Join-Path (Split-Path -Parent $PSScriptRoot) 'CMakeLists.txt') -Raw), 'project\(WSMac VERSION ([0-9.]+)').Groups[1].Value),
      [string]$CacheDir = "", [string]$OutDir = "")

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
. (Join-Path $PSScriptRoot 'stage-utils.ps1')
$root = Split-Path -Parent $PSScriptRoot
if ($Version -notmatch '^[0-9A-Za-z][0-9A-Za-z._-]*$') { throw 'Invalid package version' }
if (-not $CacheDir) { $CacheDir = Join-Path $root 'cache\gpl-sources' }
if (-not $OutDir) { $OutDir = Join-Path $root 'dist' }

# Revisions proven from the WSM 0.2.6 binaries WSMac packages (see THIRD_PARTY_NOTICES.md).
# GitHub's archive of a commit; the SHA-256 is of that archive as downloaded on 2026-12-06.
$pins = @(
    @{ Name = 'qemu-reims-vgpu'; Repo = 'steelbrain/qemu-reims-vgpu'; Rev = '4571bc5fecb039e8cfd6837e077810fbe074e11b'
       Sha256 = 'a67da8a4415bfca2e321e10f1effce0d279af15b00783530e3183733cf82d2a8'
       What = 'QEMU 11.1.90 source: reims-vgpu 3731afd submodule vendor/qemu. Base of the qemu-*.patch files.' },
    @{ Name = 'reims-vgpu'; Repo = 'steelbrain/reims-vgpu'; Rev = '3731afd9b13416a24f74ec27a90b3913aef2dcc0'
       Sha256 = '20c329fd53854e12f4cab2c1cf21940a8c385fdf78e500dbd209cf1b0b8b5bad'
       What = 'reims-vgpu (linked into QEMU) and reims-ctl. Base of the reims-*.patch files.' },
    @{ Name = 'metal2vulkan'; Repo = 'steelbrain/metal2vulkan'; Rev = '0b0ac58eb0f69ed3b37007fbdf3b135a46f90699'
       Sha256 = '47ae4b2b6940304669550a47643743ff87a781f44cf91e0f13157ef575aaf3aa'
       What = 'metal2vulkan (linked into QEMU through reims-vgpu). Base of metal2vulkan-vk-incomplete.patch, then metal2vulkan-pascal.patch.' },
    @{ Name = 'reims-util'; Repo = 'steelbrain/reims-util'; Rev = '7867384c0ab703b4c6aae36cbbb1a35fcffc8321'
       Sha256 = '1bd1b06708d76ef1d2b125fc8f7fe0a55acd4d11e54126427e5f778d3f15ce91'
       What = 'reims-util: the revision reims-ctl 3731afd installs (reims_util::REV). Unpatched.' },
    # QEMU 4571bc5's roms/ submodules (gitlinks) that the packaged firmware is built from (L-802,
    # packaging\source-map.txt), from the qemu GitHub mirrors of gitlab.com/qemu-project. SHA-256 as
    # downloaded on 2026-12-10 (L-806 applies).
    @{ Name = 'seabios'; Repo = 'qemu/seabios'; Rev = 'b52ca86e094d19b58e2304417787e96b940e39c6'
       Sha256 = '8b7082d885be6f5e11fc6570c0913165649ddbec8aa9af254ab081735edca8e5'
       What = 'QEMU roms/seabios (SeaBIOS 1.17.0): bios*.bin, vgabios*.bin. Unpatched.' },
    @{ Name = 'ipxe'; Repo = 'qemu/ipxe'; Rev = '4bd064de239dab2426b31c9789a1f4d78087dc63'
       Sha256 = '4850691d6f196eaf4d6210f2de01383251b3ea1b928141da9ce28c0b06a90938'
       What = 'QEMU roms/ipxe: pxe-*.rom, efi-*.rom (wrapped by edk2 BaseTools EfiRom). Unpatched.' },
    @{ Name = 'qboot'; Repo = 'qemu/qboot'; Rev = '8ca302e86d685fa05b16e2b208888243da319941'
       Sha256 = '4366905a722f49e24b0194d1bb0089ffeddb338023262ba50f2fab4f7f419681'
       What = 'QEMU roms/qboot: qboot.rom. Unpatched.' },
    @{ Name = 'edk2'; Repo = 'qemu/edk2'; Rev = '2970e5699ba6267f3384ffab20f96647578aebc8'
       Sha256 = 'd4956bf7c7dc65aec6c81e0e2346f8c49d196ba1ba1df62b79375467774c85ce'
       What = 'QEMU roms/edk2 (edk2-stable202608): edk2-x86_64-code.fd, edk2-x86_64-secure-code.fd (OvmfPkgX64), EfiRom. Unpatched.' },
    @{ Name = 'openssl'; Repo = 'openssl/openssl'; Rev = '8cf17aaeb4599f8af87fefd810b5b5fee90fe69e'
       Sha256 = '03154360ff8808ac38da7530cd69d211e105683e077e9835e48161493c3d0050'
       What = 'edk2 2970e56 submodule CryptoPkg/Library/OpensslLib/openssl (OpenSSL 3.5.7), linked into OVMF. Unpatched. The other edk2 submodules are not used by OvmfPkgX64 or are test-only.' }
)
# MSYS2 source packages (packaging\msys2-sources.lock), pinned the same way.
$msys2 = @(Get-Msys2SourcePins (Join-Path $PSScriptRoot 'msys2-sources.lock'))

# The QEMU pin and the patch record must agree.
$qemuSources = Join-Path $PSScriptRoot 'patches\QEMU-SOURCES.txt'
if (-not (Get-Content -LiteralPath $qemuSources -Raw).Contains($pins[0].Rev)) { throw "QEMU-SOURCES.txt does not name QEMU baseline $($pins[0].Rev)" }

New-Item -ItemType Directory -Force -Path $CacheDir | Out-Null
foreach ($p in $pins) { $p.File = "$($p.Name)-$($p.Rev).tar.gz"; $p.Url = "https://github.com/$($p.Repo)/archive/$($p.Rev).tar.gz" }
foreach ($p in $msys2) { $p.Url = "https://repo.msys2.org/mingw/sources/$([uri]::EscapeDataString($p.File))" }
foreach ($p in $pins + $msys2) {
    $path = Join-Path $CacheDir $p.File
    if (-not (Test-Path -LiteralPath $path)) {
        Write-Host "Downloading $($p.Url)"
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -UseBasicParsing -Uri $p.Url -OutFile "$path.part" -TimeoutSec 1800
        Move-Item -LiteralPath "$path.part" -Destination $path -Force
    }
    $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($hash -ne $p.Sha256) { throw "SHA-256 mismatch for $($p.File): expected $($p.Sha256), got $hash. Delete the file to download it again; if it still differs, the server changed the archive and the pin must be re-verified." }
}

$name = "WSMac-$Version-gpl-sources"
$stage = Join-Path $OutDir $name
$zip = Join-Path $OutDir "$name.zip"
Remove-Stage $stage
New-Item -ItemType Directory -Force -Path "$stage\archives", "$stage\msys2-sources", "$stage\patches" | Out-Null
foreach ($p in $pins) { Copy-Item -LiteralPath (Join-Path $CacheDir $p.File) -Destination "$stage\archives\" }
foreach ($p in $msys2) { Copy-Item -LiteralPath (Join-Path $CacheDir $p.File) -Destination "$stage\msys2-sources\" }
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'source-map.txt') -Destination $stage
Get-BundlePatchFiles (Join-Path $PSScriptRoot 'patches') (Join-Path $PSScriptRoot 'qemu-manifest.json') |
    ForEach-Object { Copy-Item -LiteralPath $_ -Destination "$stage\patches\" }

$lines = @(
    "WSMac $Version - corresponding source for the GPL/LGPL components of WSMac-$Version-win64",
    '',
    'archives\ holds GitHub archives of these commits. Each is pinned by SHA-256 in packaging\make-source-bundle.ps1.',
    ''
)
foreach ($p in $pins) {
    $lines += "$($p.File)"
    $lines += "  https://github.com/$($p.Repo)/tree/$($p.Rev)"
    $lines += "  SHA-256 $($p.Sha256)"
    $lines += "  $($p.What)"
}
$lines += @(
    '',
    'GitHub archives do not include git submodules, so the QEMU roms/ submodules the packaged firmware',
    'comes from (seabios, ipxe, qboot, edk2) and the edk2 openssl submodule are archived on their own above,',
    'at the revisions QEMU 4571bc5 and edk2 2970e56 record.',
    '',
    'msys2-sources\ holds the MSYS2 source packages (PKGBUILD, MSYS2 patches, upstream source) of the',
    'MSYS2 CLANG64 DLLs next to qemu-system-x86_64.exe whose licence is GPL, LGPL or MPL, at the versions',
    'the QEMU build used (scripts/msys2-clang64.lock). Each is pinned by SHA-256 in packaging\msys2-sources.lock:',
    ''
)
foreach ($p in $msys2) { $lines += "  $($p.File)  SHA-256 $($p.Sha256)" }
$lines += @(
    '',
    'source-map.txt names the origin, licence and source of every file in the packaged QEMU folder.',
    'The other DLLs there are under licences that ask for no source (MIT, BSD, Apache-2.0, Zlib and similar).',
    '',
    'patches\ holds every patch applied to the archives above. QEMU-SOURCES.txt gives the order and the target of each.',
    '',
    'Build: the QEMU folder (qemu-system-x86_64.exe, qemu-img.exe, reims-vgpu-compile.exe with the reims-vgpu and',
    'metal2vulkan code linked in) is built from these archives and patches by WSMac scripts/build-qemu-reims.sh',
    '(pins in scripts/reims-pins.env, MSYS2 CLANG64 per scripts/msys2-clang64.lock) on the GitHub runner,',
    '.github/workflows/qemu-build.yml run 48134125829; packaging/qemu-manifest.json pins the result.',
    'Not rebuilt by WSMac, copied from the published WSM-Setup-0.2.6.exe: reims-ctl.exe and reims-util.exe',
    '(until L-810; WSM records them as built from the reims-vgpu 3731afd and reims-util 7867384c archives above,',
    'L-803, L-804) and runtime\reims-ctl\prebuilt (the GPU option ROM and the macOS GPU kexts).'
)
Set-Content -LiteralPath "$stage\SOURCES.txt" -Value $lines -Encoding ASCII

$sums = Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object FullName | ForEach-Object {
    '{0}  {1}' -f (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
}
Set-Content -LiteralPath "$stage\SHA256SUMS.txt" -Value $sums -Encoding ASCII

if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
& "$env:SystemRoot\System32\tar.exe" -a -cf $zip -C $OutDir $name
if ($LASTEXITCODE -ne 0) { throw 'zip failed' }
Write-Host ("Source bundle {0} ({1:N0} MB)" -f $zip, ((Get-Item -LiteralPath $zip).Length / 1MB))
