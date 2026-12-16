; Inno Setup script for DTA Converter (CI: iscc /DAppVersion=x.y.z packaging\windows\dta-converter.iss)
; Installs the deployed folder dist\DTAConverter (program, command line, Qt) per user by default.
#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif

[Setup]
AppId={{4C7A1E93-2B5D-4E8F-9A16-D3B0F5C2E871}
AppName=DTA Converter
AppVersion={#AppVersion}
AppPublisher=LibreEchem contributors
AppPublisherURL=https://github.com/ohlincha/libreechem
DefaultDirName={autopf}\DTA Converter
DefaultGroupName=DTA Converter
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir=..\..\dist
OutputBaseFilename=DTA-Converter-{#AppVersion}-Windows-x64-Setup
SetupIconFile=..\..\resources\icon.ico
UninstallDisplayIcon={app}\DTAConverter.exe
LicenseFile=..\..\LICENSE
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\..\dist\DTAConverter\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\DTA Converter"; Filename: "{app}\DTAConverter.exe"
Name: "{autodesktop}\DTA Converter"; Filename: "{app}\DTAConverter.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\DTAConverter.exe"; Description: "Start DTA Converter"; Flags: nowait postinstall skipifsilent
