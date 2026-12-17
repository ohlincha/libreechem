; Inno Setup script for LibreEchem (CI: iscc /DAppVersion=x.y.z [/DWin7] packaging\windows\libreechem.iss)
; Installs the deployed folder dist\LibreEchem (program, echemcheck, Qt) per user by default.
#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
; /DWin7: the Windows 7 SP1 build (community-patched Qt, see libreechem-windows.yml); same AppId, so either upgrades the other.
#ifdef Win7
  #define MinWin "6.1.7601"
  #define OutName "LibreEchem-" + AppVersion + "-Windows7-x64-Setup"
#else
  #define MinWin "10.0.17763"
  #define OutName "LibreEchem-" + AppVersion + "-Windows-x64-Setup"
#endif

[Setup]
AppId={{9E3B6F21-74C8-4D0A-B5E2-1F86C3A9D457}
AppName=LibreEchem
AppVersion={#AppVersion}
AppPublisher=C. André Ohlin, Umeå University
AppPublisherURL=https://github.com/ohlincha/libreechem
DefaultDirName={autopf}\LibreEchem
DefaultGroupName=LibreEchem
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion={#MinWin}
OutputDir=..\..\dist
OutputBaseFilename={#OutName}
SetupIconFile=..\..\resources\icon.ico
UninstallDisplayIcon={app}\LibreEchem.exe
LicenseFile=..\..\LICENSE
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\..\dist\LibreEchem\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\LibreEchem"; Filename: "{app}\LibreEchem.exe"
Name: "{group}\LibreCycler"; Filename: "{app}\LibreCycler.exe"
Name: "{autodesktop}\LibreEchem"; Filename: "{app}\LibreEchem.exe"; Tasks: desktopicon
Name: "{autodesktop}\LibreCycler"; Filename: "{app}\LibreCycler.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\LibreEchem.exe"; Description: "Start LibreEchem"; Flags: nowait postinstall skipifsilent
