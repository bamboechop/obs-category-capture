[Setup]
AppName=Category Capture for OBS
AppVersion={#PluginVersion}
AppPublisher=bamboechop
VersionInfoVersion={#PluginVersion}.0
VersionInfoDescription=Category Capture for OBS Setup
VersionInfoProductName=Category Capture for OBS
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#ifdef TestRoot
AppId=com.bamboechop.obs-category-capture.test
DefaultDirName={#TestRoot}
PrivilegesRequired=lowest
CreateUninstallRegKey=no
OutputBaseFilename=test-installer
#else
AppId=com.bamboechop.obs-category-capture
DefaultDirName={commonappdata}\obs-studio\plugins\obs-category-capture
PrivilegesRequired=admin
OutputBaseFilename=obs-category-capture-{#PluginVersion}-windows-x64-installer
#endif
DisableDirPage=yes
DisableProgramGroupPage=yes
UsePreviousAppDir=no
UninstallFilesDir={app}\data\uninstall
CloseApplications=no
RestartApplications=no
WizardStyle=modern
Compression=lzma2
SolidCompression=yes

[Messages]
FinishedLabel=Category Capture is installed. Open OBS Studio and choose Tools > Category Capture to connect Twitch and select your Game Capture sources.

[Files]
Source: "{#PluginRoot}\obs-category-capture.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PluginRoot}\data\locale\en-US.ini"; DestDir: "{app}\data\locale"; Flags: ignoreversion
Source: "{#ProjectRoot}\LICENSE"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "{#ProjectRoot}\data\Getting started.txt"; DestDir: "{app}\data"; Flags: ignoreversion
Source: "{#ProjectRoot}\docs\settings-window.png"; DestDir: "{app}\data\docs"; Flags: ignoreversion


[Code]
function IsOBSRunning: Boolean;
var
  Locator, Services, Instances: Variant;
begin
  Result := False;
  try
    Locator := CreateOleObject('WbemScripting.SWbemLocator');
    Services := Locator.ConnectServer('.', 'root\CIMV2');
    Instances := Services.ExecQuery('SELECT ProcessId FROM Win32_Process WHERE Name="obs64.exe"');
    Result := Instances.Count > 0;
  except
    Log('Could not query running applications. In-use files may prevent installation.');
  end;
end;

function DetectMajor(const Root: String): Integer;
var
  MS, LS: Cardinal;
begin
  Result := 0;
  if Root = '' then Exit;
  if GetVersionNumbers(AddBackslash(Root) + 'bin\64bit\obs64.exe', MS, LS) then
    Result := MS shr 16;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Root: String;
  Major: Integer;
begin
  Result := '';
#ifndef TestRoot
  if IsOBSRunning then begin
    Result := 'Please close OBS Studio before installing Category Capture.';
    Exit;
  end;
#endif
  Major := 0;
  if RegQueryStringValue(HKLM64, 'SOFTWARE\OBS Studio', '', Root) then
    Major := DetectMajor(Root);
  if (Major = 0) and RegQueryStringValue(HKLM32, 'SOFTWARE\OBS Studio', '', Root) then
    Major := DetectMajor(Root);
  if Major = 0 then Major := DetectMajor(ExpandConstant('{commonpf64}\obs-studio'));
  Log(Format('Detected OBS major version %d', [Major]));
  if (Major > 0) and (Major < 33) then
    Result := 'Category Capture requires OBS Studio 33 or later. Update OBS Studio and try again.';
end;

#ifndef TestRoot
function InitializeUninstall: Boolean;
begin
  Result := not IsOBSRunning;
  if not Result then
    SuppressibleMsgBox('Please close OBS Studio before removing Category Capture.', mbError, MB_OK, IDOK);
end;
#endif
