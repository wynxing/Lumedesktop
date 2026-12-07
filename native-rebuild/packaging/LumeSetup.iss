#ifndef SourceDir
#error SourceDir must be supplied by package-original-pages.ps1
#endif
#ifndef OutputDir
#error OutputDir must be supplied by package-original-pages.ps1
#endif
#ifndef OutputBaseFilename
#define OutputBaseFilename "LumeSetup-1.1.6"
#endif
#ifndef IconFile
#error IconFile must be supplied by package-original-pages.ps1
#endif
#ifndef ShutdownHelperFile
#error ShutdownHelperFile must be supplied by package-original-pages.ps1
#endif
#if FileExists(SourceDir + "\notification-identity\Lume.NotificationIdentity.msix")
  #ifndef NotificationIdentityPackageSha256
    #error Signed notification identity must have its packaging-verified hash
  #endif
  #if Len(NotificationIdentityPackageSha256) != 64
    #error Invalid signed notification identity package hash
  #endif
  #define SignedNotificationIdentity
#endif

[Setup]
#ifdef LumeCodeSigning
SignTool=LumeSign
SignedUninstaller=yes
SignedUninstallerDir={#SignedUninstallerDirectory}
SignToolRetryCount=1
#endif
AppId={{8B29B016-65A4-4F35-8F0A-F6D7B9C10101}
AppName=Lume
AppVersion=1.1.6
AppPublisher=Lume
AppPublisherURL=https://lumedesktop.com/
AppSupportURL=https://lumedesktop.com/
AppUpdatesURL=https://lumedesktop.com/
DefaultDirName=D:\lume
UsePreviousAppDir=yes
UsePreviousTasks=yes
UninstallLogMode=overwrite
DefaultGroupName=Lume
DisableProgramGroupPage=yes
OutputDir={#OutputDir}
OutputBaseFilename={#OutputBaseFilename}
SetupIconFile={#IconFile}
UninstallDisplayIcon={app}\LumeShell.exe
Compression=lzma2/ultra64
SolidCompression=yes
#ifdef LumeParallelCompression
; Quick packages only: the stream is cut into 192 MB blocks that are compressed
; side by side. Each block thread needs several hundred megabytes at this level,
; more than the 32-bit compiler can address, so the compressor runs in its own
; 64-bit process.
LZMANumBlockThreads=3
LZMABlockSize=196608
LZMAUseSeparateProcess=yes
#endif
WizardStyle=modern
ArchitecturesAllowed=x64compatible
PrivilegesRequired=admin
ChangesAssociations=yes
DisableDirPage=no
DirExistsWarning=no
CloseApplications=no
RestartApplications=no
LanguageDetectionMethod=uilanguage
ShowLanguageDialog=yes
VersionInfoVersion=1.1.6
VersionInfoCompany=Lume
VersionInfoDescription=Lume Setup
VersionInfoProductName=Lume
VersionInfoProductVersion=1.1.6

[Languages]
Name: "chinesesimp"; MessagesFile: "{#SourcePath}\installer-languages\ChineseSimplified.isl"

[Dirs]
; Downloaded wallpapers live beside the program. Lume runs as the signed-in user,
; so that user must be able to write here; uninstalling keeps the library.
Name: "{app}\Wallpapers"; Permissions: users-modify; Flags: uninsneveruninstall
; Account, to-dos, music library and settings live here by default. Same rule:
; the signed-in user writes it and an uninstall keeps it.
Name: "{app}\Data"; Permissions: users-modify; Flags: uninsneveruninstall

[Files]
Source: "{#ShutdownHelperFile}"; DestDir: "{tmp}"; DestName: "LumeSetupShutdown.exe"; Flags: dontcopy
Source: "{#SourceDir}\LumeLauncher.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LumeShell.exe"; DestDir: "{app}"; Flags: ignoreversion; AfterInstall: PrepareInstalledLume
#if DirExists(SourceDir + "\notification-identity")
; A signed identity is registered for the original user before launch.
Source: "{#SourceDir}\notification-identity\*"; DestDir: "{app}\notification-identity"; Flags: ignoreversion recursesubdirs createallsubdirs
#endif
#if DirExists(SourceDir + "\Assets")
; Sparse application logos are looked up relative to the installation root.
Source: "{#SourceDir}\Assets\Square44x44Logo.png"; DestDir: "{app}\Assets"; Flags: ignoreversion
Source: "{#SourceDir}\Assets\Square150x150Logo.png"; DestDir: "{app}\Assets"; Flags: ignoreversion
Source: "{#SourceDir}\Assets\StoreLogo.png"; DestDir: "{app}\Assets"; Flags: ignoreversion
#endif
#if FileExists(SourceDir + "\LumeGlass.dll")
Source: "{#SourceDir}\LumeGlass.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LumeGlass.NOTICE"; DestDir: "{app}"; Flags: ignoreversion
#endif
; Music and icon hosts and external music runtime are removed.
Source: "{#SourceDir}\LumeMinimizeHost32.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LumeMinimizeHost64.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LumeMinimizeHook32.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LumeMinimizeHook64.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LumeMinimize.NOTICE.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LumeMinimize.SOURCES.md"; DestDir: "{app}"; Flags: ignoreversion
#if FileExists(SourceDir + "\wallpaper-runtime\mpv.exe")
Source: "{#SourceDir}\wallpaper-runtime\mpv.exe"; DestDir: "{app}\wallpaper-runtime"; Flags: ignoreversion
Source: "{#SourceDir}\wallpaper-runtime\d3dcompiler_43.dll"; DestDir: "{app}\wallpaper-runtime"; Flags: ignoreversion
Source: "{#SourceDir}\wallpaper-runtime\lume-mpv-stream.dll"; DestDir: "{app}\wallpaper-runtime"; Flags: ignoreversion
Source: "{#SourceDir}\wallpaper-runtime\VALIDATION-ONLY.txt"; DestDir: "{app}\wallpaper-runtime"; Flags: ignoreversion
#endif
Source: "{#SourceDir}\taskbar-runtime\*"; DestDir: "{app}\taskbar-runtime"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourceDir}\AcceptanceNotes.txt"; DestDir: "{app}"; Flags: ignoreversion
#if FileExists(SourceDir + "\WidgetUI-LICENSE.txt")
Source: "{#SourceDir}\WidgetUI-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\WidgetUI-SOURCES.md"; DestDir: "{app}"; Flags: ignoreversion
#endif
#if DirExists(SourceDir + "\licenses")
Source: "{#SourceDir}\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs createallsubdirs
#endif
#if DirExists(SourceDir + "\ui")
Source: "{#SourceDir}\ui\*"; DestDir: "{app}\ui"; Flags: ignoreversion recursesubdirs createallsubdirs
#endif

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加快捷方式："

[Registry]
Root: HKLM; Subkey: "Software\Classes\lume"; ValueType: string; ValueName: ""; ValueData: "URL:Lume"
Root: HKLM; Subkey: "Software\Classes\lume"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\lume\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\LumeShell.exe,0"
Root: HKLM; Subkey: "Software\Classes\lume\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\LumeShell.exe"" --login-callback ""%1"""

[UninstallDelete]
; Hook DLLs moved aside during an update while another process still had them loaded.
Type: files; Name: "{app}\LumeMinimizeHook*.dll.*.old"

[Icons]
Name: "{group}\Lume"; Filename: "{app}\LumeShell.exe"; WorkingDir: "{app}"; IconFilename: "{app}\LumeShell.exe"
Name: "{autodesktop}\Lume"; Filename: "{app}\LumeShell.exe"; WorkingDir: "{app}"; IconFilename: "{app}\LumeShell.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\LumeShell.exe"; Description: "运行 Lume"; Flags: postinstall nowait skipifsilent; Check: IsVerifiedLumeStart
Filename: "{app}\LumeShell.exe"; Flags: nowait skipifnotsilent runasoriginaluser; Check: IsVerifiedLumeUpdate

[Code]
function IsLumeUpdate: Boolean;
begin
  Result := ExpandConstant('{param:LUMEUPDATE|0}') = '1';
end;

function IsVerifiedLumeUpdate: Boolean; forward;
function IsVerifiedLumeStart: Boolean; forward;

#include "installer_shutdown.iss"

var InstallPreparedForLaunch: Boolean;

function IsVerifiedLumeStart: Boolean;
begin
  Result := InstallPreparedForLaunch;
end;

function IsVerifiedLumeUpdate: Boolean;
begin
  Result := IsLumeUpdate and IsVerifiedLumeStart;
end;

procedure RegisterSignedNotificationIdentity;
var
  PackageFile: String;
  ResultCode: Integer;
begin
  #ifdef SignedNotificationIdentity
  PackageFile := ExpandConstant('{app}\notification-identity\Lume.NotificationIdentity.msix');
  if CompareText(GetSHA256OfFile(PackageFile), '{#NotificationIdentityPackageSha256}') <> 0 then
    RaiseException('通知身份安装文件校验失败，Lume 尚未启动。请重新下载安装包。');
  Log('Registering the verified signed notification identity as the original user before Shell launch.');
  if not ExecAsOriginalUser(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File "' +
    ExpandConstant('{app}\notification-identity\Register-NotificationIdentity.ps1') +
    '" -IdentityPackagePath "' + PackageFile + '" -InstallDirectory "' + ExpandConstant('{app}') + '" -CloseRunningLume',
    ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) then
  begin
    Log('Notification identity registration could not start (Windows error ' + IntToStr(ResultCode) + '). Continuing with desktop fallback.');
    Exit;
  end;
  Log('Signed notification identity registration result: ' + IntToStr(ResultCode));
  if ResultCode <> 0 then
  begin
    Log('Notification identity unavailable. Continuing with desktop fallback. See %LOCALAPPDATA%\Lume\Logs\notification-identity-install.log for registration details.');
    Exit;
  end;
  Log('notification-identity=signed-auto-registration; original-user registration completed before launch.');
  #else
  Log('notification-identity=metadata-only-not-user-ready; no signed package, registration skipped, desktop fallback retained.');
  #endif
end;

procedure PrepareInstalledLume;
begin
  InstallPreparedForLaunch := False;
  RegisterSignedNotificationIdentity;
  InstallPreparedForLaunch := True;
end;

function GetCustomSetupExitCode: Integer;
begin
  Result := 0;
  #ifdef SignedNotificationIdentity
  if not IsVerifiedLumeStart then
    Result := 15;
  #endif
end;

procedure RemoveOwnedLoginProtocol(RootKey: Integer);
var
  ProtocolCommand: String;
  ExpectedProtocolCommand: String;
begin
  ExpectedProtocolCommand := '"' + ExpandConstant('{app}\LumeShell.exe') + '" --login-callback "%1"';
  if RegQueryStringValue(RootKey, 'Software\Classes\lume\shell\open\command', '', ProtocolCommand) then
  begin
    if CompareText(ProtocolCommand, ExpectedProtocolCommand) = 0 then
      RegDeleteKeyIncludingSubkeys(RootKey, 'Software\Classes\lume');
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  RunCommand: String;
  ResultCode: Integer;
begin
  if CurUninstallStep = usUninstall then
  begin
    { Remove only the current user's identity with this exact external location.
      The script preserves registrations belonging to other installs/users. }
    if FileExists(ExpandConstant('{app}\notification-identity\Remove-NotificationIdentity.ps1')) then
    begin
      if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
        '-NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File "' +
        ExpandConstant('{app}\notification-identity\Remove-NotificationIdentity.ps1') +
        '" -InstallDirectory "' + ExpandConstant('{app}') + '"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode) then
        Log('Unable to launch optional notification identity cleanup.')
      else if ResultCode <> 0 then
        Log('Optional notification identity cleanup did not complete; preserved unmatched registrations.');
    end;
    RemoveOwnedLoginProtocol(HKLM);
    RemoveOwnedLoginProtocol(HKCU);
    if RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Lume', RunCommand) then
    begin
      if CompareText(RunCommand, '"' + ExpandConstant('{app}\LumeShell.exe') + '" --tray-only') = 0 then
        RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Lume');
    end;
    { The logon task Lume keeps beside the Run entry (startup_task.cpp). }
    Exec(ExpandConstant('{sys}\schtasks.exe'),
      '/Delete /TN "Lume Startup (' + GetUserNameString + ')" /F', '', SW_HIDE,
      ewWaitUntilTerminated, ResultCode);
  end;
end;
