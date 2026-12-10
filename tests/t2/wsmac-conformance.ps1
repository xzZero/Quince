# Manual T2 conformance for wsmac.exe on a real WSMac guest (P2 B4, E3). Not in CTest or CI.
# Prints one "PASS|FAIL <case>" line per case and exits with the number of failures.
#   powershell -NoProfile -File tests/t2/wsmac-conformance.ps1 -Wsmac <path to wsmac.exe> [-Cases 1,2,5]
# Run it from a folder outside the shares (or inside one) as the case needs; cases use guest paths.
# Case 10 needs Node in the guest and tests/t2/fixtures/devserver copied to ~/devserver.
# Case 11 restarts the VM. Case 12 (F2) writes only under a temp WSMAC_TEST_PROFILE_DIR, never ~/.ssh.
param([Parameter(Mandatory)][string]$Wsmac, [string]$Cases = '1,2,3,4,5,6,7,8,9,10,12')   # a string: -File passes one word
$ErrorActionPreference = 'Continue'
$caseList = $Cases -split ',' | ForEach-Object { [int]$_ }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
# Children inherit "ignore Ctrl+C"; a Git Bash parent sets it, and wsmac's handler then never runs.
# A user's console does not, so clear it here before starting wsmac.
Add-Type -Name Con -Namespace T2 -MemberDefinition '[DllImport("kernel32.dll")] public static extern bool SetConsoleCtrlHandler(System.IntPtr h, bool add);'
[T2.Con]::SetConsoleCtrlHandler([IntPtr]::Zero, $false) | Out-Null
$script:fails = 0
function Result([string]$name, [bool]$ok, [string]$detail = '') {
    if ($ok) { "PASS $name" } else { $script:fails++; "FAIL $name $detail" }
}
# stdout only: the not-shared hint and other notes go to stderr.
function Run([string[]]$a) { $out = & $Wsmac @a 2>$null | Out-String; @{ rc = $LASTEXITCODE; out = $out } }

# Starts wsmac with its own hidden console (pipe mode: stdio redirected) or a new console window
# (PTY mode). Returns the process.
function Start-Wsmac([string[]]$a, [bool]$pty) {
    if ($pty) { return Start-Process -FilePath $Wsmac -ArgumentList $a -PassThru }
    $psi = New-Object Diagnostics.ProcessStartInfo $Wsmac, ($a -join ' ')
    $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true
    $psi.RedirectStandardInput = $true; $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true
    [Diagnostics.Process]::Start($psi)
}
function CtrlC([int]$procId, [bool]$key) {
    $a = @('-NoProfile', '-File', "$here\send-ctrl-c.ps1", '-ProcessId', $procId)
    if ($key) { $a += '-Keystroke' }
    (Start-Process powershell -ArgumentList $a -Wait -PassThru -WindowStyle Hidden).ExitCode
}
function Interrupt-Case([string]$name, [bool]$pty) {
    $marker = 100 + (Get-Random -Maximum 800)   # a unique sleep, so pgrep finds only this one
    $p = Start-Wsmac @('sleep', "$marker") $pty
    $up = $false
    # Separate words: since L-323 wsmac quotes each argument for the guest shell, so one word
    # "pgrep -f '...'" would be looked up as a command name (rc 127).
    $pgrep = @('pgrep', '-f', "^sleep $marker`$")
    for ($i = 0; $i -lt 30 -and -not $up; $i++) { Start-Sleep 1; $up = (Run $pgrep).rc -eq 0 }
    $sent = CtrlC $p.Id $pty
    $exited = $p.WaitForExit(10000)
    $rc = if ($exited) { $p.ExitCode } else { 'running' }
    if (-not $exited) { $p.Kill() }
    Start-Sleep 2
    $orphan = (Run $pgrep).rc
    Result $name ($up -and $sent -eq 0 -and $exited -and $rc -eq 130 -and $orphan -eq 1) "(up=$up sent=$sent rc=$rc pgrep=$orphan)"
}

foreach ($c in $caseList) {
    switch ($c) {
        1 { $r = Run @('uname', '-a'); Result '1 uname -a' ($r.rc -eq 0 -and $r.out -match 'Darwin' -and $r.out -match 'x86_64') $r.out.Trim() }
        2 {
            $a = (Run @('exit', '0')).rc; $b = (Run @('false')).rc; $n = (Run @('nosuchcmd_xyz')).rc
            Result '2 exit codes 0/1/127' ($a -eq 0 -and $b -eq 1 -and $n -eq 127) "($a/$b/$n)"
        }
        3 { $o = 'x' | & $Wsmac cat; Result '3 echo x | wsmac cat' ($LASTEXITCODE -eq 0 -and "$o".Trim() -eq 'x') "($LASTEXITCODE '$o')" }
        4 {
            # cmd's binary-safe redirection: PowerShell 5 pipes would re-encode the bytes.
            $in = Join-Path $env:TEMP 'wsmac-t2-in.bin'; $out = Join-Path $env:TEMP 'wsmac-t2-out.bin'
            $bytes = New-Object byte[] 1048576; (New-Object Random).NextBytes($bytes); [IO.File]::WriteAllBytes($in, $bytes)
            cmd /c "`"$Wsmac`" cat < `"$in`" > `"$out`""
            $rc = $LASTEXITCODE
            $same = (Get-FileHash $in).Hash -eq (Get-FileHash $out).Hash
            Remove-Item $in, $out -ErrorAction SilentlyContinue
            Result '4 1 MiB binary round trip' ($rc -eq 0 -and $same) "(rc=$rc same=$same)"
        }
        5 { Interrupt-Case '5 Ctrl+C pipe mode' $false }
        6 { Interrupt-Case '6 Ctrl+C PTY mode' $true }
        7 {
            $p = Start-Wsmac @('sleep', '300') $false
            $states = @()
            for ($i = 0; $i -lt 5; $i++) { Start-Sleep 60; $states += ((Run @('--status')).out -split "`n")[0].Trim() }
            $p.WaitForExit(60000) | Out-Null
            Result '7 VM stays up during a 300 s session' (($states | Where-Object { $_ -match 'paused|stopped' }).Count -eq 0) ($states -join ', ')
        }
        8 { $r = Run @('-u', 'root', 'id', '-u'); Result '8 -u root id -u' ($r.rc -eq 0 -and $r.out.Trim() -eq '0') $r.out.Trim() }
        9 {
            $r = Run @('-e', 'printf', '%s|', 'a b', '$HOME')
            Result '9 -e without shell' ($r.rc -eq 0 -and $r.out.Trim() -eq 'a b|$HOME|') $r.out.Trim()
        }
        { $_ -in 10, 11 } {
            if ($c -eq 11) { Run @('--shutdown') | Out-Null; Run @('true') | Out-Null }
            $p = Start-Wsmac @('--cd', '~/devserver', 'npm', 'run', 'dev') $false
            $body = $null
            # Right after a boot, the first node start took about 2.5 min on the test VM (L-229).
            $wait = if ($c -eq 11) { 300 } else { 30 }
            for ($i = 0; $i -lt $wait -and -not $body; $i++) {
                Start-Sleep 1
                # PowerShell 5 gives byte[] when the reply has no Content-Type (the fixture sends none).
                try { $body = [Text.Encoding]::UTF8.GetString([byte[]](Invoke-WebRequest -UseBasicParsing -TimeoutSec 3 http://localhost:3000).Content) } catch {}
            }
            $listed = (Run @('--status')).out -match 'Forwarded ports:.*\b3000\b'
            CtrlC $p.Id $false | Out-Null
            $p.WaitForExit(10000) | Out-Null
            $gone = $false
            for ($i = 0; $i -lt 15 -and -not $gone; $i++) { Start-Sleep 1; $gone = (Run @('--status')).out -notmatch '\b3000\b' }
            $refused = $false
            try { Invoke-WebRequest -UseBasicParsing -TimeoutSec 3 http://localhost:3000 | Out-Null } catch { $refused = $true }
            Result "$c localhost:3000 forward" ("$body" -match 'wsmac devserver' -and $listed -and $gone -and $refused) "(body=$([bool]$body) listed=$listed gone=$gone refused=$refused)"
        }
        12 {
            # F2 incident: the known folders ignore USERPROFILE, so only this override keeps the
            # real ~/.ssh/config out of the test. Its state is compared before and after.
            $real = Join-Path ([Environment]::GetFolderPath('UserProfile')) '.ssh'
            $stamp = { Get-ChildItem -Force $real -ErrorAction SilentlyContinue | ForEach-Object { "$($_.Name)=$($_.LastWriteTimeUtc.Ticks)" } }
            $before = (& $stamp) -join ';'
            $fake = Join-Path $env:TEMP "wsmac-t2-profile-$PID"
            $env:WSMAC_TEST_PROFILE_DIR = $fake
            try {
                $add = (Run @('--integrate')).rc
                $cfg = Join-Path $fake '.ssh\config'
                $frag = Join-Path $fake 'AppData\Local\Microsoft\Windows Terminal\Fragments\WSMac\wsmac.json'
                $written = (Test-Path $cfg) -and (Test-Path $frag)
                $uname = (& ssh -F $cfg -o BatchMode=yes wsmac uname 2>$null | Out-String).Trim()
                $del = (Run @('--integrate', '--remove')).rc
                $gone = -not (Test-Path $cfg) -and -not (Test-Path $frag)
            } finally {
                Remove-Item Env:WSMAC_TEST_PROFILE_DIR
                Remove-Item -Recurse -Force $fake -ErrorAction SilentlyContinue
            }
            $same = ((& $stamp) -join ';') -eq $before
            Result '12 --integrate, ssh wsmac, --remove' ($add -eq 0 -and $written -and $uname -eq 'Darwin' -and $del -eq 0 -and $gone -and $same) "(add=$add written=$written uname=$uname remove=$del gone=$gone real-untouched=$same)"
        }
    }
}
exit $script:fails
