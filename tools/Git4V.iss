; Inno Setup script for the Git4V installer. Built by tools/make_installer.ps1 (passes /DAppVersion).
; Per-user install (no admin prompt), so the in-app updater can run it silently.
#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif

[Setup]
AppId={{B6E1B6F2-4B0E-4C7A-9E67-6A1D6F3C0A11}
AppName=Git4V
AppVersion={#AppVersion}
AppPublisher=WhioodDev
AppPublisherURL=https://github.com/WhioodDev/Git4V
DefaultDirName={autopf}\Git4V
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\dist
OutputBaseFilename=Git4V-Setup
SetupIconFile=..\src\app\Git4V.ico
UninstallDisplayIcon={app}\Git4V.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Files]
Source: "..\build\Release\Git4V.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Git4V"; Filename: "{app}\Git4V.exe"
Name: "{autodesktop}\Git4V"; Filename: "{app}\Git4V.exe"; Tasks: desktopicon

[Run]
; Normal install: offer to launch. Silent (= the in-app updater): start the new version again.
Filename: "{app}\Git4V.exe"; Description: "Launch Git4V"; Flags: nowait postinstall skipifsilent
Filename: "{app}\Git4V.exe"; Flags: nowait; Check: WizardSilent
