[Setup]
AppId=local.radiomic.RadioMic
AppName=RadioMic
AppVersion=1.1.0
DefaultDirName={autopf}\RadioMic
DisableDirPage=yes
UsePreviousAppDir=no
PrivilegesRequired=admin
MinVersion=10.0.22000
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
CloseApplications=yes
RestartApplications=no
OutputDir={#Output}
OutputBaseFilename={#PackageName}
Compression=lzma2
UninstallDisplayIcon={app}\radiomic.exe
#ifdef ReleaseSigning
SignTool=radiomicsign
SignedUninstaller=yes
#endif

[Files]
Source: "{#Stage}\RadioMicMic.inf"; Flags: dontcopy
Source: "{#Stage}\RadioMicMic.sys"; Flags: dontcopy
Source: "{#Stage}\RadioMicMic.cat"; Flags: dontcopy
Source: "{#Stage}\LICENSE.MS-PL"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\radiomic.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\device.exe"; DestDir: "{app}"; Flags: ignoreversion; AfterInstall: InstallDevice

[Icons]
Name: "{commonprograms}\RadioMic"; Filename: "{app}\radiomic.exe"

[Run]
Filename: "{app}\radiomic.exe"; Description: "Open RadioMic"; Flags: postinstall nowait skipifsilent runasoriginaluser

[Code]
var
  RestartForDevice: Boolean;

procedure RunDevice(Args: String);
var
  Status: Integer;
begin
  if not Exec(ExpandConstant('{app}\device.exe'), Args, ExpandConstant('{app}'), SW_HIDE,
              ewWaitUntilTerminated, Status) then
    RaiseException('Could not run RadioMic device setup. ' + SysErrorMessage(Status));
  if Status = 3010 then
    RestartForDevice := True
  else if Status <> 0 then
    RaiseException(Format('RadioMic device setup failed (0x%x). See Windows\INF\setupapi.dev.log.', [Status]));
end;

procedure InstallDevice;
begin
  ExtractTemporaryFile('RadioMicMic.inf');
  ExtractTemporaryFile('RadioMicMic.sys');
  ExtractTemporaryFile('RadioMicMic.cat');
  RunDevice('install "' + ExpandConstant('{tmp}\RadioMicMic.inf') + '"');
end;

function NeedRestart: Boolean;
begin
  Result := RestartForDevice;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    RunDevice('remove');
end;

function UninstallNeedRestart: Boolean;
begin
  Result := RestartForDevice;
end;
