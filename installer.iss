; Inno Setup 6 Script for VirtualCamNative
; Ultra-low-latency C++20 DirectShow & MediaFoundation Virtual Camera

#ifndef MyAppName
#define MyAppName "VirtualCam"
#endif
#ifndef MyAppVersion
#define MyAppVersion "3.5.0"
#endif
#define MyAppPublisher "dimalinau-lab"
#define MyAppURL "https://github.com/dimalinau-lab/Virtual-Camera"
#define MyAppExeName "VirtualCam.exe"
#ifndef OutputBaseFilename
#define OutputBaseFilename "VirtualCam_Setup_v" + MyAppVersion
#endif

[Setup]
AppId={{E5D4B2A1-8899-4A7B-91E2-F4A3C8B71201}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
OutputDir=installer_output
OutputBaseFilename={#OutputBaseFilename}
SetupIconFile=bin\icon.ico
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
CloseApplications=yes
CloseApplicationsFilter=*.exe,*.dll
PrivilegesRequired=admin

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "ukrainian"; MessagesFile: "compiler:Languages\Ukrainian.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "vbcable"; Description: "Install VB-Audio Virtual Cable (Virtual Microphone)"; GroupDescription: "Virtual Audio Driver:"; Flags: checkedonce

[Files]
; Main Executable & Virtual Camera COM Driver
Source: "bin\VirtualCam.exe"; DestDir: "{app}"; Flags: ignoreversion restartreplace
Source: "bin\VirtualCam.exe"; DestDir: "{app}"; DestName: "VirtualCamNative.exe"; Flags: ignoreversion restartreplace
Source: "bin\VirtualCam.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace
Source: "bin\VirtualCam32.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace skipifsourcedoesntexist
Source: "bin\WebView2Loader.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace
Source: "bin\onnxruntime.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace skipifsourcedoesntexist
Source: "bin\models\*"; DestDir: "{app}\models"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "bin\icon.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "RELEASE_NOTES.md"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist

; Structured Subdirectories (adb, ffmpeg, web)
Source: "bin\adb\*"; DestDir: "{app}\adb"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "bin\ffmpeg\avcodec-*.dll"; DestDir: "{app}\ffmpeg"; Flags: ignoreversion
Source: "bin\ffmpeg\avutil-*.dll"; DestDir: "{app}\ffmpeg"; Flags: ignoreversion
Source: "bin\ffmpeg\swscale-*.dll"; DestDir: "{app}\ffmpeg"; Flags: ignoreversion
Source: "bin\ffmpeg\swresample-*.dll"; DestDir: "{app}\ffmpeg"; Flags: ignoreversion
Source: "bin\web\*"; DestDir: "{app}\web"; Flags: ignoreversion recursesubdirs createallsubdirs

; VC++ Runtime Redistributable & Virtual Audio Cable -> {tmp} (удаляются после установки)
Source: "redist\VC_redist.x64.exe"; DestDir: "{tmp}"; Flags: ignoreversion deleteafterinstall
Source: "driver\*"; DestDir: "{tmp}\driver"; Flags: ignoreversion recursesubdirs createallsubdirs deleteafterinstall

[InstallDelete]
; Очистка устаревших файлов из корня при переходе на модульную структуру
Type: files; Name: "{app}\av*.dll"
Type: files; Name: "{app}\sw*.dll"
Type: files; Name: "{app}\ffmpeg.exe"
Type: files; Name: "{app}\ffplay.exe"
Type: files; Name: "{app}\ffprobe.exe"
Type: files; Name: "{app}\adb.exe"
Type: files; Name: "{app}\AdbWin*.dll"
Type: files; Name: "{app}\index*.html"
Type: files; Name: "{app}\tailwind.min.js"
Type: files; Name: "{app}\anime.min.js"
Type: files; Name: "{app}\translations.js"
Type: files; Name: "{app}\app_core.js"
Type: files; Name: "{app}\run_*.txt"
Type: files; Name: "{app}\std*.txt"
Type: files; Name: "{app}\apply_update.*"
Type: files; Name: "{app}\*.download"
Type: files; Name: "{app}\*.old"
Type: files; Name: "{app}\*.pending"
Type: files; Name: "{app}\NativeMFVirtualCam.dll"
Type: files; Name: "{autodesktop}\VirtualCamNative.lnk"
Type: files; Name: "{group}\VirtualCamNative.lnk"

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\icon.ico"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\icon.ico"; Tasks: desktopicon

[Run]
; Silent installation of Microsoft Visual C++ runtime if needed
Filename: "{tmp}\VC_redist.x64.exe"; Parameters: "/passive /norestart"; Flags: runhidden waituntilterminated; StatusMsg: "Configuring Microsoft Visual C++ 2015-2022 Redistributable..."
; Silent registration of 64-bit DirectShow & MediaFoundation Virtual Camera COM filter
Filename: "regsvr32.exe"; Parameters: "/s ""{app}\VirtualCam.dll"""; Flags: runhidden waituntilterminated; StatusMsg: "Registering DirectShow Virtual Camera Filter..."
; Silent registration of 32-bit DirectShow Virtual Camera COM filter (for 32-bit browsers/apps)
Filename: "{syswow64}\regsvr32.exe"; Parameters: "/s ""{app}\VirtualCam32.dll"""; Flags: runhidden waituntilterminated; Check: FileExists(ExpandConstant('{app}\VirtualCam32.dll')); StatusMsg: "Registering 32-bit DirectShow Virtual Camera Filter..."
; Optional installation of VB-Audio Virtual Cable driver
Filename: "{tmp}\driver\VBCABLE_Setup_x64.exe"; Parameters: "-i -h"; Flags: runhidden waituntilterminated; Tasks: vbcable; StatusMsg: "Installing VB-Audio Virtual Cable..."
; Allow inbound UDP 8888 for QR Pairing & LAN device discovery
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""VirtualCam LAN & QR Discovery (UDP 8888)"" dir=in action=allow protocol=UDP localport=8888 profile=private,domain"; Flags: runhidden waituntilterminated; StatusMsg: "Configuring Windows Firewall for QR Pairing..."
; Launch VirtualCamNative
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallRun]
; Silent unregistration of COM Virtual Camera filter
Filename: "regsvr32.exe"; Parameters: "/u /s ""{app}\VirtualCam.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregVirtualCamDll"
Filename: "{syswow64}\regsvr32.exe"; Parameters: "/u /s ""{app}\VirtualCam32.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregVirtualCam32Dll"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""VirtualCam LAN & QR Discovery (UDP 8888)"""; Flags: runhidden waituntilterminated; RunOnceId: "RemoveVcamFirewallRule"
