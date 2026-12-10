# Fails if a WSM-specific externally visible identifier remains in WSMac sources.
# WSMac must install and run beside WSM without sharing ports, VM names, data roots,
# window classes, registry values or updater feeds (see docs/superpowers/plans P0 Global Constraints).
param([string]$Root = (Split-Path $PSScriptRoot -Parent))
$ErrorActionPreference = 'Stop'

$dirs = 'src', 'packaging', 'scripts', 'tests', '.github' | ForEach-Object { Join-Path $Root $_ } | Where-Object { Test-Path $_ }
$include = '*.cpp', '*.hpp', '*.h', '*.inc', '*.in', '*.js', '*.html', '*.iss', '*.ps1', '*.sh', '*.json', '*.txt', '*.cmake', '*.yml', '*.yaml', 'CODEOWNERS'
$self = (Resolve-Path $PSCommandPath).Path

# Literal (not regex) patterns.
$patterns = @(
    '17421', '17422', '5915', '127.0.0.1:15',
    'wsm-default', 'WSM_ROOT', 'WSM_QMP_SOCKET', 'WSM_STREAM_SCREENDUMPS', 'WSM_SHARE_LOG',
    'WsmNativeManagerWindow', 'WSM.Runtime.Tray', 'WsmSessionWatcher', 'WsmRootlessWindowClass',
    'mxhm11cr', 'FC777B63',
    'WSM.App.', 'WSM.Mac', 'WSM Apps',
    '\\WSM\\', '\WSM"', '\WSM\',
    'wsmd.exe', 'WsmManager.exe', 'wsmlaunch.exe',
    # Single-instance mutexes (P1 C4) must use Local\WSMac... names (C++ source escapes the backslash).
    'Local\\WSM.', 'Global\\WSM.', 'Local\WSM.', 'Global\WSM.',
    # Host-global file names WSM also uses (P0 B6): a shared name lets the two clobber each other.
    'wsm_stream_frame',
    # Removed legacy code (P0 B4): must not return.
    '/api/provision/', '/api/template/save', 'GuestBridge', 'provision-guest.ps1',
    # WSM's community link (L-17, owner 2026-12-10: removed); also checked in the root docs below.
    'discord.gg/'
)
# WSM's environment variables again, case-insensitively (GetEnvironmentVariable ignores case), but
# only where a name is quoted or expanded, so C++ identifiers such as wsm_root do not match.
$envPattern = '(?i)(?:(?<!\x5c)["'']|%|\$\{?|env:)WSM_(?:ROOT|QMP_SOCKET|STREAM_SCREENDUMPS|SHARE_LOG)\b'

# A root without these folders (the test fixtures) scans none; Get-ChildItem -Path $null would scan the current folder.
$hits = foreach ($file in @(if ($dirs) { Get-ChildItem -Path $dirs -Recurse -File -Include $include })) {
    if ($file.FullName -eq $self) { continue }
    @(Select-String -LiteralPath $file.FullName -SimpleMatch -Pattern $patterns -CaseSensitive) +
    @(Select-String -LiteralPath $file.FullName -Pattern $envPattern) |
        Sort-Object LineNumber -Unique |
        ForEach-Object { '{0}:{1}: {2}' -f $_.Path.Substring($Root.Length + 1), $_.LineNumber, $_.Line.Trim() }
}

# The release workflow downloads WSM 0.2.6's published installer (SHA-256 pinned) for its
# runtime binaries; that one upstream URL is intended, not a shared identifier.
$hits = @($hits | Where-Object { $_ -notmatch '^\.github\\workflows\\release\.yml:\d+: WSM_SETUP_URL: https://github\.com/mxhm11cr/WSM/releases/download/v[0-9.]+/WSM-Setup-[0-9.]+\.exe$' })

# L-17: the root docs users read (SUPPORT.md, SECURITY.md, README.md ...) must not send them to WSM's
# Discord, nor to WSM's issues, advisories or other pages (github.com/mxhm11cr/WSM/...). The credit
# links to the upstream repository itself (README.md: github.com/mxhm11cr/WSM, no deeper path) stay.
# Nor may they name WSM's author as a contact (`@mxhm11cr`, owner 2026-12-10): the upstream credits
# name the author without the @ (README.md, NOTICE), so they do not match.
$hits = @($hits | Where-Object { $_ }) + @(Get-ChildItem -Path $Root -File -Filter '*.md' |
    Select-String -SimpleMatch -Pattern 'discord.gg/', 'github.com/mxhm11cr/WSM/', '@mxhm11cr' |
    ForEach-Object { '{0}:{1}: {2}' -f $_.Path.Substring($Root.Length + 1), $_.LineNumber, $_.Line.Trim() })

# P3 I3 (TD-16): per-instance file names come from VmPaths. In C++ sources under src, only
# product.hpp (kVmName) and vm_paths.* may name the default instance or the ready marker.
$srcDir = Join-Path $Root 'src'
if (Test-Path $srcDir) {
    $hits = @($hits | Where-Object { $_ }) + @(foreach ($file in Get-ChildItem -Path $srcDir -Recurse -File -Include '*.cpp', '*.hpp', '*.h') {
        if ($file.Name -eq 'product.hpp' -or $file.BaseName -eq 'vm_paths') { continue }
        Select-String -LiteralPath $file.FullName -SimpleMatch -Pattern 'wsmac-default', 'runtime-ready.json' -CaseSensitive |
            Sort-Object LineNumber -Unique |
            ForEach-Object { '{0}:{1}: {2}' -f $_.Path.Substring($Root.Length + 1), $_.LineNumber, $_.Line.Trim() }
    })
}

# Evidence paths such as H:\Coding\alpha-t2\... in docs were written with escape processing more
# than once (\a became BEL, \b BS, \0 NUL): no *.md under docs may hold a control character other
# than tab, LF and CR, nor DEL or a C1 control (GI1). The check runs on decoded code points, not
# bytes: the bytes 0x80-0x9F also occur inside UTF-8 multibyte sequences of ordinary text. A file
# that is not valid UTF-8 fails, since its controls can't be told from its text.
$docsDir = Join-Path $Root 'docs'
$strictUtf8 = New-Object System.Text.UTF8Encoding($false, $true)
if (Test-Path $docsDir) {
    $hits = @($hits | Where-Object { $_ }) + @(foreach ($file in Get-ChildItem -Path $docsDir -Recurse -File -Filter '*.md') {
        $rel = $file.FullName.Substring($Root.Length + 1)
        try { $text = $strictUtf8.GetString([IO.File]::ReadAllBytes($file.FullName)) }
        catch [System.Text.DecoderFallbackException] { '{0}: not valid UTF-8' -f $rel; continue }
        $lines = $text -split "`n"
        for ($n = 0; $n -lt $lines.Count; $n++) {
            if ($lines[$n] -cmatch '[\x00-\x08\x0B\x0C\x0E-\x1F\x7F-\x9F]') {
                '{0}:{1}: control character 0x{2:X2}' -f $rel, ($n + 1), [int][char]$Matches[0]
            }
        }
    })
}

if ($hits) {
    $hits | ForEach-Object { Write-Output $_ }
    Write-Output "fork_hygiene_check: $(@($hits).Count) WSM identifier(s) found"
    exit 1
}
Write-Output 'fork_hygiene_check: clean'
exit 0
