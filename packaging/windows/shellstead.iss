#ifndef MyAppVersion
  #error "MyAppVersion must be defined"
#endif
#ifndef MyAppFullVersion
  #error "MyAppFullVersion must be defined"
#endif
#ifndef MyNumericVersion
  #error "MyNumericVersion must be defined"
#endif
#ifndef MyStageDir
  #error "MyStageDir must be defined"
#endif
#ifndef MyLicenseFile
  #error "MyLicenseFile must be defined"
#endif

[Setup]
AppId={{9F3B27E4-6C18-4D9A-8E52-3A71D50F8C41}
AppName=Shellstead
AppVersion={#MyAppFullVersion}
VersionInfoVersion={#MyNumericVersion}
AppPublisher=Vladimir Orlinski
AppPublisherURL=https://github.com/Vladush/shellstead
AppSupportURL=https://github.com/Vladush/shellstead/issues
DefaultDirName={autopf}\Shellstead
DefaultGroupName=Shellstead
DisableProgramGroupPage=yes
LicenseFile={#MyLicenseFile}
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
#if VER >= EncodeVer(6,3,0,0)
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#else
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
#endif
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ChangesEnvironment=yes
CloseApplications=yes
UninstallDisplayIcon={app}\bin\shellstead.exe

[Tasks]
Name: "addtopath"; Description: "Add Shellstead CLI (shellsteadctl, shellstead) to PATH"
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
Source: "{#MyStageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Shellstead"; Filename: "{app}\bin\shellstead.exe"; WorkingDir: "{%USERPROFILE}"
Name: "{autodesktop}\Shellstead"; Filename: "{app}\bin\shellstead.exe"; Tasks: desktopicon; WorkingDir: "{%USERPROFILE}"

[Run]
Filename: "{app}\bin\shellstead.exe"; Description: "{cm:LaunchProgram,Shellstead}"; WorkingDir: "{%USERPROFILE}"; Flags: nowait postinstall skipifsilent

[Code]
procedure StopRunningDaemon(ForInstall: Boolean);
var
  CtlPath: string;
  ResultCode: Integer;
begin
  CtlPath := ExpandConstant('{app}\bin\shellsteadctl.exe');
  if FileExists(CtlPath) then begin
    if ForInstall and IsAdminInstallMode() then
      ExecAsOriginalUser(CtlPath, 'daemon stop', '', SW_HIDE, ewWaitUntilTerminated, ResultCode)
    else
      Exec(CtlPath, 'daemon stop', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  end;
end;

function EnvironmentRootKey(): Integer;
begin
  if IsAdminInstallMode() then
    Result := HKEY_LOCAL_MACHINE
  else
    Result := HKEY_CURRENT_USER;
end;

function EnvironmentSubKey(): string;
begin
  if IsAdminInstallMode() then
    Result := 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
  else
    Result := 'Environment';
end;

function NormalizePathList(const Value: string): string;
begin
  Result := ';' + Value + ';';
  while Pos(';;', Result) > 0 do
    StringChangeEx(Result, ';;', ';', True);
end;

function TrimPathSemicolons(const Value: string): string;
begin
  Result := Value;
  while (Length(Result) > 0) and (Result[1] = ';') do
    Delete(Result, 1, 1);
  while (Length(Result) > 0) and (Result[Length(Result)] = ';') do
    Delete(Result, Length(Result), 1);
end;

procedure AddDirToPath(const DirPath: string);
var
  CurrentPath, Normalized: string;
  RootKey: Integer;
  SubKey: string;
begin
  RootKey := EnvironmentRootKey();
  SubKey := EnvironmentSubKey();
  if not RegQueryStringValue(RootKey, SubKey, 'Path', CurrentPath) then
    CurrentPath := '';
  Normalized := NormalizePathList(CurrentPath);
  if Pos(';' + LowerCase(DirPath) + ';', LowerCase(Normalized)) > 0 then
    exit;
  if CurrentPath <> '' then begin
    if CurrentPath[Length(CurrentPath)] <> ';' then
      CurrentPath := CurrentPath + ';';
  end;
  CurrentPath := CurrentPath + DirPath;
  RegWriteExpandStringValue(RootKey, SubKey, 'Path', CurrentPath);
end;

procedure RemoveDirFromPath(const DirPath: string);
var
  CurrentPath, Normalized, Needle, Updated: string;
  RootKey, P: Integer;
  SubKey: string;
begin
  RootKey := EnvironmentRootKey();
  SubKey := EnvironmentSubKey();
  if not RegQueryStringValue(RootKey, SubKey, 'Path', CurrentPath) then
    exit;
  Normalized := NormalizePathList(CurrentPath);
  Needle := ';' + LowerCase(DirPath) + ';';
  Updated := Normalized;
  while True do begin
    P := Pos(Needle, LowerCase(Updated));
    if P = 0 then
      break;
    Delete(Updated, P, Length(DirPath) + 1);
  end;
  Updated := TrimPathSemicolons(Updated);
  if Updated <> CurrentPath then
    RegWriteExpandStringValue(RootKey, SubKey, 'Path', Updated);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopRunningDaemon(True);
  Result := '';
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addtopath') then
    AddDirToPath(ExpandConstant('{app}\bin'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    StopRunningDaemon(False)
  else if CurUninstallStep = usPostUninstall then
    RemoveDirFromPath(ExpandConstant('{app}\bin'));
end;
