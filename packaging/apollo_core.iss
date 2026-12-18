; =============================================================================
; Apollo by LikuLabs - Standalone Windows Installer (Bundle 1: Apollo Core)
; Inno Setup 6 Script
;
; Build via:
;   pwsh -File scripts/build_windows_installer.ps1 -Version 1.0.0
; Or directly with Inno Setup Compiler:
;   ISCC.exe /DAppVersion=1.0.0 packaging\apollo_core.iss
; =============================================================================

#ifndef AppVersion
  #define AppVersion "1.0.0"
#endif

#ifndef StagingDir
  #define StagingDir "..\dist\staging\apollo-core"
#endif

#ifndef OutputDir
  #define OutputDir "..\dist\release"
#endif

#define AppName "Apollo"
#define AppPublisher "LikuLabs"
#define AppPublisherURL "https://likulabs-apollo.pages.dev"
#define AppSupportURL "https://likulabs-apollo.pages.dev/support.html"
#define AppUpdatesURL "https://likulabs-apollo.pages.dev/#download"
#define AppExeName "Apollo.exe"
#define AppAssocName "Apollo Project File"
#define AppAssocExt ".apollo"
#define AppAssocKey "LikuLabs.Apollo.Project"

[Setup]
; Unique application identifier for LikuLabs Apollo (do not change between releases)
AppId={{9F4B8A3E-6C21-4D87-A5E2-7B3C1D9E4F01}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppPublisherURL}
AppSupportURL={#AppSupportURL}
AppUpdatesURL={#AppUpdatesURL}
AppCopyright=Copyright (C) 2026 {#AppPublisher}

; Per-user install by default (no UAC elevation required); user may override to All Users via dialog
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
DefaultDirName={autopf}\{#AppPublisher}\{#AppName}
DefaultGroupName={#AppPublisher}\{#AppName}
DisableProgramGroupPage=yes
AllowNoIcons=yes

; 64-bit Windows x64 desktop target
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763

; Branding, Option-B icon, and license agreement
SetupIconFile=..\juce\Resources\Apollo.ico
UninstallDisplayIcon={app}\{#AppExeName}
UninstallDisplayName={#AppName} {#AppVersion}
LicenseFile={#StagingDir}\LICENSE.txt
WizardStyle=modern

; File association & running-app handling
ChangesAssociations=yes
CloseApplications=yes
RestartApplications=no

; Release output and LZMA2 solid compression (~300-450 MB self-contained installer)
OutputDir={#OutputDir}
OutputBaseFilename=ApolloSetup-v{#AppVersion}
Compression=lzma2/ultra64
SolidCompression=yes
LZMAUseSeparateProcess=yes

; Optional code signing (enabled by scripts/build_windows_installer.ps1 when configured)
#ifdef SignToolName
SignTool={#SignToolName}
SignedUninstaller=yes
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "associate_apollo"; Description: "Associate {#AppAssocExt} project files with {#AppName}"; GroupDescription: "File associations:"

[Files]
; Core desktop executable, Option-B icon, legal notices, and bundle manifest
Source: "{#StagingDir}\{#AppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StagingDir}\Apollo.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StagingDir}\main.py"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StagingDir}\LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StagingDir}\THIRD_PARTY_NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StagingDir}\apollo_bundle_manifest.json"; DestDir: "{app}"; Flags: ignoreversion

; Bundled portable Python 3.13 runtime (strictly clean, no cache/debug symbols)
Source: "{#StagingDir}\python\*"; DestDir: "{app}\python"; Excludes: "*\__pycache__\*,__pycache__,*.pyc,*.pyo,*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs

; Apollo backend engine (pure runtime modules; excludes tests, caches, symbols, dev artifacts)
Source: "{#StagingDir}\multimodal_gen\*"; DestDir: "{app}\multimodal_gen"; Excludes: "*\__pycache__\*,__pycache__,*.pyc,*.pyo,*.pdb,*\tests\*"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StagingDir}\apollo_colab_kit\*"; DestDir: "{app}\apollo_colab_kit"; Excludes: "*\__pycache__\*,__pycache__,*.pyc,*.pyo,*.pdb,*\tests\*"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

; Genre packs, arrangement templates, presets, and agent skills
Source: "{#StagingDir}\configs\*"; DestDir: "{app}\configs"; Excludes: "*\__pycache__\*,*.pyc,*.pyo,*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StagingDir}\skills\*"; DestDir: "{app}\skills"; Excludes: "*\__pycache__\*,*.pyc,*.pyo,*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs

; Bundled FluidSynth runtime binaries and DLLs
Source: "{#StagingDir}\tools\fluidsynth\*"; DestDir: "{app}\tools\fluidsynth"; Excludes: "*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs

; Bundled General MIDI SoundFont and core self-owned audio assets
Source: "{#StagingDir}\assets\soundfonts\FluidR3_GM.sf2"; DestDir: "{app}\assets\soundfonts"; Flags: ignoreversion
Source: "{#StagingDir}\assets\voicing_corpus.json"; DestDir: "{app}\assets"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#StagingDir}\assets\attack_samples\*"; DestDir: "{app}\assets\attack_samples"; Excludes: "*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

[Icons]
Name: "{autoprograms}\{#AppPublisher}\{#AppName}"; Filename: "{app}\{#AppExeName}"; WorkingDir: "{app}"; IconFilename: "{app}\Apollo.ico"; Comment: "Apollo - Neural-First AI Music Generation Workstation"
Name: "{autoprograms}\{#AppPublisher}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExeName}"; WorkingDir: "{app}"; IconFilename: "{app}\Apollo.ico"; Comment: "Apollo - Neural-First AI Music Generation Workstation"; Tasks: desktopicon

[Registry]
; .apollo project file association (HKA resolves to HKCU for per-user installs, HKLM for all-users)
Root: HKA; Subkey: "Software\Classes\{#AppAssocExt}"; ValueType: string; ValueName: ""; ValueData: "{#AppAssocKey}"; Flags: uninsdeletevalue; Tasks: associate_apollo
Root: HKA; Subkey: "Software\Classes\{#AppAssocKey}"; ValueType: string; ValueName: ""; ValueData: "{#AppAssocName}"; Flags: uninsdeletekey; Tasks: associate_apollo
Root: HKA; Subkey: "Software\Classes\{#AppAssocKey}\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\Apollo.ico,0"; Tasks: associate_apollo
Root: HKA; Subkey: "Software\Classes\{#AppAssocKey}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#AppExeName}"" ""%1"""; Tasks: associate_apollo

; App Paths registration so Windows Run / ShellExecute resolves Apollo.exe cleanly
Root: HKA; Subkey: "Software\Microsoft\Windows\CurrentVersion\App Paths\{#AppExeName}"; ValueType: string; ValueName: ""; ValueData: "{app}\{#AppExeName}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Microsoft\Windows\CurrentVersion\App Paths\{#AppExeName}"; ValueType: string; ValueName: "Path"; ValueData: "{app}"; Flags: uninsdeletekey

[Run]
Filename: "{app}\{#AppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(AppName, '&', '&&')}}"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Clean up runtime-generated logs and Python bytecode inside the app directory.
; User data in %USERPROFILE%\.apollo (projects, license cache, downloaded offline models) is intentionally preserved.
Type: files; Name: "{app}\python_server.log"
Type: files; Name: "{app}\python_backend.log"
Type: filesandordirs; Name: "{app}\__pycache__"
Type: filesandordirs; Name: "{app}\multimodal_gen\__pycache__"
Type: filesandordirs; Name: "{app}\apollo_colab_kit\__pycache__"
Type: filesandordirs; Name: "{app}\python\__pycache__"
