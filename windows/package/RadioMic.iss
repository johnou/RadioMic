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
SetupMutex=Global\RadioMic.Setup
OutputDir={#Output}
OutputBaseFilename={#PackageName}
Compression=lzma2
UninstallDisplayIcon={app}\radiomic.exe
#ifdef ReleaseSigning
SignTool=radiomicsign
SignedUninstaller=yes
#endif

[Files]
Source: "{#Stage}\device.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\RadioMicMic.inf"; Flags: dontcopy
Source: "{#Stage}\RadioMicMic.sys"; Flags: dontcopy
Source: "{#Stage}\RadioMicMic.cat"; Flags: dontcopy
Source: "{#Stage}\LICENSE.MS-PL"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\radiomic.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{commonprograms}\RadioMic"; Filename: "{app}\radiomic.exe"

[Run]
Filename: "{app}\radiomic.exe"; Description: "Open RadioMic"; Flags: postinstall nowait skipifsilent runasoriginaluser; Check: CanOpenRadioMic

[Code]
const
  DeviceRestartRequired = 3010;
  DeviceRetryAfterRestart = 3017;
  CertUntrustedRoot = -2146762487;  { CERT_E_UNTRUSTEDROOT as a signed exit code }

var
  PrepareStarted: Boolean;
  DriverPrepared: Boolean;
  SetupInstalled: Boolean;
  DriverCommitted: Boolean;
  RestartForDevice: Boolean;

function RunDevice(Directory, Args: String): Integer;
var
  Status: Integer;
begin
  if not Exec(Directory + '\device.exe', Args, Directory, SW_HIDE,
              ewWaitUntilTerminated, Status) then
    RaiseException('Could not run RadioMic device setup. ' + SysErrorMessage(Status));
  Log(Format('RadioMic device setup "%s" returned 0x%x.', [Args, Status]));
  Result := Status;
end;

function DeviceError(Status: Integer): String;
begin
#ifndef ReleaseSigning
  if Status = CertUntrustedRoot then begin
    Result := 'Windows does not trust the test driver certificate (0x800B0109). ' +
      'On your Windows test PC, import the public signing certificate from this build ' +
      'into both Local Machine stores: Trusted Root Certification Authorities and Trusted Publishers. ' +
      'Then run setup again.';
    Exit;
  end;
#endif
  Result := Format('RadioMic device setup failed (0x%x). See Windows\INF\setupapi.dev.log.', [Status]);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Status: Integer;
begin
  Result := '';
  if DriverPrepared then
    Exit;

  try
    ExtractTemporaryFile('device.exe');
    ExtractTemporaryFile('RadioMicMic.inf');
    ExtractTemporaryFile('RadioMicMic.sys');
    ExtractTemporaryFile('RadioMicMic.cat');
    PrepareStarted := True;
    Status := RunDevice(ExpandConstant('{tmp}'), 'prepare "' + ExpandConstant('{tmp}\RadioMicMic.inf') + '"');
    if (Status = 0) or (Status = DeviceRestartRequired) then begin
      DriverPrepared := True;
      RestartForDevice := Status = DeviceRestartRequired;
    end else if Status = DeviceRetryAfterRestart then begin
      PrepareStarted := False;
      NeedsRestart := True;
      Result := 'Restart Windows, then run RadioMic Setup again.';
    end else
      Result := DeviceError(Status);
  except
    Result := GetExceptionMessage;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Status: Integer;
begin
  if CurStep = ssPostInstall then begin
    SetupInstalled := True;
    Status := RunDevice(ExpandConstant('{tmp}'), 'commit');
    if Status <> 0 then
      RaiseException(DeviceError(Status));
    DriverCommitted := True;
  end;
end;

procedure DeinitializeSetup;
var
  Status: Integer;
begin
  if PrepareStarted and not SetupInstalled then begin
    Status := RunDevice(ExpandConstant('{tmp}'), 'rollback');
    if Status = DeviceRetryAfterRestart then
      SuppressibleMsgBox('Restart Windows, then run RadioMic Setup again.', mbInformation, MB_OK, IDOK)
    else if Status <> 0 then
      RaiseException(DeviceError(Status));
  end;
end;

function CanOpenRadioMic: Boolean;
begin
  Result := DriverCommitted and not RestartForDevice;
end;

function NeedRestart: Boolean;
begin
  Result := RestartForDevice;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Status: Integer;
begin
  if CurUninstallStep = usUninstall then begin
    if CheckForMutexes('Global\RadioMic.Setup') then
      RaiseException('Close RadioMic Setup, then run uninstall again.');
    CreateMutex('Global\RadioMic.Setup');
    Status := RunDevice(ExpandConstant('{app}'), 'remove');
    RestartForDevice := Status = DeviceRestartRequired;
    if Status = DeviceRetryAfterRestart then
      RaiseException('Restart Windows, then run RadioMic uninstall again.');
    if (Status <> 0) and not RestartForDevice then
      RaiseException(DeviceError(Status));
  end;
end;

function UninstallNeedRestart: Boolean;
begin
  Result := RestartForDevice;
end;
