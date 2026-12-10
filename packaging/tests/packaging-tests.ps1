# Packaging safety checks (no Pester). Exit code 0 = all passed.
# Everything happens in a fresh temp folder; nothing outside it is created or deleted.
$ErrorActionPreference = 'Stop'
$packaging = Split-Path -Parent $PSScriptRoot
$tmp = Join-Path ([IO.Path]::GetTempPath()) ("wsmac-packaging-tests-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
$failures = 0

function Check([string]$name, [bool]$ok) {
    if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name"; $script:failures++ }
}

try {
    . (Join-Path $packaging 'stage-utils.ps1')

    # L-13: a stage holding a junction must not be deleted, and the junction's target must survive.
    $target = Join-Path $tmp 'target'
    New-Item -ItemType Directory -Path $target | Out-Null
    Set-Content -LiteralPath (Join-Path $target 'keep.txt') -Value 'runtime data'
    $stage = Join-Path $tmp 'stage'
    New-Item -ItemType Directory -Path (Join-Path $stage 'runtime\reims-ctl') | Out-Null
    New-Item -ItemType Junction -Path (Join-Path $stage 'runtime\reims-ctl\vms') -Target $target | Out-Null
    $refused = $false
    try { Remove-Stage $stage } catch { $refused = $_.Exception.Message -match 'link' }
    Check 'Remove-Stage refuses a stage that holds a junction' $refused
    Check 'junction target survives' (Test-Path -LiteralPath (Join-Path $target 'keep.txt'))
    Check 'stage with a junction is left in place' (Test-Path -LiteralPath $stage)

    # The stage itself being a junction is refused too.
    $linkStage = Join-Path $tmp 'link-stage'
    New-Item -ItemType Junction -Path $linkStage -Target $target | Out-Null
    $refused = $false
    try { Remove-Stage $linkStage } catch { $refused = $true }
    Check 'Remove-Stage refuses a stage that is a junction' ($refused -and (Test-Path -LiteralPath (Join-Path $target 'keep.txt')))

    # A plain stage is removed.
    $plain = Join-Path $tmp 'plain'
    New-Item -ItemType Directory -Path (Join-Path $plain 'a\b') | Out-Null
    Set-Content -LiteralPath (Join-Path $plain 'a\b\f.txt') -Value 'x'
    Remove-Stage $plain
    Check 'Remove-Stage deletes a plain stage' (-not (Test-Path -LiteralPath $plain))
    Remove-Stage (Join-Path $tmp 'absent')
    Check 'Remove-Stage accepts a missing stage' $true

    # P8a SB: llvm-strip lookup order is -Strip, $env:WSM_STRIP, then the default folders in order;
    # a named path that does not exist, or no tool at all, is an error (no unstripped QEMU).
    $s = @('param', 'env', 'tc', 'tools') | ForEach-Object {
        $p = Join-Path $tmp "strip-$_\llvm-strip.exe"; New-Item -ItemType File -Force -Path $p | Out-Null; $p }
    $missing = Join-Path $tmp 'nowhere\llvm-strip.exe'
    Check 'strip: -Strip wins' ((Find-LlvmStrip $s[0] $s[1] @($s[2], $s[3])) -eq $s[0])
    Check 'strip: WSM_STRIP next' ((Find-LlvmStrip '' $s[1] @($s[2], $s[3])) -eq $s[1])
    Check 'strip: first existing default next' ((Find-LlvmStrip '' '' @($missing, $s[3], $s[2])) -eq $s[3])
    $refused = $false; try { Find-LlvmStrip $missing $s[1] @($s[2]) } catch { $refused = $_.Exception.Message -match 'llvm-strip' }
    Check 'strip: a missing -Strip path fails' $refused
    $refused = $false; try { Find-LlvmStrip '' $missing @($s[2]) } catch { $refused = $_.Exception.Message -match 'WSM_STRIP' }
    Check 'strip: a missing WSM_STRIP path fails' $refused
    $refused = $false; try { Find-LlvmStrip '' '' @($missing) } catch { $refused = $_.Exception.Message -match 'llvm-strip' }
    Check 'strip: no llvm-strip fails' $refused

    # The GPL source bundle takes only the patches the shipped build uses (qemu-manifest.json
    # `patches`, reims-ctl's patch) and QEMU-SOURCES.txt; a deferred, unbuilt patch stays out.
    $manifest = Join-Path $packaging 'qemu-manifest.json'
    $bundled = @(Get-BundlePatchFiles (Join-Path $packaging 'patches') $manifest | ForEach-Object { Split-Path -Leaf $_ })
    $listed = @((Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json).patches)
    Check 'bundle: every manifest patch is taken' (@($listed | Where-Object { $bundled -notcontains $_ }).Count -eq 0)
    Check 'bundle: QEMU-SOURCES.txt and the reims-ctl patch are taken' (($bundled -contains 'QEMU-SOURCES.txt') -and ($bundled -contains 'reims-ctl-windows-arm64-tcg.patch'))
    Check 'bundle: the deferred WHPX reset-state patch is left out' ($bundled -notcontains 'qemu-whpx-win10-reset-state.patch')
    Check 'bundle: nothing else is taken' ($bundled.Count -eq $listed.Count + 2)
    $fakePatches = Join-Path $tmp 'fake-patches'
    New-Item -ItemType Directory -Path $fakePatches | Out-Null
    Set-Content -LiteralPath (Join-Path $fakePatches 'QEMU-SOURCES.txt') -Value 'x'
    $refused = $false; try { $null = @(Get-BundlePatchFiles $fakePatches $manifest) } catch { $refused = $_.Exception.Message -match 'missing' }
    Check 'bundle: a listed patch that is missing fails' $refused

    # P8.2: packaging fails, before it stages anything, without a valid GPL source bundle.
    $root = Split-Path -Parent $packaging
    $testStage = Join-Path $root 'dist\WSMac-0.0.0-p8test-win64'
    function Invoke-Packager([string]$bundle) {
        $ErrorActionPreference = 'Continue'  # the child's error text arrives on stderr
        $out = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $packaging 'build-release.ps1') `
            -Version '0.0.0-p8test' -SourceBundle $bundle -NoZip -BinDir (Join-Path $tmp 'nobin') 2>&1 | Out-String
        [pscustomobject]@{ Code = $LASTEXITCODE; Text = $out }
    }
    $r = Invoke-Packager (Join-Path $tmp 'missing-gpl-sources.zip')
    Check 'packaging fails when the GPL source bundle is missing' ($r.Code -ne 0 -and $r.Text -match 'GPL source bundle')
    Check 'no stage is made without the bundle' (-not (Test-Path -LiteralPath $testStage))

    $junk = Join-Path $tmp 'junk'
    New-Item -ItemType Directory -Path $junk | Out-Null
    Set-Content -LiteralPath (Join-Path $junk 'README.txt') -Value 'not a source bundle'
    $badZip = Join-Path $tmp 'no-manifest-gpl-sources.zip'
    Compress-Archive -Path (Join-Path $junk '*') -DestinationPath $badZip
    $r = Invoke-Packager $badZip
    Check 'packaging fails when the bundle has no SOURCES.txt' ($r.Code -ne 0 -and $r.Text -match 'SOURCES\.txt')
    Check 'no stage is made with a bad bundle' (-not (Test-Path -LiteralPath $testStage))

    # The bundle script never uses an archive whose SHA-256 differs from its pin.
    $cache = Join-Path $tmp 'cache'
    New-Item -ItemType Directory -Path $cache | Out-Null
    Set-Content -LiteralPath (Join-Path $cache 'qemu-reims-vgpu-4571bc5fecb039e8cfd6837e077810fbe074e11b.tar.gz') -Value 'corrupt'
    $ErrorActionPreference = 'Continue'
    $out = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $packaging 'make-source-bundle.ps1') `
        -Version '0.0.0-p8test' -CacheDir $cache -OutDir (Join-Path $tmp 'out') 2>&1 | Out-String
    $ErrorActionPreference = 'Stop'
    Check 'source bundle fails on a corrupt cached archive' ($LASTEXITCODE -ne 0 -and $out -match 'SHA-256 mismatch')
    Check 'no bundle is made from a corrupt archive' (-not (Test-Path -LiteralPath (Join-Path $tmp 'out\WSMac-0.0.0-p8test-gpl-sources.zip')))

    # The installer's user PATH edit (user-path.ps1), against a throwaway HKCU key instead of
    # HKCU\Environment: it adds only our folder, keeps %VARS% unexpanded and removes only our entry.
    $fakeEnv = "Software\WSMac-packaging-tests-$([guid]::NewGuid().ToString('N'))\Environment"
    $script:fakeEnv = $fakeEnv
    $bin = 'C:\Users\x\AppData\Local\Programs\WSMac\bin'
    function Invoke-UserPath([string]$action, [string]$dir) {
        $ErrorActionPreference = 'Continue'  # a refusal arrives on stderr
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $packaging 'user-path.ps1') `
            -Action $action -Dir $dir -SubKey $fakeEnv 2>$null | Out-Null
        $LASTEXITCODE
    }
    function Get-FakePath {
        $k = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($fakeEnv)
        if (-not $k) { return $null }
        try {
            if ($k.GetValueNames() -notcontains 'Path') { return $null }
            [pscustomobject]@{ Value = $k.GetValue('Path', $null, 'DoNotExpandEnvironmentNames'); Kind = $k.GetValueKind('Path') }
        } finally { $k.Close() }
    }
    function Set-FakePath([string]$value, [Microsoft.Win32.RegistryValueKind]$kind) {
        $k = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($fakeEnv)
        try { $k.SetValue('Path', $value, $kind) } finally { $k.Close() }
    }

    $code = Invoke-UserPath 'Add' $bin
    $p = Get-FakePath
    Check 'PATH add creates a missing Path as REG_EXPAND_SZ' ($code -eq 0 -and $p.Value -eq $bin -and $p.Kind -eq 'ExpandString')
    $code = Invoke-UserPath 'Remove' $bin
    Check 'PATH remove of the only entry deletes the value' ($code -eq 0 -and $null -eq (Get-FakePath))

    $others = '%USERPROFILE%\tools;;C:\Other;C:\Users\x\AppData\Local\Programs\WSMac\bin2'
    Set-FakePath $others ExpandString
    $null = Invoke-UserPath 'Add' $bin
    $p = Get-FakePath
    Check 'PATH add appends and keeps %VARS% unexpanded' ($p.Value -eq "$others;$bin" -and $p.Kind -eq 'ExpandString')
    $null = Invoke-UserPath 'Add' ($bin.ToUpperInvariant() + '\')
    Check 'PATH add is idempotent (case, trailing backslash)' ((Get-FakePath).Value -eq "$others;$bin")
    $null = Invoke-UserPath 'Remove' ($bin + '\')
    Check 'PATH remove takes out only our entry' ((Get-FakePath).Value -eq $others)
    $null = Invoke-UserPath 'Remove' $bin
    Check 'PATH remove without our entry changes nothing' ((Get-FakePath).Value -eq $others)

    Set-FakePath "C:\A;$bin;C:\B" String
    $null = Invoke-UserPath 'Remove' $bin
    $p = Get-FakePath
    Check 'PATH remove keeps a REG_SZ Path as REG_SZ' ($p.Value -eq 'C:\A;C:\B' -and $p.Kind -eq 'String')
    Check 'PATH edit refuses a folder containing ;' ((Invoke-UserPath 'Add' 'C:\a;C:\b') -ne 0 -and (Get-FakePath).Value -eq 'C:\A;C:\B')
}
catch {
    Write-Host "FAIL unexpected error: $($_.Exception.Message)"
    $failures++
}
finally {
    # Unlink junctions first (non-recursive) so cleanup never walks into a target.
    Get-ChildItem -LiteralPath $tmp -Recurse -Force -Attributes ReparsePoint -ErrorAction SilentlyContinue |
        ForEach-Object { [IO.Directory]::Delete($_.FullName, $false) }
    Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    # A packager that ignored the bundle check would have left this stage behind.
    if ($testStage -and (Test-Path -LiteralPath $testStage)) { Remove-Stage $testStage }
    if ($script:fakeEnv) { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree((Split-Path -Parent $script:fakeEnv), $false) }
}

if ($failures) { Write-Host "$failures check(s) failed"; exit 1 }
Write-Host 'All packaging checks passed'
exit 0
