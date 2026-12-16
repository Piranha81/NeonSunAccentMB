#ifdef TestLayout
#define CommonFiles "{app}"
#else
#define CommonFiles "{commoncf64}"
#endif

[Setup]
#ifdef TestLayout
AppId={#PluginId}.installer-test
#else
AppId={#PluginId}
#endif
AppName={#ProductName}
AppVersion={#PluginVersion}
VersionInfoVersion={#PluginVersion}
VersionInfoProductVersion={#PluginVersion}
AppPublisher=NeonSun
#ifdef TestLayout
DefaultDirName={localappdata}\NeonSunInstallerTest
Uninstallable=no
CreateUninstallRegKey=no
PrivilegesRequired=lowest
#else
DefaultDirName={commonappdata}\NeonSun\{#PluginId}
UninstallFilesDir={app}\Uninstall
PrivilegesRequired=admin
#endif
DisableDirPage=yes
DisableProgramGroupPage=yes
OutputBaseFilename={#PackagePrefix}-Windows-x64-Setup
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
Compression=lzma2
SolidCompression=yes
SetupLogging=yes

[Types]
Name: "full"; Description: "All plug-in formats"
Name: "custom"; Description: "Select plug-in formats"; Flags: iscustom

[Components]
Name: "vst3"; Description: "VST3"; Types: full
Name: "clap"; Description: "CLAP"; Types: full

[Files]
Source: "{#ArtifactRoot}\VST3\{#ProductName}.vst3\*"; DestDir: "{#CommonFiles}\VST3\{#ProductName}.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#ArtifactRoot}\CLAP\{#ProductName}.clap"; DestDir: "{#CommonFiles}\CLAP"; Components: clap; Flags: ignoreversion
Source: "{#ProjectLicense}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#NoticeFile}"; DestDir: "{app}"; Flags: ignoreversion
