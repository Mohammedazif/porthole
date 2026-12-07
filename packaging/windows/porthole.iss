; Point BuildDir at the extracted and verified Windows portable payload.
#ifndef BuildDir
#define BuildDir "."
#endif
#ifndef PortholeVersion
#define PortholeVersion "0.2.0"
#endif
#define ExplorerPackageFile "Porthole.Explorer.msix"
#if FileExists(AddBackslash(BuildDir) + ExplorerPackageFile)
#define InstallExplorerPackage
#endif

[Setup]
AppId={{8F4C1A2E-6B7D-4E19-9C30-5A1D7E2B64F8}
AppName=Porthole
AppVersion={#PortholeVersion}
AppPublisher=Porthole
DefaultDirName={autopf}\Porthole
DefaultGroupName=Porthole
DisableProgramGroupPage=yes
OutputBaseFilename=Porthole-{#PortholeVersion}-Windows-x64-Setup
SetupIconFile=..\..\branding\porthole\app-icons\desktop\porthole.ico
UninstallDisplayIcon={app}\porthole.exe
WizardStyle=modern dynamic windows11
WizardSmallImageFile=..\..\branding\porthole\png\on-light\porthole-icon-64.png, ..\..\branding\porthole\png\on-light\porthole-icon-128.png, ..\..\branding\porthole\png\on-light\porthole-icon-256.png
WizardSmallImageFileDynamicDark=..\..\branding\porthole\png\on-dark\porthole-icon-64.png, ..\..\branding\porthole\png\on-dark\porthole-icon-128.png, ..\..\branding\porthole\png\on-dark\porthole-icon-256.png
WizardImageFile=wizard-light.png
WizardImageFileDynamicDark=wizard-dark.png
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.18362
PrivilegesRequired=admin
; Older releases may ignore the graceful shutdown request. Scope the fallback
; to Porthole's installed executables so Setup can upgrade those releases.
CloseApplications=force
CloseApplicationsFilter=porthole.exe,porthole-ble-winrt.exe

[Files]
Source: "switch-*.png"; Flags: dontcopy
Source: "{#BuildDir}\porthole.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\ble-winrt\*"; DestDir: "{app}\ble-winrt"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#BuildDir}\ocr\*"; DestDir: "{app}\ocr"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#BuildDir}\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#BuildDir}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
#ifdef InstallExplorerPackage
Source: "{#BuildDir}\{#ExplorerPackageFile}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildDir}\explorer-assets\*.png"; DestDir: "{app}\explorer-assets"; Flags: ignoreversion
#endif

[Icons]
Name: "{group}\Porthole"; Filename: "{app}\porthole.exe"; WorkingDir: "{app}"
Name: "{group}\Uninstall Porthole"; Filename: "{uninstallexe}"; IconFilename: "{app}\porthole.exe"
Name: "{commonstartup}\Porthole"; Filename: "{app}\porthole.exe"; Parameters: "--start-in-tray"; WorkingDir: "{app}"; Tasks: startwithwindows

[Tasks]
Name: "startwithwindows"; Description: "Start Porthole at sign-in for all users"

[Messages]
WizardSelectTasks=Installation options
SelectTasksDesc=Choose whether Porthole starts in the system tray at sign-in.
ReadyMemoTasks=Installation options
FinishedHeadingLabel=Porthole is installed
FinishedLabel=Porthole is ready to pair with your iPhone.

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueName: "Porthole"; Flags: dontcreatekey uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\*\shell\Porthole"; Flags: dontcreatekey uninsdeletekey

[InstallDelete]
Type: files; Name: "{commonstartup}\Porthole.lnk"; Tasks: not startwithwindows

[Run]
Filename: "{app}\porthole.exe"; WorkingDir: "{app}"; Description: "Open Porthole"; Flags: postinstall nowait skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoLogo -NoProfile -NonInteractive -Command ""Get-AppxPackage -Name 'Porthole.Explorer' -AllUsers | Remove-AppxPackage -AllUsers"""; Flags: runhidden; MinVersion: 10.0.22000; RunOnceId: "removeExplorerPackage"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Porthole Installed TCP"" program=""{app}\porthole.exe"""; Flags: runhidden; RunOnceId: "removeTcpFirewall"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Porthole Installed UDP"" program=""{app}\porthole.exe"""; Flags: runhidden; RunOnceId: "removeUdpFirewall"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Porthole Installed mDNS"" program=""{sys}\svchost.exe"" service=Dnscache"; Flags: runhidden; RunOnceId: "removeMdnsFirewall"

[Code]
const
  StartupTask = 'startwithwindows';
  StartupTitle = 'Start Porthole at sign-in for all users';
  StartupDefaultVersion = 'LaunchAtSignInDefault';
  LaunchTitle = 'Open Porthole';

var
  StartupSwitch, LaunchSwitch: TBitmapButton;
  SwitchOn, SwitchOff: TPngImage;
  ApplyStartupDefault: Boolean;
  RemoveUserData: Boolean;

#ifdef InstallExplorerPackage
procedure CurStepChanged(CurStep: TSetupStep);
var
  InstallPath, Command: String;
  Version: TWindowsVersion;
  ExitCode: Integer;
begin
  if CurStep <> ssPostInstall then
    Exit;
  GetWindowsVersionEx(Version);
  if (Version.Major < 10) or ((Version.Major = 10) and (Version.Build < 22000)) then
    Exit;
  InstallPath := ExpandConstant('{app}');
  StringChangeEx(InstallPath, '''', '''''', True);
  Command := '-NoLogo -NoProfile -NonInteractive -Command "$ErrorActionPreference = ''Stop''; ' +
    'Get-AppxPackage -Name ''Porthole.Explorer'' | Remove-AppxPackage; ' +
    'Add-AppxPackage -Path ''' + InstallPath + '\{#ExplorerPackageFile}'' -ExternalLocation ''' + InstallPath + '''"';
  if not ExecAsOriginalUser(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'), Command,
    '', SW_HIDE, ewWaitUntilTerminated, ExitCode) then
    Log('Could not launch Windows Explorer package registration.')
  else if ExitCode <> 0 then
    Log(Format('Windows Explorer package registration returned %d.', [ExitCode]));
end;
#endif

function HasTaskOverride: Boolean;
var
  I: Integer;
  Arg: String;
begin
  Result := False;
  for I := 1 to ParamCount do begin
    Arg := Uppercase(ParamStr(I));
    if (Pos('/TASKS=', Arg) = 1) or (Pos('/MERGETASKS=', Arg) = 1) or (Pos('/LOADINF=', Arg) = 1) then begin
      Result := True;
      Exit;
    end;
  end;
end;

procedure RegisterPreviousData(PreviousDataKey: Integer);
begin
  SetPreviousData(PreviousDataKey, StartupDefaultVersion, '1');
end;

procedure UpdateSwitch(Button: TBitmapButton; const Title: String; Enabled: Boolean);
begin
  if Enabled then begin
    Button.PngImage.Assign(SwitchOn);
    Button.Caption := Title + ': On';
  end else begin
    Button.PngImage.Assign(SwitchOff);
    Button.Caption := Title + ': Off';
  end;
end;

procedure OptionClick(Sender: TObject);
begin
  if WizardIsTaskSelected(StartupTask) then
    WizardSelectTasks('!' + StartupTask)
  else
    WizardSelectTasks(StartupTask);
  UpdateSwitch(StartupSwitch, StartupTitle, WizardIsTaskSelected(StartupTask));
end;

procedure LaunchClick(Sender: TObject);
begin
  WizardForm.RunList.Checked[0] := not WizardForm.RunList.Checked[0];
  UpdateSwitch(LaunchSwitch, LaunchTitle, WizardForm.RunList.Checked[0]);
end;

function AddSwitch(Parent: TWinControl; Left, Top: Integer): TBitmapButton;
begin
  Result := TBitmapButton.Create(WizardForm);
  Result.Parent := Parent;
  Result.SetBounds(Left, Top, ScaleX(54), ScaleY(32));
  Result.Anchors := [akTop, akRight];
  Result.Stretch := True;
  Result.TabStop := True;
  Result.Cursor := crHand;
end;

function AddOption(const Title, Description: String; Top: Integer): TBitmapButton;
var
  Heading, Detail: TNewStaticText;
  Page: TNewNotebookPage;
begin
  Page := WizardForm.SelectTasksPage;
  Result := AddSwitch(Page, Page.ClientWidth - ScaleX(54), Top + ScaleY(3));
  Result.OnClick := @OptionClick;

  Heading := TNewStaticText.Create(WizardForm);
  Heading.Parent := Page;
  Heading.Caption := Title;
  Heading.Left := ScaleX(4);
  Heading.Top := Top;
  Heading.Font.Style := [fsBold];
  Heading.FocusControl := Result;

  Detail := TNewStaticText.Create(WizardForm);
  Detail.Parent := Page;
  Detail.AutoSize := False;
  Detail.WordWrap := True;
  Detail.Caption := Description;
  Detail.SetBounds(Heading.Left, Top + ScaleY(20), Result.Left - ScaleX(22), ScaleY(34));
  Detail.Anchors := [akLeft, akTop, akRight];
  WizardForm.AdjustLabelHeight(Detail);
end;

procedure InitializeWizard;
var
  Theme: String;
begin
  ApplyStartupDefault := (GetPreviousData(StartupDefaultVersion, '') <> '1') and not HasTaskOverride;
  WizardForm.RunList.MinItemHeight := ScaleY(32);
  if HighContrastActive then
    Exit;
  if IsDarkInstallMode then
    Theme := 'dark'
  else
    Theme := 'light';
  ExtractTemporaryFile('switch-' + Theme + '-on.png');
  ExtractTemporaryFile('switch-' + Theme + '-off.png');
  SwitchOn := TPngImage.Create;
  SwitchOff := TPngImage.Create;
  SwitchOn.LoadFromFile(ExpandConstant('{tmp}\switch-' + Theme + '-on.png'));
  SwitchOff.LoadFromFile(ExpandConstant('{tmp}\switch-' + Theme + '-off.png'));
  WizardForm.TasksList.Visible := False;
  WizardForm.SelectTasksLabel.Visible := False;
  StartupSwitch := AddOption(StartupTitle,
    'Starts in the system tray when anyone signs in to this PC.', ScaleY(14));
end;

procedure CurPageChanged(CurPageID: Integer);
var
  LaunchLabel: TNewStaticText;
begin
  if CurPageID = wpSelectTasks then begin
    { The previous installer defaulted to Off. Let the installer with the On
      default present it once, then keep the person's choice across upgrades. }
    if ApplyStartupDefault then begin
      WizardSelectTasks(StartupTask);
      ApplyStartupDefault := False;
    end;
    if Assigned(StartupSwitch) then
      UpdateSwitch(StartupSwitch, StartupTitle, WizardIsTaskSelected(StartupTask));
  end;
  if not Assigned(StartupSwitch) then
    Exit;
  if (CurPageID = wpFinished) and (WizardForm.RunList.Items.Count = 1) then begin
    WizardForm.RunList.Visible := False;
    LaunchSwitch := AddSwitch(WizardForm.RunList.Parent,
      WizardForm.RunList.Left + WizardForm.RunList.Width - ScaleX(54),
      WizardForm.RunList.Top);
    LaunchSwitch.OnClick := @LaunchClick;
    LaunchLabel := TNewStaticText.Create(WizardForm);
    LaunchLabel.Parent := LaunchSwitch.Parent;
    LaunchLabel.Left := WizardForm.RunList.Left;
    LaunchLabel.Top := LaunchSwitch.Top + ScaleY(7);
    LaunchLabel.Caption := LaunchTitle;
    LaunchLabel.FocusControl := LaunchSwitch;
    UpdateSwitch(LaunchSwitch, LaunchTitle, WizardForm.RunList.Checked[0]);
  end;
end;

procedure DeinitializeSetup;
begin
  SwitchOn.Free;
  SwitchOff.Free;
end;

{ Porthole adds itself to Send to each time it starts. Remove that shortcut
  when it opens this installation; a shortcut to another copy stays. }
procedure RemoveSendToShortcut;
var
  Link, Target: String;
  Shell, Shortcut: Variant;
begin
  Link := ExpandConstant('{usersendto}\iPhone (Porthole).lnk');
  if not FileExists(Link) then
    Exit;
  try
    Shell := CreateOleObject('WScript.Shell');
    Shortcut := Shell.CreateShortcut(Link);
    Target := Shortcut.TargetPath;
  except
    Log('Could not read the Send to shortcut.');
    Exit;
  end;
  if CompareText(Target, ExpandConstant('{app}\porthole.exe')) <> 0 then
    Exit;
  if not DeleteFile(Link) then
    Log('Could not remove the Send to shortcut.');
end;

{ Pairings, settings and history live in %APPDATA%\Porthole. Updates never
  run the uninstaller, so they keep it; a silent uninstall keeps it too. }
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Labels: TArrayOfString;
begin
  if (CurUninstallStep = usUninstall) and not UninstallSilent then
  begin
    SetArrayLength(Labels, 2);
    Labels[0] := 'Remove';
    Labels[1] := 'Keep';
    RemoveUserData := TaskDialogMsgBox('Also remove your Porthole data?',
      'Paired iPhones, settings and history will be deleted from this PC. Received files are kept.',
      mbConfirmation, MB_YESNO or MB_DEFBUTTON2, Labels, 0) = IDYES;
  end
  else if CurUninstallStep = usPostUninstall then
  begin
    RemoveSendToShortcut;
    if RemoveUserData and not DelTree(ExpandConstant('{userappdata}\Porthole'), True, True, True) then
      Log('Could not remove all Porthole data.');
  end;
end;
