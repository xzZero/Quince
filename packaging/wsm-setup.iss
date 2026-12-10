; Build with ISCC /DMyAppVersion="<version>" [/DStageDir="..."] wsm-setup.iss
; No default: a default drifted from CMakeLists.txt after a version bump (L-16).
#ifndef MyAppVersion
  #error Pass /DMyAppVersion=<version in CMakeLists.txt>; packaging/build-release.ps1 -Iscc does
#endif
#ifndef AppIdValue
  #define AppIdValue "{{F35671EF-8D87-4244-AB57-4A9C0E15009A}"
#endif
#ifndef StageDir
  #define StageDir SourcePath + "..\dist\WSMac-" + MyAppVersion + "-win64"
#endif
#ifndef OutputName
  #define OutputName "WSMac-Setup-" + MyAppVersion
#endif

[Setup]
AppId={#AppIdValue}
AppName=WSMac
AppVersion={#MyAppVersion}
AppPublisher=xzZero
DefaultDirName={localappdata}\Programs\WSMac
DefaultGroupName=WSMac
UsePreviousAppDir=yes
DisableProgramGroupPage=yes
DisableReadyPage=no
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#SourcePath}..\dist
OutputBaseFilename={#OutputName}
SetupIconFile={#SourcePath}..\assets\brand\wsm.ico
UninstallDisplayIcon={app}\bin\WsmacManager.exe
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
; Do not let Restart Manager shut down a VM or restart an old daemon mid-upgrade.
CloseApplications=no
RestartApplications=no

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourcePath}user-path.ps1"; DestDir: "{app}\setup"; Flags: ignoreversion

[UninstallDelete]
; The Manager's WebView2 profile only (owner decision 2026-12-10). logs\ and runtime\config\ are
; user data and stay (L-06); packaging-tests.ps1 checks this is the only entry.
Type: filesandordirs; Name: "{app}\cache\webview2"

#ifndef UpgradeSmokeTest
[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Additional shortcuts:"; Flags: unchecked
[Icons]
Name: "{autoprograms}\WSMac"; Filename: "{app}\bin\WsmacManager.exe"; WorkingDir: "{app}\bin"
Name: "{autodesktop}\WSMac"; Filename: "{app}\bin\WsmacManager.exe"; WorkingDir: "{app}\bin"; Tasks: desktopicon
[Run]
Filename: "{app}\bin\WsmacManager.exe"; Description: "Launch WSMac"; Flags: nowait postinstall skipifsilent unchecked
#endif

[Code]
var
  ConfirmedDirectory: String;
  RegisteredDirectory: String;

function NormalPath(Path: String): String;
begin
  Result := Lowercase(RemoveBackslashUnlessRoot(ExpandFileName(Path)));
end;

function ExistingInstallation: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\bin\wsmacd.exe')) or
    FileExists(ExpandConstant('{app}\bin\WsmacManager.exe')) or
    ((RegisteredDirectory <> '') and
     (NormalPath(RegisteredDirectory) = NormalPath(ExpandConstant('{app}'))));
end;

procedure InitializeWizard;
var
  Key, Id: String;
begin
  Id := '{#AppIdValue}';
  StringChangeEx(Id, '{{', '{', True);
  Key := 'Software\Microsoft\Windows\CurrentVersion\Uninstall\' + Id + '_is1';
  if not RegQueryStringValue(HKCU, Key, 'Inno Setup: App Path', RegisteredDirectory) then
    RegQueryStringValue(HKLM, Key, 'Inno Setup: App Path', RegisteredDirectory);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID <> wpReady then exit;
  if (RegisteredDirectory <> '') and
     (NormalPath(RegisteredDirectory) <> NormalPath(ExpandConstant('{app}'))) then begin
    SuppressibleMsgBox('WSMac is already installed at ' + RegisteredDirectory + '.' + #13#10 +
      'Update that installation to keep using its macOS runtime and avoid running conflicting copies.',
      mbError, MB_OK, IDOK);
    Result := False;
    exit;
  end;
  if ExistingInstallation and (ConfirmedDirectory <> NormalPath(ExpandConstant('{app}'))) then begin
    if WizardSilent then
      Result := ExpandConstant('{param:UPGRADE|0}') = '1'
    else
      Result := MsgBox('An existing WSMac installation was found.' + #13#10#13#10 +
        'Update or repair it by replacing its program files?' + #13#10#13#10 +
        'Your macOS runtime, installed Mac apps, passwords and settings will be kept.' + #13#10 +
        'WSMac Manager and its background service will close during the update. Stop the macOS runtime in WSMac Settings first.',
        mbConfirmation, MB_YESNO or MB_DEFBUTTON1) = IDYES;
    if Result then ConfirmedDirectory := NormalPath(ExpandConstant('{app}'));
  end;
end;

function FileInUse(const FileName: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if not FileExists(FileName) then exit;
  try
    Stream := TFileStream.Create(FileName, fmOpenReadWrite or fmShareDenyNone);
    Stream.Free;
  except
    Result := True;
  end;
end;

function CloseInstalledPrograms: Boolean;
var
  Locator, Services, Processes, Process: Variant;
  I, Code: Integer;
  FileName, TargetBin: String;
begin
  Result := False;
  TargetBin := NormalPath(ExpandConstant('{app}\bin')) + '\';
  try
    Locator := CreateOleObject('WbemScripting.SWbemLocator');
    Services := Locator.ConnectServer('', 'root\CIMV2');
    Processes := Services.ExecQuery('SELECT ExecutablePath, ProcessId FROM Win32_Process WHERE ' +
      'Name="wsmacd.exe" OR Name="WsmacManager.exe" OR Name="wsmacdbg.exe" OR Name="wsmaclaunch.exe" OR Name="wsmac.exe"');
    for I := 0 to Processes.Count - 1 do begin
      Process := Processes.ItemIndex(I);
      if not VarIsNull(Process.ExecutablePath) then begin
        FileName := NormalPath(Process.ExecutablePath);
        if (FileName = TargetBin + 'wsmacd.exe') or
           (FileName = TargetBin + 'wsmacmanager.exe') or
           (FileName = TargetBin + 'wsmacdbg.exe') or
           (FileName = TargetBin + 'wsmaclaunch.exe') or
           (FileName = TargetBin + 'wsmac.exe') then begin
          Log('Closing this installation''s WSMac program: ' + FileName);
          Code := Process.Terminate(0);
          if Code <> 0 then exit;
        end;
      end;
    end;
    Result := True;
  except
    Log('Could not close WSMac programs automatically: ' + GetExceptionMessage);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  I: Integer;
begin
  Result := '';
  if not ExistingInstallation then exit;
  if ConfirmedDirectory <> NormalPath(ExpandConstant('{app}')) then begin
    Result := 'The update was not confirmed. Existing files have not been replaced.';
    exit;
  end;
  if FileInUse(ExpandConstant('{app}\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe')) or
     FileInUse(ExpandConstant('{app}\runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64w.exe')) or
     FileInUse(ExpandConstant('{app}\runtime\reims-ctl\qemu\current\bin\qemu-img.exe')) or
     FileInUse(ExpandConstant('{app}\cache\cargo\bin\reims-ctl.exe')) or
     FileInUse(ExpandConstant('{app}\cache\cargo\bin\reims-util.exe')) then begin
    Result := 'The macOS runtime or its installation is still running. Save your Mac documents, stop macOS in WSMac Settings and close setup, then try again. Nothing has been replaced.';
    exit;
  end;
  if not CloseInstalledPrograms then begin
    Result := 'Close WSMac Manager and its background service, then try again. Nothing has been replaced.';
    exit;
  end;
  for I := 0 to 19 do begin
    if not FileInUse(ExpandConstant('{app}\bin\wsmacd.exe')) and
       not FileInUse(ExpandConstant('{app}\bin\WsmacManager.exe')) and
       not FileInUse(ExpandConstant('{app}\bin\wsmacdbg.exe')) and
       not FileInUse(ExpandConstant('{app}\bin\wsmaclaunch.exe')) and
       not FileInUse(ExpandConstant('{app}\bin\wsmac.exe')) then exit;
    Sleep(100);
  end;
  Result := 'WSMac is still closing. Please try again in a moment. Nothing has been replaced.';
end;

// bin\ on the user PATH, so `wsmac` works from any new console. user-path.ps1 touches only
// this entry and broadcasts WM_SETTINGCHANGE (tested in packaging\tests\packaging-tests.ps1).
// A failure does not stop setup, but it is logged and shown (L-809).
procedure EditUserPath(const Action: String);
var
  Code: Integer;
  Ok: Boolean;
  Dir: String;
begin
  Dir := ExpandConstant('{app}\bin');
  Ok := Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\setup\user-path.ps1') +
    '" -Action ' + Action + ' -Dir "' + Dir + '"', '', SW_HIDE, ewWaitUntilTerminated, Code);
  if Ok and (Code = 0) then begin
    Log('User PATH ' + Action + ' done for ' + Dir);
    exit;
  end;
  if not Ok then Code := -1;
  Log('WARNING: user PATH ' + Action + ' failed (code ' + IntToStr(Code) + ') for ' + Dir);
  if Action = 'Add' then
    SuppressibleMsgBox('WSMac is installed, but its folder could not be added to your PATH (code ' + IntToStr(Code) + ').' + #13#10 +
      'To use the wsmac command, add this folder to your user PATH yourself:' + #13#10 + Dir,
      mbInformation, MB_OK, IDOK)
  else
    SuppressibleMsgBox('WSMac could not remove its folder from your PATH (code ' + IntToStr(Code) + ').' + #13#10 +
      'You can remove this entry from your user PATH yourself:' + #13#10 + Dir,
      mbInformation, MB_OK, IDOK);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then EditUserPath('Add');
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then EditUserPath('Remove');
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo,
  MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := MemoDirInfo;
  if ExistingInstallation then
    Result := 'Update/repair existing WSMac program files.' + NewLine +
      'Keep the macOS runtime, Mac apps and settings.' + NewLine + NewLine + Result;
  Result := Result + NewLine + MemoGroupInfo + NewLine + MemoTasksInfo;
end;
