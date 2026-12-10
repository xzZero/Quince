# A2-14: packaging/release-local.ps1 must mirror .github/workflows/release.yml (owner policy
# 2026-12-10: every release through 0.2.0 is built locally, release.yml stays unchanged until then).
# Fails when release.yml gains, drops, reorders or changes a step, or changes a pinned input, that
# release-local.ps1 does not mirror. On a failure: update release-local.ps1 to match the changed
# step, then that step's Sha in $map below (the failure prints the new one), in the same PR.
# Ends with a self-check: planted differences must each fail. Exit code 0 = all passed.
param([string]$Workflow, [string]$Script)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent (Split-Path -Parent $here)
if (-not $Workflow) { $Workflow = Join-Path $repo '.github\workflows\release.yml' }
if (-not $Script) { $Script = Join-Path $repo 'packaging\release-local.ps1' }

# One row per release.yml step, in order; release-local.ps1 has a Step of the same name, in the
# same order. Sha: the first 16 hex digits of the SHA-256 of the yml step without comment and
# blank lines (Get-StepSha); a change means release-local.ps1 must be reviewed for that step.
# Both: text that must appear in the yml step and in the local step (pinned inputs, script names,
# arguments, the asset list, the version rule). Why: how the local step differs.
$map = @(
    @{ Name = 'Check out source'; Sha = '0c1d5ca1976efcde'; Both = @()
       Why = 'git archive of -Commit into the output folder, not actions/checkout' }
    @{ Name = 'Resolve version'; Sha = '307e9f88c7b44555'
       Both = @("'project\(WSMac VERSION ([0-9.]+)'", "-notmatch '^[0-9A-Za-z][0-9A-Za-z._-]*$'", '$v -ne $cmake -and -not $v.StartsWith("$cmake-")')
       Why = '-Version instead of the tag or dispatch input' }
    @{ Name = 'Obtain pinned WebView2 SDK'; Sha = '0c2872a6ca1a43d9'; Both = @('fetch-webview2.ps1')
       Why = 'Windows PowerShell 5.1 instead of pwsh; destination inside the export' }
    @{ Name = 'Configure'; Sha = 'cf53e7ce91b20db9'; Both = @('-G "Visual Studio 17 2022" -A x64 -DWSM_REQUIRE_BASH_TESTS=ON')
       Why = 'build folder in the output folder; WSM_TEST_BASH names this PC''s bash' }
    @{ Name = 'Build native targets'; Sha = 'e92991e7bdf56f79'; Both = @('--config Release --parallel')
       Why = '--parallel -Jobs at below-normal priority' }
    @{ Name = 'Run headless tests'; Sha = 'a53319ae66ba2e43'; Both = @('-C Release --output-on-failure')
       Why = 'the full ctest suite, a superset of the -R subset' }
    @{ Name = 'Build patched QEMU'; Sha = '0ea9023fbe81330f'; Both = @()
       Why = 'no rebuild: by the manifest provenance, a runner pin''s artifact (-QemuArtifact, a source run, SHA256SUMS checked) or a local pin''s staged folder (-QemuDir, local only); qemu-gate checked' }
    @{ Name = 'Fetch WSM 0.2.6 reims-ctl, reims-util and GPU files'; Sha = 'b6b908fbd0b34cec'
       Both = @('cache\cargo\bin\reims-ctl.exe', 'cache\cargo\bin\reims-util.exe', 'runtime\reims-ctl\prebuilt')
       Why = 'the approved read-only WSM 0.2.6 copy, each file pinned (L-811); no WSM-Setup run' }
    @{ Name = 'Install Inno Setup (pinned)'; Sha = 'ad960d6c99d1c2c3'; Both = @('ISCC.exe')
       Why = 'the pinned per-user copy (ISCC.exe, ISCmplr.dll, ISPP.dll SHA-256), not a silent install' }
    @{ Name = 'Make GPL source bundle'; Sha = '5e2bf00f4c737406'; Both = @('make-source-bundle.ps1', '-Version')
       Why = '-CacheDir keeps the pinned archives between releases' }
    @{ Name = 'Package (QEMU ship gate) and build installer'; Sha = '370dc06105dfaa10'
       Both = @('build-release.ps1', '-Version', '-BinDir', '-QemuDir', '-Strip', '-Iscc')
       Why = 'paths from the output folder' }
    @{ Name = 'Write checksums'; Sha = '0da3ee99c4cc0df4'
       Both = @('$files = "WSMac-$v-win64.zip", "WSMac-Setup-$v.exe", "WSMac-$v-gpl-sources.zip"', "'{0}  {1}' -f (Get-FileHash -LiteralPath `$p -Algorithm SHA256).Hash.ToLowerInvariant(), `$f", 'SHA256SUMS-$v.txt')
       Why = 'also copies the four assets to assets\' }
    @{ Name = 'Create draft release'; Sha = '27818afe1d6e3171'
       Both = @('gh release create', '--draft', '--prerelease', '--target', '--title', 'WSMac-$v-gpl-sources.zip is the corresponding source')
       Why = 'prints the command; never uploads' }
)
# Steps only the local script has.
$localOnly = @('Verify release assets')
# release.yml env values release-local.ps1 must carry unchanged. WSM_SETUP_URL is not mirrored:
# no installer is downloaded (L-811), and WSM_SETUP_SHA256 names the installer the copy came from.
$pinnedEnv = @('INNO_SETUP_URL', 'INNO_SETUP_SHA256', 'WSM_SETUP_SHA256')
$knownEnv = @('WSM_SETUP_URL') + $pinnedEnv

function Get-StepSha([string[]]$lines) {
    $text = (@($lines | ForEach-Object { $_.TrimEnd() } | Where-Object { $_ -and -not $_.TrimStart().StartsWith('#') }) -join "`n")
    $sha = [Security.Cryptography.SHA256]::Create()
    try { -join ($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($text))[0..7] | ForEach-Object { $_.ToString('x2') }) } finally { $sha.Dispose() }
}

# Ordered list of @{ Name; Lines } from lines; a step starts where $start matches (group 1 = name).
function Split-Steps([string[]]$lines, [string]$start, [string]$end) {
    $steps = New-Object System.Collections.ArrayList
    $cur = $null
    foreach ($l in $lines) {
        if ($end -and $l -match $end) { $cur = $null; continue }
        if ($l -match $start) { $cur = @{ Name = ([string]$Matches[1]).Trim().Trim("'", '"'); Lines = New-Object System.Collections.ArrayList }; [void]$steps.Add($cur) }
        if ($cur) { [void]$cur.Lines.Add($l) }
    }
    , $steps
}

# Every difference between the workflow and the script, as strings; none = in step.
function Get-Drift([string[]]$yml, [string[]]$ps) {
    # release.yml: steps are list items at 6 spaces under jobs.release.steps (the only job).
    $ymlSteps = Split-Steps ($yml | Select-Object -Skip (@($yml).IndexOf((@($yml) -match '^    steps:\s*$')[0]) + 1)) '^      - (?:name: *(.+)|.*)$'
    $psSteps = Split-Steps $ps "^Step '([^']+)'"
    $ymlNames = @($ymlSteps | ForEach-Object { $_.Name })
    $mapNames = @($map | ForEach-Object { $_.Name })
    foreach ($s in $ymlSteps) { if ($s.Name -notmatch '\S' -or $s.Name -match '^(uses|run|shell|with|id):') { "release.yml has an unnamed step: $($s.Lines[0].Trim())" } }
    foreach ($n in $ymlNames) { if ($mapNames -notcontains $n) { "release.yml step '$n' is new: mirror it in release-local.ps1 and add it to release-drift-tests.ps1" } }
    foreach ($n in $mapNames) { if ($ymlNames -notcontains $n) { "release.yml no longer has step '$n': update release-local.ps1 and release-drift-tests.ps1" } }
    if (($ymlNames -join '|') -ne ($mapNames -join '|') -and -not (Compare-Object $ymlNames $mapNames)) { 'release.yml steps are in a new order' }
    $psNames = @($psSteps | ForEach-Object { $_.Name } | Where-Object { $localOnly -notcontains $_ })
    foreach ($n in $psNames) { if ($mapNames -notcontains $n) { "release-local.ps1 step '$n' mirrors no release.yml step" } }
    foreach ($n in $mapNames) { if ($psNames -notcontains $n) { "release-local.ps1 lacks step '$n'" } }
    if (($psNames -join '|') -ne (@($mapNames | Where-Object { $psNames -contains $_ }) -join '|')) { 'release-local.ps1 steps are not in release.yml order' }
    foreach ($row in $map) {
        $y = $ymlSteps | Where-Object { $_.Name -eq $row.Name } | Select-Object -First 1
        $p = $psSteps | Where-Object { $_.Name -eq $row.Name } | Select-Object -First 1
        if (-not $y -or -not $p) { continue }
        $got = Get-StepSha $y.Lines
        if ($got -ne $row.Sha) { "release.yml step '$($row.Name)' changed (Sha $got, mirrored $($row.Sha)): review release-local.ps1, then update Sha" }
        $yText = $y.Lines -join "`n"; $pText = $p.Lines -join "`n"
        foreach ($b in $row.Both) {
            if (-not $yText.Contains($b)) { "release.yml step '$($row.Name)' no longer has: $b" }
            if (-not $pText.Contains($b)) { "release-local.ps1 step '$($row.Name)' lacks: $b" }
        }
    }
    # Pinned env values; a new env entry needs a decision too.
    $envVals = @{}
    $inEnv = $false
    foreach ($l in $yml) {
        if ($l -match '^env:\s*$') { $inEnv = $true; continue }
        if ($inEnv -and $l -match '^\S') { $inEnv = $false }
        if ($inEnv -and $l -match '^  ([A-Z0-9_]+):\s*(\S+)') { $envVals[$Matches[1]] = $Matches[2] }
    }
    foreach ($k in $envVals.Keys) { if ($knownEnv -notcontains $k) { "release.yml env $k is new: mirror it in release-local.ps1 and add it to release-drift-tests.ps1" } }
    $psText = $ps -join "`n"
    foreach ($k in $pinnedEnv) {
        if (-not $envVals.ContainsKey($k)) { "release.yml env $k is gone" }
        elseif (-not $psText.Contains("'$($envVals[$k])'")) { "release-local.ps1 does not pin release.yml's $k ($($envVals[$k]))" }
    }
}

$failures = 0
function Check([string]$name, [bool]$ok, [string[]]$why = @()) {
    if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name"; $why | ForEach-Object { Write-Host "     $_" }; $script:failures++ }
}

$yml = Get-Content -LiteralPath $Workflow
$ps = Get-Content -LiteralPath $Script
$drift = @(Get-Drift $yml $ps)
Check 'release-local.ps1 mirrors every release.yml step and pinned input' ($drift.Count -eq 0) $drift

# Self-check (T1): each planted difference must be reported.
function Plant([string]$name, [string[]]$y, [string[]]$p, [string]$expect) {
    $d = @(Get-Drift $y $p)
    Check "planted: $name is caught" (@($d | Where-Object { $_ -match $expect }).Count -gt 0) $d
}
$ymlText = $yml -join "`n"; $psText = $ps -join "`n"
Plant 'a new release.yml step' (($ymlText + "`n`n      - name: Sign installer`n        run: signtool sign x") -split "`n") $ps 'Sign installer'
Plant 'a changed release.yml step' (($ymlText.Replace('-A x64 -DWSM', '-A arm64 -DWSM')) -split "`n") $ps "'Configure' changed"
Plant 'a new Inno Setup SHA-256' (($ymlText -replace 'INNO_SETUP_SHA256: [0-9a-f]+', ('INNO_SETUP_SHA256: ' + ('0' * 64))) -split "`n") $ps 'INNO_SETUP_SHA256'
Plant 'a new release.yml env pin' (($ymlText.Replace("`nenv:`n", "`nenv:`n  SIGN_CERT_SHA1: abc`n")) -split "`n") $ps 'SIGN_CERT_SHA1'
Plant 'a dropped asset in the local checksums' $yml (($psText.Replace(', "WSMac-$v-gpl-sources.zip"' + "`n", "`n")) -split "`n") 'lacks: \$files'
Plant 'a missing local step' $yml (($psText.Replace("Step 'Configure'", '# Configure')) -split "`n") "lacks step 'Configure'"
Plant 'an unmirrored local step' $yml (($psText + "`nStep 'Upload'") -split "`n") "'Upload' mirrors no"

if ($failures) { Write-Host "$failures release drift check(s) failed"; exit 1 }
Write-Host 'All release drift checks passed'
exit 0
