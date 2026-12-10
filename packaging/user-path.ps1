# Adds or removes one folder in the user PATH (HKCU\Environment\Path), for the installer:
# wsm-setup.iss runs it with -Action Add on install and -Action Remove on uninstall, so `wsmac`
# works from any new console. Only entries equal to -Dir (case-insensitive, trailing backslash
# ignored) are touched; every other entry, empty ones and unexpanded %VARS% stay as they are.
# -SubKey (under HKCU) exists for the tests, which use a throwaway key.
param(
    [Parameter(Mandatory)][ValidateSet('Add', 'Remove')][string]$Action,
    [Parameter(Mandatory)][string]$Dir,
    [string]$SubKey = 'Environment'
)
$ErrorActionPreference = 'Stop'
$Dir = $Dir.TrimEnd('\')
if (-not $Dir -or $Dir.Contains(';') -or $Dir.Contains('"')) { throw "invalid folder for PATH: '$Dir'" }

$key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($SubKey)
try {
    $has = $key.GetValueNames() -contains 'Path'
    # Read unexpanded: writing back an expanded value would freeze the user's %VARS%.
    $old = if ($has) { [string]$key.GetValue('Path', '', 'DoNotExpandEnvironmentNames') } else { '' }
    $kind = if ($has) { $key.GetValueKind('Path') } else { [Microsoft.Win32.RegistryValueKind]::ExpandString }
    $entries = if ($old) { $old -split ';' } else { @() }
    $ours = { param($e) $e.TrimEnd('\') -ieq $Dir }

    if ($Action -eq 'Add') {
        if (@($entries | Where-Object { & $ours $_ }).Count) { exit 0 }
        $new = if (-not $old) { $Dir } elseif ($old.EndsWith(';')) { $old + $Dir } else { "$old;$Dir" }
    } else {
        $kept = @($entries | Where-Object { -not (& $ours $_) })
        if ($kept.Count -eq $entries.Count) { exit 0 }
        $new = $kept -join ';'
    }
    if ($new) { $key.SetValue('Path', $new, $kind) } else { $key.DeleteValue('Path', $false) }
} finally { $key.Close() }

# Tell running programs (Explorer, new consoles) that the environment changed (WM_SETTINGCHANGE).
Add-Type -Namespace WSMac -Name Env -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern System.IntPtr SendMessageTimeout(System.IntPtr hWnd, uint msg, System.UIntPtr wParam,
    string lParam, uint flags, uint timeout, out System.UIntPtr result);
'@
$r = [UIntPtr]::Zero
# HWND_BROADCAST, WM_SETTINGCHANGE, SMTO_ABORTIFHUNG, 5 s per window.
[void][WSMac.Env]::SendMessageTimeout([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, 'Environment', 0x0002, 5000, [ref]$r)
exit 0
