[Setup]
AppId=local.radiomic.RadioMic
AppName=RadioMic
AppVersion=1.2.0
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
OutputBaseFilename=RadioMic-x64
Compression=lzma2
UninstallDisplayIcon={app}\radiomic.exe
#ifdef ReleaseSigning
SignTool=radiomicsign
SignedUninstaller=yes
#endif

[Files]
Source: "{#Stage}\radiomic.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{commonprograms}\RadioMic"; Filename: "{app}\radiomic.exe"

[Run]
Filename: "{app}\radiomic.exe"; Description: "Open RadioMic"; Flags: postinstall nowait skipifsilent runasoriginaluser

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if FileExists(ExpandConstant('{app}\device.exe')) then
    Result := 'Close this installer and quit RadioMic. Uninstall the older RadioMic driver edition from Windows Settings > Apps > Installed apps, then run this installer again.';
end;
