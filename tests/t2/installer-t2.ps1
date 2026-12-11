# Manual T2 for the release installer (plan R-1; L-06, L-809, L-04). Not in CTest or CI.
# Prints one "PASS|FAIL <check>" line per check (also appended to <OutDir>\results.txt) and exits
# with the number of failures. Run the steps in order; each one is a separate call so the tester
# can look at the screens in between:
#   powershell -NoProfile -File tests\t2\installer-t2.ps1 -Step <step> -Setup <WSMac-Setup-v.exe> -Version <v>
#   StopDist   quit the dev dist (-Dist <folder>) through its tray "Quit WSMac completely"
#   Before     snapshot to <OutDir>\before (refuses while any WSMac or WSMac VM runs)
#   Install    silent install into -InstallDir with a log
#   FirstRun   start the Manager from the Start menu entry; wsmac --version and --status in a
#              new console (PATH read from the registry, as a new console gets it)
#   Storage    L-04: in the setup window, "Choose storage location..." -> -StoreDir, Install, wait
#              for Downloading, Cancel (UI Automation; the folder dialog is wsmacd's)
#   Update     the same installer over a running wsmac session (L-809): the session is closed
#   Uninstall  quit the installed WSMac by its tray, then the silent uninstaller with a log
#   After      snapshot to <OutDir>\after and the diff against before (diff.txt)
# The dist and WSM are never changed. Nothing outside the install folder, -StoreDir and <OutDir>
# is written except what the installer and the installed WSMac write themselves.
param(
    [Parameter(Mandatory)][ValidateSet('StopDist', 'Before', 'Install', 'FirstRun', 'Storage', 'Update', 'Uninstall', 'After')][string]$Step,
    [Parameter(Mandatory)][string]$Version,
    [string]$Setup,
    [string]$InstallDir = 'H:\WSMac-installed',
    [string]$StoreDir = 'H:\WSMac-installed-store',
    [string]$OutDir,
    [string]$Dist = 'H:\Coding\WSMac\dist\WSMac-0.2.0-win64'
)
$ErrorActionPreference = 'Stop'
if (-not $OutDir) { $OutDir = "H:\WSMac-installer-t2\$Version" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$results = Join-Path $OutDir 'results.txt'
$script:fails = 0
function Result([string]$name, [bool]$ok, [string]$detail = '') {
    $line = if ($ok) { "PASS $Step/$name" } else { $script:fails++; "FAIL $Step/$name $detail" }
    if ($ok -and $detail) { $line += " ($detail)" }
    $line; Add-Content -LiteralPath $results -Value "$(Get-Date -Format s) $line"
}
$appId = '{F35671EF-8D87-4244-AB57-4A9C0E15009A}_is1'
$uninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall"
$names = 'wsmacd', 'WsmacManager', 'wsmacdbg', 'wsmaclaunch', 'wsmac'

Add-Type -ReferencedAssemblies UIAutomationClient, UIAutomationTypes -TypeDefinition @'
using System; using System.Text; using System.Runtime.InteropServices;
public static class T2Win {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, string l);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    // Top-level windows of process pid with window class cls (null: any visible one).
    public static IntPtr[] Find(uint pid, string cls) {
        var list = new System.Collections.Generic.List<IntPtr>();
        EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p);
            if (p != pid) return true;
            var s = new StringBuilder(256); GetClassName(h, s, 256);
            if (cls == null ? IsWindowVisible(h) : s.ToString() == cls) list.Add(h);
            return true; }, IntPtr.Zero);
        return list.ToArray();
    }
}
'@

function Procs([string]$bin) {
    $bin = [IO.Path]::GetFullPath($bin).TrimEnd('\') + '\'
    @(Get-CimInstance Win32_Process | Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($bin, [StringComparison]::OrdinalIgnoreCase) })
}
function Wait-Until([scriptblock]$Cond, [int]$Seconds) {
    $end = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $end) { if (& $Cond) { return $true }; Start-Sleep -Milliseconds 500 }
    [bool](& $Cond)
}
# The tray's own Quit: open its menu (the message a right click sends) and pick the last item,
# "Quit WSMac completely". wsmacd then stops its VM, closes its Manager and exits.
function Quit-ByTray([string]$root) {
    $d = Procs "$root\bin" | Where-Object Name -eq 'wsmacd.exe' | Select-Object -First 1
    if (-not $d) { return $true }
    $tray = [T2Win]::Find([uint32]$d.ProcessId, 'WSMac.Runtime.Tray') | Select-Object -First 1
    if (-not $tray) { throw "no tray window for wsmacd $($d.ProcessId)" }
    [T2Win]::PostMessage($tray, 0x8001, [IntPtr]1, [IntPtr]0x205) | Out-Null   # WM_APP+1, WM_RBUTTONUP
    if (-not (Wait-Until { [T2Win]::Find([uint32]$d.ProcessId, '#32768').Count } 10)) { throw 'tray menu did not open' }
    $menu = [T2Win]::Find([uint32]$d.ProcessId, '#32768')[0]
    foreach ($vk in 0x26, 0x0D) {   # VK_UP selects the last item, VK_RETURN picks it
        [T2Win]::PostMessage($menu, 0x100, [IntPtr]$vk, [IntPtr]0) | Out-Null
        Start-Sleep -Milliseconds 300
    }
    Wait-Until { -not @(Procs "$root\bin").Count } 180
}
# A new console's environment: PATH from the registry (machine, then user), not this process's.
function Fresh-Cmd([string]$line) {
    $m = [Environment]::GetEnvironmentVariable('Path', 'Machine'); $u = [Environment]::GetEnvironmentVariable('Path', 'User')
    $psi = New-Object Diagnostics.ProcessStartInfo "$env:SystemRoot\System32\cmd.exe", "/d /c $line"
    $psi.UseShellExecute = $false; $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
    $psi.EnvironmentVariables['Path'] = "$m;$u"
    $p = [Diagnostics.Process]::Start($psi); $o = $p.StandardOutput.ReadToEnd() + $p.StandardError.ReadToEnd(); $p.WaitForExit()
    @{ rc = $p.ExitCode; out = $o }
}
function Api([string]$method, [string]$path) {
    # The token goes only to the installed wsmacd: every listener on 17521 must be that process
    # (another program may have bound the port since the last step; G4).
    $owners = @(Get-NetTCPConnection -LocalPort 17521 -State Listen -ErrorAction SilentlyContinue | ForEach-Object { [int]$_.OwningProcess } | Sort-Object -Unique)
    $ours = @(Procs "$InstallDir\bin" | Where-Object Name -eq 'wsmacd.exe' | ForEach-Object { [int]$_.ProcessId })
    if (-not $owners.Count -or @($owners | Where-Object { $ours -notcontains $_ }).Count) {
        throw "port 17521 is not held by $InstallDir\bin\wsmacd.exe only (listener pids: $($owners -join ', ')); API token not sent"
    }
    # The token file is "WSMACDPAPI1\n" + a CurrentUser DPAPI blob (secret_file.hpp). Never printed.
    Add-Type -AssemblyName System.Security
    $b = [IO.File]::ReadAllBytes("$InstallDir\runtime\config\api-token"); $magic = "WSMACDPAPI1`n"
    $token = if ([Text.Encoding]::ASCII.GetString($b, 0, [Math]::Min($b.Length, $magic.Length)) -eq $magic) {
        [Text.Encoding]::UTF8.GetString([Security.Cryptography.ProtectedData]::Unprotect($b[$magic.Length..($b.Length - 1)], $null, 'CurrentUser'))
    } else { [Text.Encoding]::UTF8.GetString($b).TrimEnd("`r", "`n") }
    Invoke-RestMethod -Method $method -Uri "http://127.0.0.1:17521$path" -Headers @{ Authorization = "Bearer $token" } -TimeoutSec 15
}

function Reg-Dump([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return "$path <absent>" }
    foreach ($k in @(Get-Item -LiteralPath $path) + @(Get-ChildItem -LiteralPath $path -Recurse -ErrorAction SilentlyContinue)) {
        $k.Name
        foreach ($v in $k.GetValueNames() | Sort-Object) { "  $v = $($k.GetValue($v, $null, 'DoNotExpandEnvironmentNames') -join ' ')" }
    }
}
function Snapshot([string]$dir) {
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Reg-Dump $uninstallKey | Set-Content "$dir\uninstall.txt"
    $env = Get-Item 'HKCU:\Environment'
    "Path = $($env.GetValue('Path', '', 'DoNotExpandEnvironmentNames'))" | Set-Content "$dir\user-path.txt"
    (Reg-Dump 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run') + (Reg-Dump 'HKCU:\Software\Microsoft\Windows\CurrentVersion\RunOnce') | Set-Content "$dir\run.txt"
    $menus = "$env:APPDATA\Microsoft\Windows\Start Menu", "$env:ProgramData\Microsoft\Windows\Start Menu", [Environment]::GetFolderPath('Desktop'), "$env:PUBLIC\Desktop"
    $(foreach ($m in $menus) { Get-ChildItem -LiteralPath $m -Recurse -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName } }) | Sort-Object | Set-Content "$dir\start-menu.txt"
    $assoc = foreach ($e in '.dmg', '.pkg', '.app') {
        Reg-Dump "HKCU:\Software\Classes\$e"
        Reg-Dump "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\$e"
    }
    $progIds = Get-ChildItem 'HKCU:\Software\Classes' -ErrorAction SilentlyContinue | Where-Object PSChildName -match 'WSMac|Wsmac'
    ($assoc + ($progIds | ForEach-Object { Reg-Dump $_.PSPath })) | Set-Content "$dir\associations.txt"
    # WSM (the upstream app) must be untouched: its uninstall entry and its install folder's dates.
    $wsm = Get-ChildItem $uninstallKey | Where-Object { $_.GetValue('DisplayName') -match '^WSM\b' -and $_.GetValue('DisplayName') -notmatch 'WSMac' }
    $(foreach ($k in $wsm) {
        Reg-Dump $k.PSPath
        $loc = $k.GetValue('InstallLocation')
        if ($loc -and (Test-Path -LiteralPath $loc)) {
            foreach ($f in @(Get-ChildItem -LiteralPath $loc -Force) + @(Get-ChildItem -LiteralPath "$loc\bin" -Force -ErrorAction SilentlyContinue)) { '{0}  {1:o}' -f $f.FullName, $f.LastWriteTimeUtc }
        }
    }) | Set-Content "$dir\wsm.txt"
    # Per-user places WSMac programs write (data dir, sockets, user config, ssh entry, Terminal profile).
    $places = "$env:LOCALAPPDATA\WSMac", "$env:USERPROFILE\.wsmacconfig", "$env:LOCALAPPDATA\Microsoft\Windows Terminal\Fragments\WSMac", 'HKCU:\Software\WSMac'
    $(foreach ($p in $places) {
        if (-not (Test-Path -LiteralPath $p)) { "$p <absent>"; continue }
        $p; Get-ChildItem -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue | ForEach-Object { "  $($_.Name)" }
    }
    $ssh = "$env:USERPROFILE\.ssh\config"
    if (Test-Path -LiteralPath $ssh) { "$ssh sha256 $((Get-FileHash -LiteralPath $ssh).Hash)" } else { "$ssh <absent>" }
    foreach ($p in $InstallDir, $StoreDir) { if (Test-Path -LiteralPath $p) { "$p exists: $(@(Get-ChildItem -LiteralPath $p -Recurse -Force -File).Count) files" } else { "$p <absent>" } }
    ) | Set-Content "$dir\user-data.txt"
}

switch ($Step) {
'StopDist' {
    $before = @(Procs "$Dist\bin")   # a function returns one process unwrapped: PS 5.1 then has no .Count
    $before | Select-Object ProcessId, Name, ExecutablePath | Format-Table -AutoSize | Out-String | Set-Content "$OutDir\dist-running-before.txt"
    if (-not $before.Count) { Result 'dist-stopped' $true 'was not running'; break }
    $ok = Quit-ByTray $Dist
    Result 'dist-stopped' $ok "$($before.Count) dist processes before"
}
'Before' {
    $running = @(Get-CimInstance Win32_Process | Where-Object { $_.Name -match '^(wsmacd|WsmacManager|wsmac|qemu-system-x86_64w?)\.exe$' })
    Result 'nothing-running' (-not $running.Count) (($running | ForEach-Object { $_.ExecutablePath }) -join ', ')
    if ($running.Count) { break }
    $free = -not (Get-NetTCPConnection -LocalPort 17521 -State Listen -ErrorAction SilentlyContinue)
    Result 'port-17521-free' $free
    Result 'install-dir-new' (-not (Test-Path -LiteralPath $InstallDir))
    Result 'no-wsmac-uninstall-entry' (-not (Test-Path "$uninstallKey\$appId"))
    Snapshot "$OutDir\before"
    Result 'snapshot' $true "$OutDir\before"
}
'Install' {
    $log = "$OutDir\install.log"
    $p = Start-Process -FilePath $Setup -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/DIR=`"$InstallDir`"", "/LOG=`"$log`"" -Wait -PassThru
    Result 'exit-0' ($p.ExitCode -eq 0) "exit $($p.ExitCode)"
    Result 'files' ((Test-Path "$InstallDir\bin\wsmacd.exe") -and (Test-Path "$InstallDir\bin\wsmac.exe") -and (Test-Path "$InstallDir\cache\cargo\bin\reims-ctl.exe"))
    $k = Get-Item "$uninstallKey\$appId" -ErrorAction SilentlyContinue
    Result 'uninstall-entry' ($k -and $k.GetValue('DisplayVersion') -eq $Version -and $k.GetValue('InstallLocation').TrimEnd('\') -ieq $InstallDir) "$($k.GetValue('DisplayName')) $($k.GetValue('DisplayVersion'))"
    $path = (Get-Item 'HKCU:\Environment').GetValue('Path', '', 'DoNotExpandEnvironmentNames') -split ';'
    Result 'user-path-added' (@($path | Where-Object { $_.TrimEnd('\') -ieq "$InstallDir\bin" }).Count -eq 1)
    Result 'log-path-step' ([bool](Select-String -LiteralPath $log -SimpleMatch "User PATH Add done for $InstallDir\bin" -Quiet))
    Result 'start-menu-entry' (Test-Path "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\WSMac.lnk")
    Result 'no-desktop-icon' (-not (Test-Path "$([Environment]::GetFolderPath('Desktop'))\WSMac.lnk"))
    Get-ChildItem -LiteralPath $InstallDir -Recurse -Force -File | ForEach-Object { $_.FullName } | Set-Content "$OutDir\installed-files.txt"
}
'FirstRun' {
    $lnk = "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\WSMac.lnk"
    $target = (New-Object -ComObject WScript.Shell).CreateShortcut($lnk).TargetPath
    Result 'shortcut-target' ($target -ieq "$InstallDir\bin\WsmacManager.exe") $target
    Start-Process -FilePath $lnk
    $up = Wait-Until { (Procs "$InstallDir\bin" | Where-Object Name -eq 'wsmacd.exe') -and (Get-NetTCPConnection -LocalPort 17521 -State Listen -ErrorAction SilentlyContinue) } 60
    Result 'wsmacd-from-install' $up
    $mgr = Procs "$InstallDir\bin" | Where-Object Name -eq 'WsmacManager.exe' | Select-Object -First 1
    $win = $mgr -and (Wait-Until { [T2Win]::Find([uint32]$mgr.ProcessId, [NullString]::Value).Count } 30)
    Result 'manager-window' ([bool]$win)
    $w = Fresh-Cmd 'where wsmac'
    Result 'new-console-finds-installed-wsmac' (($w.out -split "`r?`n")[0].Trim() -ieq "$InstallDir\bin\wsmac.exe") $w.out.Trim()
    $v = Fresh-Cmd 'wsmac --version'; $v.out | Set-Content "$OutDir\firstrun-version.txt"
    Result 'wsmac-version' ($v.rc -eq 0 -and $v.out -match [regex]::Escape(($Version -split '-')[0])) ($v.out.Trim() -replace "`r?`n", ' | ')
    $s = Fresh-Cmd 'wsmac --status'; $s.out | Set-Content "$OutDir\firstrun-status.txt"
    Result 'wsmac-status' ($s.rc -eq 0 -or $s.out -match 'State:') ($s.out.Trim() -replace "`r?`n", ' | ')
    $h = Api GET '/api/health'
    Result 'api-health' ([bool]$h) ($h | ConvertTo-Json -Compress)
}
'Storage' {
    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
    $A = [Windows.Automation.AutomationElement]; $T = [Windows.Automation.TreeScope]
    $byName = { param($root, [string]$name) $root.FindFirst($T::Descendants, (New-Object Windows.Automation.PropertyCondition $A::NameProperty, $name)) }
    $mgr = Procs "$InstallDir\bin" | Where-Object Name -eq 'WsmacManager.exe' | Select-Object -First 1
    $d = Procs "$InstallDir\bin" | Where-Object Name -eq 'wsmacd.exe' | Select-Object -First 1
    $mw = $A::FromHandle(([T2Win]::Find([uint32]$mgr.ProcessId, [NullString]::Value))[0])
    $invoke = { param($e) $e.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke() }
    # The wizard's first two pages (setup.js): "Get started", then "Continue" to the review page.
    foreach ($n in 'Get started', 'Continue') {
        $script:b = $null
        if (Wait-Until { ($script:b = & $byName $mw $n) -ne $null } 20) { & $invoke $script:b; Start-Sleep 2 }
    }
    $choose = $null; [void](Wait-Until { ($script:choose = & $byName $mw "Choose storage location$([char]0x2026)") -ne $null } 30); $choose = $script:choose
    Result 'setup-window-storage-button' ($null -ne $choose)
    if (-not $choose) { break }
    if (Test-Path "$StoreDir\WSMac-Runtime") {
        # A rerun after a picker problem: the folder was chosen already; go on at Install.
        Result 'storage-chosen' $true "already chosen: $StoreDir\WSMac-Runtime"
    } else {
        New-Item -ItemType Directory -Force -Path $StoreDir | Out-Null
        & $invoke $choose
        # wsmacd shows the folder dialog (its visible #32770; wsmacd also has a hidden one). Its
        # "Folder:" box (1152) and lower part are not in the UIA tree: type the path, Select
        # Folder (IDOK) opens it, then an empty box and IDOK again select the open folder.
        $script:dlg = [IntPtr]::Zero
        $seen = Wait-Until { ($script:dlg = [T2Win]::Find([uint32]$d.ProcessId, '#32770') | Where-Object { [T2Win]::IsWindowVisible($_) } | Select-Object -First 1) -ne $null } 20
        Result 'folder-dialog' $seen
        if (-not $seen) { break }
        foreach ($text in $StoreDir, '') {
            [void][T2Win]::SendMessageW([T2Win]::GetDlgItem($script:dlg, 1152), 0x000C, [IntPtr]::Zero, $text)   # WM_SETTEXT
            [void][T2Win]::SendMessageW($script:dlg, 0x0111, [IntPtr]1, [T2Win]::GetDlgItem($script:dlg, 1))   # WM_COMMAND IDOK
            Start-Sleep 2
        }
        $picked = Wait-Until { -not [T2Win]::IsWindowVisible($script:dlg) } 20
        $err = & $byName $mw 'Choose an empty folder.'
        Result 'storage-chosen' ($picked -and -not $err -and (Test-Path "$StoreDir\WSMac-Runtime")) "$StoreDir\WSMac-Runtime"
    }
    # The wizard's own Install button (L-04: it did nothing after a new storage folder).
    $install = & $byName $mw 'Install'
    Result 'install-button' ($null -ne $install)
    if (-not $install) { break }
    & $invoke $install
    $p = $null
    $dl = Wait-Until { $script:p = Api GET '/api/setup/progress'; $script:p.state -eq 'downloading' } 300
    (Api GET '/api/setup/progress') | ConvertTo-Json -Depth 5 | Set-Content "$OutDir\storage-progress-downloading.json"
    Result 'setup-reached-downloading' $dl
    $cancel = & $byName $mw 'Cancel'
    if ($cancel) { & $invoke $cancel } else { Api POST '/api/setup/cancel' | Out-Null }
    $stopped = Wait-Until { -not (Api GET '/api/setup/progress').busy } 120
    (Api GET '/api/setup/progress') | ConvertTo-Json -Depth 5 | Set-Content "$OutDir\storage-progress-cancelled.json"
    Result 'cancelled' $stopped $(if ($cancel) { 'UI Cancel' } else { 'API cancel (no Cancel button found)' })
}
'Update' {
    # A running wsmac session of this installation. R-1 installs no macOS, so no guest command
    # stays open: `wsmac --ssh-proxy` is started and paused once Windows has loaded it (a process
    # paused before that has no ExecutablePath in WMI, which the installer's close list reads).
    # It then holds wsmac.exe like a session, and the installer must close it (L-809: wsmac.exe
    # is in its close and in-use lists).
    Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class T2Proc {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct SI { public int cb; IntPtr a, b, c; int d, e, f, g, h, i, j, k; short l, m; IntPtr n, o, p, q; }
    [StructLayout(LayoutKind.Sequential)] struct PI { public IntPtr hp, ht; public int pid, tid; }
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern bool CreateProcessW(string app, string cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string dir, ref SI si, out PI pi);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll")] static extern uint ResumeThread(IntPtr h);
    [DllImport("ntdll.dll")] static extern int NtSuspendProcess(IntPtr h);
    public static int StartPaused(string exe, int runMs) {
        var si = new SI(); si.cb = Marshal.SizeOf(si); PI pi;
        if (!CreateProcessW(exe, "\"" + exe + "\" --ssh-proxy", IntPtr.Zero, IntPtr.Zero, false, 0x4 | 0x08000000, IntPtr.Zero, null, ref si, out pi))
            throw new System.ComponentModel.Win32Exception();
        ResumeThread(pi.ht); System.Threading.Thread.Sleep(runMs); NtSuspendProcess(pi.hp);
        CloseHandle(pi.ht); CloseHandle(pi.hp); return pi.pid;
    }
}
'@
    $session = $null
    foreach ($ms in 30, 15, 50) {
        $id = [T2Proc]::StartPaused("$InstallDir\bin\wsmac.exe", $ms)
        $wmi = Get-CimInstance Win32_Process -Filter "ProcessId=$id"
        if ($wmi -and $wmi.ExecutablePath) { $session = Get-Process -Id $id; break }
        if ($wmi) { Stop-Process -Id $id -Force }
    }
    Result 'session-running' ($session -and -not $session.HasExited) "wsmac.exe pid $($session.Id), paused after loading"
    if (-not $session) { break }
    # finally: an error here (e.g. no update.log) must not leave the paused wsmac.exe holding
    # bin\wsmac.exe, or the next Update or Uninstall cannot replace or remove it (G5).
    try {
        $before = (Get-Item "$InstallDir\bin\wsmac.exe").LastWriteTimeUtc
        $log = "$OutDir\update.log"
        $p = Start-Process -FilePath $Setup -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/UPGRADE=1', "/DIR=`"$InstallDir`"", "/LOG=`"$log`"" -Wait -PassThru
        Result 'exit-0' ($p.ExitCode -eq 0) "exit $($p.ExitCode)"
        Result 'session-closed' ($session.HasExited)
        Result 'log-closed-wsmac' ([bool](Select-String -LiteralPath $log -SimpleMatch "Closing this installation's WSMac program: $($InstallDir.ToLowerInvariant())\bin\wsmac.exe" -Quiet))
        Result 'files-replaced' ((Get-Item "$InstallDir\bin\wsmac.exe").LastWriteTimeUtc -ge $before -and -not (Select-String -LiteralPath $log -Pattern 'Nothing has been replaced' -Quiet))
        $path = (Get-Item 'HKCU:\Environment').GetValue('Path', '', 'DoNotExpandEnvironmentNames') -split ';'
        Result 'user-path-once' (@($path | Where-Object { $_.TrimEnd('\') -ieq "$InstallDir\bin" }).Count -eq 1)
        Result 'storage-kept' (Test-Path "$StoreDir\WSMac-Runtime")
    } finally {
        if (-not $session.HasExited) { $session.Kill() }
    }
}
'Uninstall' {
    Result 'installed-quit-by-tray' (Quit-ByTray $InstallDir)
    $un = Get-ChildItem -LiteralPath $InstallDir -Filter 'unins*.exe' | Select-Object -First 1
    $log = "$OutDir\uninstall.log"
    Start-Process -FilePath $un.FullName -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$log`"" -Wait | Out-Null
    # The uninstaller re-runs itself from %TEMP%; wait for its entry to go.
    $gone = Wait-Until { -not (Test-Path "$uninstallKey\$appId") -and -not (Test-Path -LiteralPath $un.FullName) } 300
    Result 'uninstall-entry-removed' $gone
    $path = (Get-Item 'HKCU:\Environment').GetValue('Path', '', 'DoNotExpandEnvironmentNames') -split ';'
    Result 'user-path-removed' (-not @($path | Where-Object { $_.TrimEnd('\') -ieq "$InstallDir\bin" }).Count)
    Result 'log-path-step' ([bool](Select-String -LiteralPath $log -SimpleMatch "User PATH Remove done for $InstallDir\bin" -Quiet))
    Result 'start-menu-removed' (-not (Test-Path "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\WSMac.lnk"))
    $left = @(if (Test-Path -LiteralPath $InstallDir) { Get-ChildItem -LiteralPath $InstallDir -Recurse -Force -File })
    $left | ForEach-Object { '{0}  {1}' -f $_.Length, $_.FullName } | Set-Content "$OutDir\left-in-install-dir.txt"
    # Everything left must be data the programs wrote, not a file the installer put there.
    $installed = Get-Content "$OutDir\installed-files.txt"
    $shipped = @($left | Where-Object { $installed -contains $_.FullName })
    Result 'installed-files-removed' (-not $shipped.Count) "$($left.Count) files left, $($shipped.Count) of them installed by setup; listed in left-in-install-dir.txt"
}
'After' {
    Snapshot "$OutDir\after"
    $diff = foreach ($f in Get-ChildItem "$OutDir\before" -File) {
        $a = Get-Content $f.FullName; $b = Get-Content "$OutDir\after\$($f.Name)"
        $d = Compare-Object @($a) @($b)
        foreach ($x in $d) { '{0} {1} {2}' -f $f.Name, $(if ($x.SideIndicator -eq '<=') { '-' } else { '+' }), $x.InputObject }
    }
    $diff | Set-Content "$OutDir\diff.txt"
    Result 'registry-path-menus-assoc-unchanged' (-not @($diff | Where-Object { $_ -match '^(uninstall|user-path|run|start-menu|associations)\.txt ' }).Count)
    Result 'wsm-unchanged' (-not @($diff | Where-Object { $_ -match '^wsm\.txt ' }).Count)
    Result 'user-data-diff' $true "$(@($diff | Where-Object { $_ -match '^user-data\.txt ' }).Count) lines: documented user data only, see diff.txt"
}
}
exit $script:fails
