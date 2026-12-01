; StormClip for OBS Studio: the Windows setup program (Inno Setup 6).
;
; It puts the plugin where OBS Studio looks for the plugins of every user of the computer,
; C:\ProgramData\obs-studio\plugins\stormclip, so it does not need to know where OBS is installed.
; Compiled by .github/scripts/Package-Windows.ps1, which passes the three values below.

#ifndef AppVersion
  #error AppVersion is not set
#endif
#ifndef PackageDir
  #error PackageDir is not set: the folder that holds stormclip\bin and stormclip\data
#endif
#ifndef SourceRoot
  #error SourceRoot is not set: the folder that holds LICENSE
#endif

#define AppName "StormClip for OBS Studio"
; The oldest OBS Studio the plugin loads in.
#define ObsMajor 31
#define ObsMinor 1
#define ObsPatch 1

[Setup]
; Identifies this program to Windows across versions: never change it, or an update installs twice.
AppId={{6A0C3D5E-2B7F-4E6A-9C1D-51C8F0A47B32}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Mergestorm, Inc.
AppPublisherURL=https://stormclip.live
AppSupportURL=https://stormclip.live
VersionInfoVersion={#AppVersion}
DefaultDirName={commonappdata}\obs-studio\plugins\stormclip
; One screen with an Install button: there is nothing to choose.
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableWelcomePage=yes
DirExistsWarning=no
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
Compression=lzma2
SolidCompression=yes
; Detect a running OBS Studio on fresh install, upgrade, and uninstall before modifying plugin files.
AppMutex=OBSStudioCore
; OBS holds the plugin's file open while it runs: setup offers to close it, and leaves starting it to the person.
CloseApplications=yes
RestartApplications=no
UninstallDisplayName={#AppName}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
FinishedLabelNoIcons=StormClip is installed. Start OBS Studio: the StormClip dock is at the right side of its window.
FinishedLabel=StormClip is installed. Start OBS Studio: the StormClip dock is at the right side of its window.

[Files]
Source: "{#PackageDir}\stormclip\*"; DestDir: "{app}"; Excludes: "*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourceRoot}\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion

[Code]
// The OBS Studio on this computer, when its own setup program installed it, is older than the plugin
// needs. Have is its version. An OBS that cannot be found (Steam, a portable copy) is not judged.
function ObsTooOld(var Have: String): Boolean;
var
  Dir: String;
  Version: Int64;
begin
  Result := False;
  if not RegQueryStringValue(HKLM32, 'SOFTWARE\OBS Studio', '', Dir) then
    exit;
  if not GetPackedVersion(Dir + '\bin\64bit\obs64.exe', Version) then
    exit;
  Have := VersionToStr(Version);
  Result := ComparePackedVersion(Version, PackVersionComponents({#ObsMajor}, {#ObsMinor}, {#ObsPatch}, 0)) < 0;
end;

function InitializeSetup(): Boolean;
var
  Have: String;
begin
  Result := True;
  // A silent install answers yes: whoever scripts it has chosen.
  if ObsTooOld(Have) then
    Result := SuppressibleMsgBox(
      'StormClip needs OBS Studio {#ObsMajor}.{#ObsMinor}.{#ObsPatch} or later. This computer has OBS Studio ' + Have + ', which will not load it.' + #13#10 + #13#10 +
      'Update OBS Studio first. Install StormClip anyway?',
      mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDYES) = IDYES;
end;
