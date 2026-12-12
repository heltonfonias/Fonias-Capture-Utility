#ifndef AppVersion
  #define VersionFile FileOpen(SourcePath + "..\VERSION")
  #define AppVersion Trim(FileRead(VersionFile))
  #expr FileClose(VersionFile)
#endif
#ifndef PackageDir
  #define PackageDir "..\build\package"
#endif

[Setup]
AppId={{1A7E023E-35CE-4192-9FED-F7D77BED5DEA}
AppName=Fonias Capture Utility
AppVersion={#AppVersion}
AppPublisher=Fonias Capture Utility
AppPublisherURL=https://github.com/heltonfonias/Fonias-Capture-Utility
DefaultDirName={commonpf64}\Fonias Capture Utility
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
AppMutex=Local\FoniasCaptureUtility.Controller.v1,Global\FoniasCaptureUtility.Setup
SetupIconFile=..\assets\fonias.ico
UninstallDisplayIcon={app}\FoniasCaptureUtility.exe
WizardStyle=modern dynamic
WizardSmallImageFile=..\assets\installer-mark.png
WizardSmallImageFileDynamicDark=..\assets\installer-mark.png
CloseApplications=yes
RestartApplications=no
Compression=lzma2
SolidCompression=yes
OutputDir=..\build
OutputBaseFilename=Fonias-Capture-Setup-win-x64

[Files]
Source: "{#PackageDir}\FoniasCaptureUtility.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PackageDir}\FoniasCameraSetup.exe"; DestDir: "{app}"; Flags: ignoreversion
; A running camera client can keep the previous DLL loaded during an upgrade.
Source: "{#PackageDir}\FoniasVirtualCamera.dll"; DestDir: "{app}\camera\{#AppVersion}"; Flags: onlyifdoesntexist regserver 64bit
Source: "{#PackageDir}\FoniasUpdate.exe"; DestDir: "{app}\camera\{#AppVersion}"; Flags: onlyifdoesntexist
Source: "{#PackageDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PackageDir}\Microsoft-DirectShow-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PackageDir}\Inter-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PackageDir}\Noto-CJK-OFL.txt"; DestDir: "{app}"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{commonprograms}\Fonias Capture.lnk"

[Icons]
Name: "{commonprograms}\Fonias Capture Utility"; Filename: "{app}\FoniasCaptureUtility.exe"; WorkingDir: "{app}"

[Registry]
Root: HKLM; Subkey: "Software\Fonias Capture Utility"; ValueName: "DriverModule"; ValueType: string; ValueData: "{app}\camera\{#AppVersion}\FoniasVirtualCamera.dll"; Flags: uninsdeletevalue

[Run]
Filename: "{app}\FoniasCaptureUtility.exe"; Description: "Open Fonias Capture Utility"; Flags: postinstall nowait skipifsilent runasoriginaluser

[Code]
procedure RemoveStartupEntry(Name: String);
var
  Startup: String;
begin
  if RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', Name, Startup) and
    (CompareText(Startup, '"' + ExpandConstant('{app}\FoniasCaptureUtility.exe') + '"') = 0) then
  begin
    RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', Name);
  end;
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
begin
  if Step = usUninstall then
  begin
    RemoveStartupEntry('Fonias Capture Utility');
    RemoveStartupEntry('Fonias Capture');
  end;
end;
