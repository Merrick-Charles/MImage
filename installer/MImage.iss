; MImage Windows x64 Installer Script (Inno Setup 6)
; Usage: ISCC.exe /DAppVersion=1.1.0 /DStageDir="L:\MImageNew\dist\MImage-v1.1.0-win-x64" /DOutputDir="L:\MImageNew\dist" installer\MImage.iss

#ifndef AppVersion
  #define AppVersion "1.1.0"
#endif
#ifndef StageDir
  #define StageDir "..\dist\MImage-v1.1.0-win-x64"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif

[Setup]
AppId={{657EBE72-2F3B-460C-A782-3486108537BF}
AppName=MImage
AppVersion={#AppVersion}
AppVerName=MImage {#AppVersion}
AppPublisher=MImage Contributors
AppPublisherURL=https://github.com/Merrick-Charles/MImage
AppSupportURL=https://github.com/Merrick-Charles/MImage/issues
AppUpdatesURL=https://github.com/Merrick-Charles/MImage/releases
DefaultDirName={autopf}\MImage
DefaultGroupName=MImage
AllowNoIcons=yes
LicenseFile=..\LICENSE
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=MImage-v{#AppVersion}-win-x64-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\MImageNew.exe
ChangesEnvironment=no

[Languages]
Name: "chinesesimplified"; MessagesFile: "compiler:Default.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式(&D)"; GroupDescription: "附加任务:"; Flags: unchecked

[Files]
; Stage directory contains the self-contained unpackaged x64 app, MImageDecodeWorker.exe,
; built-in 4.7MB base MBTiles map, geocoder.db, VC++ runtime DLLs, and licenses.
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\MImage"; Filename: "{app}\MImageNew.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\MImage"; Filename: "{app}\MImageNew.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\MImageNew.exe"; Description: "立即启动 MImage"; Flags: nowait postinstall skipifsilent

[Code]
function IsWebView2Installed(): Boolean;
var
  Version: String;
begin
  Result :=
    RegQueryStringValue(HKEY_LOCAL_MACHINE, 'SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', Version) or
    RegQueryStringValue(HKEY_LOCAL_MACHINE, 'SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', Version) or
    RegQueryStringValue(HKEY_CURRENT_USER, 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', Version);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and (not IsWebView2Installed()) then
  begin
    if not WizardSilent() then
    begin
      MsgBox(
        '未检测到 Microsoft Edge WebView2 运行时。' + #13#10 +
        '相册浏览功能可正常使用；如需使用地图足迹功能，请安装微软官方 WebView2 Runtime：' + #13#10 +
        'https://go.microsoft.com/fwlink/p/?LinkId=2124703',
        mbInformation, MB_OK);
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  DataDir: String;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    DataDir := ExpandConstant('{localappdata}\MImage');
    if DirExists(DataDir) and (not UninstallSilent()) then
    begin
      if MsgBox(
        '是否同时删除用户数据目录（包含相册索引数据库、缩略图缓存与已下载的高清离线地图）？' + #13#10 +
        DataDir + #13#10#13#10 +
        '建议选择“否”以便重装或升级后直接保留照片库和 3GB 离线地图。',
        mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      begin
        DelTree(DataDir, True, True, True);
      end;
    end;
  end;
end;
