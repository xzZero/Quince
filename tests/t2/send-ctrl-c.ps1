# Sends Ctrl+C to the console of process -Pid (manual T2 helper for wsmac-conformance.ps1).
# Default: GenerateConsoleCtrlEvent, as a console delivers a Ctrl+C signal.
# -Keystroke: writes a Ctrl+C key press into the console's input, as a user typing it; this is
# what a raw-mode (PTY) ssh.exe reads.
# Runs in its own process because it detaches from its console to attach to the target's.
param([Parameter(Mandatory)][int]$ProcessId, [switch]$Keystroke)
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class CtrlC {
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool FreeConsole();
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool AttachConsole(uint pid);
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool SetConsoleCtrlHandler(IntPtr h, bool add);
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool GenerateConsoleCtrlEvent(uint ev, uint group);
    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern IntPtr CreateFileW(string n, uint access, uint share, IntPtr sa, uint disp, uint flags, IntPtr t);
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool CloseHandle(IntPtr h);
    [StructLayout(LayoutKind.Explicit, CharSet=CharSet.Unicode)]
    struct KeyRec {
        [FieldOffset(0)] public ushort EventType;
        [FieldOffset(4)] public int KeyDown;
        [FieldOffset(8)] public ushort Repeat;
        [FieldOffset(10)] public ushort VKey;
        [FieldOffset(12)] public ushort VScan;
        [FieldOffset(14)] public char Ch;
        [FieldOffset(16)] public uint Ctrl;
    }
    [DllImport("kernel32.dll", SetLastError=true)] static extern bool WriteConsoleInputW(IntPtr h, KeyRec[] r, uint n, out uint w);
    public static string Send(uint pid, bool key) {
        FreeConsole();
        if (!AttachConsole(pid)) return "AttachConsole failed: " + Marshal.GetLastWin32Error();
        if (!key) {
            SetConsoleCtrlHandler(IntPtr.Zero, true);   // this helper ignores its own Ctrl+C
            bool ok = GenerateConsoleCtrlEvent(0, 0);
            return ok ? "sent" : "GenerateConsoleCtrlEvent failed: " + Marshal.GetLastWin32Error();
        }
        IntPtr h = CreateFileW("CONIN$", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h == new IntPtr(-1)) return "CONIN$ failed: " + Marshal.GetLastWin32Error();
        var recs = new KeyRec[2];
        for (int i = 0; i < 2; ++i) {
            recs[i].EventType = 1; recs[i].KeyDown = i == 0 ? 1 : 0; recs[i].Repeat = 1;
            recs[i].VKey = 0x43; recs[i].VScan = 0x2E; recs[i].Ch = (char)3; recs[i].Ctrl = 0x0008;   // LEFT_CTRL_PRESSED
        }
        uint w;
        bool done = WriteConsoleInputW(h, recs, 2, out w);
        CloseHandle(h);
        return done ? "typed" : "WriteConsoleInput failed: " + Marshal.GetLastWin32Error();
    }
}
'@
$r = [CtrlC]::Send([uint32]$ProcessId, [bool]$Keystroke)
[IO.File]::AppendAllText("$env:TEMP\send-ctrl-c.log", "$(Get-Date -f o) pid $ProcessId $r`r`n")   # stdout is gone after FreeConsole
if ($r -in 'sent', 'typed') { exit 0 } else { exit 1 }
