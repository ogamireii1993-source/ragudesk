#ifndef MyAppVersion
  #define MyAppVersion "2.0.0"
#endif
#ifndef StageDir
  #define StageDir "..\..\dist\win-stage"
#endif
#ifndef OutputDir
  #define OutputDir "..\..\dist"
#endif
#ifndef IncludeDrivers
  #define IncludeDrivers "1"
#endif

[Setup]
AppId={{8F6A9D3E-4C2B-4B7A-9E1D-7A3C5E2F1042}
AppName=RaguDesk
AppVersion={#MyAppVersion}
AppVerName=RaguDesk {#MyAppVersion}
AppPublisher=RaguDesk
AppPublisherURL=https://github.com/ogamireii1993-source/ragudesk
AppSupportURL=https://github.com/ogamireii1993-source/ragudesk/releases
DefaultDirName={autopf}\RaguDesk
DefaultGroupName=RaguDesk
AllowNoIcons=yes
LicenseFile=..\..\LICENSE
OutputDir={#OutputDir}
OutputBaseFilename=RaguDesk-{#MyAppVersion}-Windows-x64-Setup
SetupIconFile=..\..\assets\ragudesk-icon.ico
UninstallDisplayIcon={app}\RaguDesk.exe
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "autostart"; Description: "Start RaguDesk automatically when Windows starts"; GroupDescription: "System Integration:"; Flags: unchecked
Name: "firewall"; Description: "Add Windows Firewall rules for RaguDesk (TCP 47989, UDP 47988 & 47990)"; GroupDescription: "Network:"
#if IncludeDrivers == "1"
Name: "install_usbip"; Description: "Install usbip-win2 0.9.8.1 driver (DualSense Adaptive Triggers + 4ch Haptics + USB Passthrough)"; GroupDescription: "Bundled Gamepad & USB Drivers:"
Name: "install_vigem"; Description: "Install ViGEmBus 1.22.0 driver (Xbox 360 / DualShock 4 Virtual Controller)"; GroupDescription: "Bundled Gamepad & USB Drivers:"
#endif

[Files]
Source: "{#StageDir}\RaguDesk.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\ragudesk-host.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\ragudesk-client.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\assets\*"; DestDir: "{app}\assets"; Flags: ignoreversion recursesubdirs createallsubdirs
#if IncludeDrivers == "1"
Source: "{#StageDir}\ViGEmClient.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\drivers\USBip-0.9.8.1-x64.exe"; DestDir: "{app}\drivers"; Flags: ignoreversion nocompression
Source: "{#StageDir}\drivers\ViGEmBus_1.22.0_x64_x86_arm64.exe"; DestDir: "{app}\drivers"; Flags: ignoreversion nocompression
#endif

[Icons]
Name: "{group}\RaguDesk"; Filename: "{app}\RaguDesk.exe"
Name: "{group}\RaguDesk Host (CLI)"; Filename: "{app}\ragudesk-host.exe"
Name: "{group}\{cm:UninstallProgram,RaguDesk}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\RaguDesk"; Filename: "{app}\RaguDesk.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "RaguDesk"; ValueData: """{app}\RaguDesk.exe"" --minimized"; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RaguDesk Control (TCP 47989)"""; Flags: runhidden; Tasks: firewall; StatusMsg: "Updating Windows Firewall rules..."
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""RaguDesk Control (TCP 47989)"" dir=in action=allow protocol=TCP localport=47989 profile=any"; Flags: runhidden; Tasks: firewall; StatusMsg: "Configuring Windows Firewall (TCP 47989)..."
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RaguDesk Media & Discovery (UDP)"""; Flags: runhidden; Tasks: firewall; StatusMsg: "Updating Windows Firewall rules..."
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""RaguDesk Media & Discovery (UDP)"" dir=in action=allow protocol=UDP localport=47988,47990 profile=any"; Flags: runhidden; Tasks: firewall; StatusMsg: "Configuring Windows Firewall (UDP 47988, 47990)..."
#if IncludeDrivers == "1"
Filename: "{app}\drivers\USBip-0.9.8.1-x64.exe"; Parameters: "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /COMPONENTS=""main,client"""; Flags: waituntilterminated; Tasks: install_usbip; Check: ShouldInstallUsbip; StatusMsg: "Installing usbip-win2 0.9.8.1 driver (DualSense & USB Passthrough)..."
Filename: "{app}\drivers\ViGEmBus_1.22.0_x64_x86_arm64.exe"; Parameters: "/exenoui /qn /norestart"; Flags: waituntilterminated; Tasks: install_vigem; Check: ShouldInstallVigem; StatusMsg: "Installing ViGEmBus 1.22.0 driver (Xbox / DS4 Virtual Controller)..."
#endif
Filename: "{app}\RaguDesk.exe"; Description: "{cm:LaunchProgram,RaguDesk}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RaguDesk Control (TCP 47989)"""; Flags: runhidden; RunOnceId: "RaguDeskDelFwTcp"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RaguDesk Media & Discovery (UDP)"""; Flags: runhidden; RunOnceId: "RaguDeskDelFwUdp"

#if IncludeDrivers == "1"
[Code]
function IsRunningUnderWine(): Boolean;
begin
  Result := RegKeyExists(HKCU, 'Software\Wine') or RegKeyExists(HKLM, 'Software\Wine');
end;

function ShouldInstallUsbip(): Boolean;
var
  PfDir: String;
  HasExe: Boolean;
  HasDrv: Boolean;
begin
  if IsRunningUnderWine() then
  begin
    Result := False;
    Exit;
  end;
  PfDir := ExpandConstant('{autopf}');
  HasExe := FileExists(PfDir + '\USBip\usbip.exe') or FileExists(PfDir + '\usbip-win2\usbip.exe');
  HasDrv := RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\usbip2_ude') or
            RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\usbip_vhci');
  Result := (not HasExe) or (not HasDrv);
end;

function ShouldInstallVigem(): Boolean;
begin
  if IsRunningUnderWine() then
  begin
    Result := False;
    Exit;
  end;
  Result := not RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\ViGEmBus');
end;
#endif
