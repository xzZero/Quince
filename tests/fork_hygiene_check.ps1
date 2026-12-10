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
    '/api/provision/', '/api/template/save', 'GuestBridge', 'provision-guest.ps1'
)
# WSM's environment variables again, case-insensitively (GetEnvironmentVariable ignores case), but
# only where a name is quoted or expanded, so C++ identifiers such as wsm_root do not match.
$envPattern = '(?i)(?:(?<!\x5c)["'']|%|\$\{?|env:)WSM_(?:ROOT|QMP_SOCKET|STREAM_SCREENDUMPS|SHARE_LOG)\b'

$hits = foreach ($file in Get-ChildItem -Path $dirs -Recurse -File -Include $include) {
    if ($file.FullName -eq $self) { continue }
    @(Select-String -LiteralPath $file.FullName -SimpleMatch -Pattern $patterns -CaseSensitive) +
    @(Select-String -LiteralPath $file.FullName -Pattern $envPattern) |
        Sort-Object LineNumber -Unique |
        ForEach-Object { '{0}:{1}: {2}' -f $_.Path.Substring($Root.Length + 1), $_.LineNumber, $_.Line.Trim() }
}

# The release workflow downloads WSM 0.2.6's published installer (SHA-256 pinned) for its
# runtime binaries; that one upstream URL is intended, not a shared identifier.
$hits = @($hits | Where-Object { $_ -notmatch '^\.github\\workflows\\release\.yml:\d+: WSM_SETUP_URL: https://github\.com/mxhm11cr/WSM/releases/download/v[0-9.]+/WSM-Setup-[0-9.]+\.exe$' })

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

if ($hits) {
    $hits | ForEach-Object { Write-Output $_ }
    Write-Output "fork_hygiene_check: $(@($hits).Count) WSM identifier(s) found"
    exit 1
}
Write-Output 'fork_hygiene_check: clean'
exit 0
