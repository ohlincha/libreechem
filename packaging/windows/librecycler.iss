; Inno Setup script for LibreCycler (CI: iscc /DAppVersion=x.y.z [/DWin7] packaging\windows\librecycler.iss)
; Installs the deployed folder dist\LibreCycler (LibreCycler, Qt) per user by default.
#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
; /DWin7: the Windows 7 SP1 build (community-patched Qt, see libreechem-windows.yml); same AppId, so either upgrades the other.
#ifdef Win7
  #define MinWin "6.1.7601"
  #define OutName "LibreCycler-" + AppVersion + "-Windows7-x64-Setup"
#else
  #define MinWin "10.0.17763"
  #define OutName "LibreCycler-" + AppVersion + "-Windows-x64-Setup"
#endif

[Setup]
AppId={{D945B81E-50B0-4E95-998A-43F52F92837E}
AppName=LibreCycler
AppVersion={#AppVersion}
AppPublisher=C. André Ohlin, Umeå University
AppPublisherURL=https://github.com/ohlincha/libreechem
DefaultDirName={autopf}\LibreCycler
DefaultGroupName=LibreCycler
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion={#MinWin}
OutputDir=..\..\dist
OutputBaseFilename={#OutName}
SetupIconFile=..\..\resources\cycler\icon.ico
UninstallDisplayIcon={app}\LibreCycler.exe
LicenseFile=..\..\LICENSE
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\..\dist\LibreCycler\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\LibreCycler"; Filename: "{app}\LibreCycler.exe"
Name: "{autodesktop}\LibreCycler"; Filename: "{app}\LibreCycler.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\LibreCycler.exe"; Description: "Start LibreCycler"; Flags: nowait postinstall skipifsilent
