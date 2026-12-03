; Inno Setup script for LibreUVVis (CI: iscc /DAppVersion=x.y.z packaging\windows\libreuvvis.iss)
; Installs the deployed folder dist\LibreUVVis (program, command line, Qt) per user by default.
#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
; /DWin7: the Windows 7 SP1 build (community-patched Qt, see release.yml); same AppId, so either upgrades the other.
#ifdef Win7
  #define MinWin "6.1.7601"
  #define OutName "LibreUVVis-" + AppVersion + "-Windows7-x64-Setup"
#else
  #define MinWin "10.0.17763"
  #define OutName "LibreUVVis-" + AppVersion + "-Windows-x64-Setup"
#endif

[Setup]
AppId={{AF7D83C0-5737-422C-AFCE-B7ED2539E0E7}
AppName=LibreUVVis
AppVersion={#AppVersion}
AppPublisher=LibreUVVis contributors
AppPublisherURL=https://github.com/ohlincha/libreuvvis
DefaultDirName={autopf}\LibreUVVis
DefaultGroupName=LibreUVVis
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion={#MinWin}
OutputDir=..\..\dist
OutputBaseFilename={#OutName}
SetupIconFile=..\..\resources\icon.ico
UninstallDisplayIcon={app}\LibreUVVis.exe
LicenseFile=..\..\LICENSE
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\..\dist\LibreUVVis\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\LibreUVVis"; Filename: "{app}\LibreUVVis.exe"
Name: "{group}\LibreUVVis (simulated Shimadzu UV-2101PC)"; Filename: "{app}\LibreUVVis.exe"; Parameters: "--demo uv2101pc"
Name: "{autodesktop}\LibreUVVis"; Filename: "{app}\LibreUVVis.exe"; Tasks: desktopicon
