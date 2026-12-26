#ifndef AppVersion
  #define AppVersion "1.6.0"
#endif

[Setup]
AppId={{6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E99}
AppName=HKRIME 客语输入法
AppVersion={#AppVersion}
AppVerName=HKRIME 客语输入法 {#AppVersion}
AppPublisher=HKRIME Project
AppPublisherURL=https://github.com/hazukieq/hkrime-win
DefaultDirName={autopf}\HKRIME
DefaultGroupName=HKRIME 客语输入法
OutputDir=dist
OutputBaseFilename=HkrimeSetup-{#AppVersion}-x64
SetupIconFile=..\src\res\hkrime.ico
UninstallDisplayIcon={app}\HkrimeServer.exe
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
DisableWelcomePage=no
DisableProgramGroupPage=yes

[Languages]
Name: "chinesesimp"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[Tasks]
Name: "autostart"; Description: "开机自动启动 HKRIME 后台服务（推荐）"; GroupDescription: "附加选项:"

[Files]
Source: "stage\HkrimeServer.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "stage\HkrimeSettings.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "stage\HkrimeTsf.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "stage\data\*"; DestDir: "{app}\data"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\HKRIME 设置"; Filename: "{app}\HkrimeSettings.exe"
Name: "{group}\HKRIME 配置引导"; Filename: "{app}\HkrimeSettings.exe"; Parameters: "--onboarding"
Name: "{group}\卸载 HKRIME"; Filename: "{uninstallexe}"

[Registry]
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "HKRIME"; ValueData: """{app}\HkrimeServer.exe"""; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{sys}\icacls.exe"; Parameters: """{app}"" /grant ""*S-1-15-2-1:(OI)(CI)(RX)"" /T /C /Q"; StatusMsg: "正在配置 UWP 应用沙盒访问权限…"; Flags: runhidden waituntilterminated
Filename: "{sys}\icacls.exe"; Parameters: """{app}"" /grant ""*S-1-15-2-2:(OI)(CI)(RX)"" /T /C /Q"; StatusMsg: "正在配置 Windows 搜索沙盒访问权限…"; Flags: runhidden waituntilterminated
Filename: "{sys}\regsvr32.exe"; Parameters: "/s ""{app}\HkrimeTsf.dll"""; StatusMsg: "正在注册 Windows TSF 输入法服务…"; Flags: runhidden waituntilterminated
Filename: "powershell.exe"; Parameters: "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -Command ""$l = Get-WinUserLanguageList; $zh = $l | Where-Object {{ $_.LanguageTag -like 'zh-Hans*' }} | Select-Object -First 1; if (-not $zh) {{ $zh = (New-WinUserLanguageList 'zh-Hans-CN')[0]; $l.Add($zh) }}; $tip = '0804:{{6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E01}}{{6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E02}}'; if ($zh.InputMethodTips -notcontains $tip) {{ $zh.InputMethodTips.Add($tip); Set-WinUserLanguageList $l -Force }}"""; StatusMsg: "正在将 HKRIME 添加到系统输入法列表…"; Flags: runhidden waituntilterminated runasoriginaluser
Filename: "{app}\HkrimeServer.exe"; Parameters: "--onboarding"; Description: "启动 HKRIME 并打开首次配置引导（安装方案与下载语言模型）"; Flags: nowait postinstall runasoriginaluser

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM HkrimeSettings.exe"; Flags: runhidden; RunOnceId: "KillHkrimeSettings"
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM HkrimeServer.exe"; Flags: runhidden; RunOnceId: "KillHkrimeServer"
Filename: "powershell.exe"; Parameters: "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -Command ""$l = Get-WinUserLanguageList; $tip = '0804:{{6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E01}}{{6E7B4A21-9D3C-4B8F-A12E-5C8F3A1D7E02}}'; $changed = $false; foreach ($lang in $l) {{ if ($lang.InputMethodTips -contains $tip) {{ [void]$lang.InputMethodTips.Remove($tip); $changed = $true }} }}; if ($changed) {{ Set-WinUserLanguageList $l -Force }}"""; Flags: runhidden waituntilterminated; RunOnceId: "RemoveHkrimeTip"
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\HkrimeTsf.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregHkrimeTsf"

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ResultCode: Integer;
begin
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM HkrimeSettings.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM HkrimeServer.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Result := '';
end;
