; Kokoro TTS - SAPI 5 edition. Compiled by `python build.py installer`:
;   ISCC /DMyAppVersion=<ver> /DStageDir=<dist\stage> /DOutputDir=<dist> installer\KokoroTTS.iss
; The [Files] list mirrors dist\stage file by file. The source is not in the setup: it is the separate
; dist\KokoroTTS-Source-<ver>.zip, distributed beside it (LICENSES\README.txt). A file
; that a SAPI program still held while `build.py stage` ran is left there renamed to *.old: explicit names and
; Excludes: "*.old" keep those out of the setup.
#ifndef MyAppVersion
  #define MyAppVersion "0.0.0"
#endif
#ifndef StageDir
  #define StageDir "..\dist\stage"
#endif
#ifndef OutputDir
  #define OutputDir "..\dist"
#endif
#define MyAppName "Kokoro TTS"
#define EngineClsid "{{CBC5DA50-4E49-489D-B376-E9887EDE667A}"
#define DefaultVoice "af_heart"
; The catalogue's languages (data\voices.json) as SAPI's hex LCIDs: en-US, en-GB, es-ES, fr-FR, it-IT, pt-BR, hi-IN.
#define TokenLanguages "409;809;C0A;40C;410;416;439"
#define TokenKey "SOFTWARE\Microsoft\Speech\Voices\Tokens\KokoroTTS"

[Setup]
AppId={{82E4320C-B4C3-4CB9-A5AC-0279F69BB498}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher=Kokoro TTS SAPI 5 edition
AppComments=Kokoro neural text to speech as a Windows SAPI 5 voice
VersionInfoVersion={#MyAppVersion}
DefaultDirName={autopf}\Kokoro TTS
DefaultGroupName=Kokoro TTS
DisableProgramGroupPage=yes
DisableWelcomePage=no
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir={#OutputDir}
OutputBaseFilename=KokoroTTS-Setup-{#MyAppVersion}
; Compression, measured 2026-12-18 on a busy 16-core machine (the times are rough): lzma2/max gives a 325.9 MB setup
; in about 41 s, lzma2/ultra64 325.7 MB (0.07 % smaller) in about 69 s, and the model stored uncompressed
; (nocompression) 351.7 MB in about 14 s. Storing the fp32 model would make the setup 8 % (26 MB) larger to save its
; unpack at install time (Python's LZMA, a stand-in for Setup's, took about 18 s for it under that load), so it is
; compressed. A single setup of ~326 MB needs no DiskSpanning (Inno needs that only beyond about 2 GB).
Compression=lzma2/max
SolidCompression=yes
LZMAUseSeparateProcess=yes
WizardStyle=modern
LicenseFile={#StageDir}\LICENSES\GPL-3.0.txt
InfoBeforeFile=info-before.txt
SetupIconFile=kokoro.ico
UninstallDisplayIcon={app}\bin\KokoroVoiceSettings.exe
UninstallDisplayName={#MyAppName}
; Setup may close the host and the Settings window, never a SAPI program (a screen reader) because it holds
; KokoroSapi.dll: that DLL is moved aside and the program keeps it (engine_dll.iss).
CloseApplications=yes
CloseApplicationsFilter=*.exe,*.dll
CloseApplicationsFilterExcludes=KokoroSapi.dll
RestartApplications=no
; The host looks for this mutex (src\host\main.cpp): while Setup copies, files of two versions are no damage to warn of.
SetupMutex=KokoroTTS.SAPI.Setup,Global\KokoroTTS.SAPI.Setup

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "defaultvoice"; Description: "Make Kokoro TTS my default Windows voice"; Flags: unchecked

[Files]
; restartreplace only serves where MoveHeldEngineAside (engine_dll.iss) could not make way for the new engine, and
; PutNewEngineInPlace tries once more before Setup ends.
Source: "{#StageDir}\bin\x64\KokoroSapi.dll"; DestDir: "{app}\bin\x64"; Flags: ignoreversion regserver 64bit restartreplace uninsrestartdelete; BeforeInstall: MoveHeldEngineAside
Source: "{#StageDir}\bin\x86\KokoroSapi.dll"; DestDir: "{app}\bin\x86"; Flags: ignoreversion regserver 32bit restartreplace uninsrestartdelete; BeforeInstall: MoveHeldEngineAside
; The host's files: a host that a SAPI program starts again between the shutdown in CurStepChanged and the copy (or
; the uninstaller's delete) holds them, so they are replaced or deleted at the next restart instead of failing.
; What onnxruntime.dll imports (the Visual C++ runtime: nothing else staged uses it, all of this project's binaries are
; built with the static runtime), then onnxruntime.dll, then the host: a screen reader may start a host between two
; copies, and an old host runs with a newer runtime (it asks ONNX Runtime for its own, older API version), not the
; other way round. Only onnxruntime.dll of ONNX Runtime: onnxruntime_providers_shared.dll serves the GPU providers.
Source: "{#StageDir}\bin\vcruntime140.dll"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#StageDir}\bin\vcruntime140_1.dll"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#StageDir}\bin\msvcp140.dll"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#StageDir}\bin\msvcp140_1.dll"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#StageDir}\bin\onnxruntime.dll"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#StageDir}\bin\KokoroSapiHost.exe"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#StageDir}\bin\KokoroVoiceSettings.exe"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace uninsrestartdelete
; eSpeak NG's data (the host phonemizes with it; the English dictionary is the one patches\espeak-ng compiles).
; files.sha256 last: it vouches for the others, also to a host of another version (src\host\espeak_files.h).
Source: "{#StageDir}\espeak-ng-data\*"; Excludes: "*.old,files.sha256"; DestDir: "{app}\espeak-ng-data"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\espeak-ng-data\files.sha256"; DestDir: "{app}\espeak-ng-data"; Flags: ignoreversion
; The model folder: kokoro-v1.0.onnx (the fp32 Kokoro-82M v1.0 model, 325 MB, read only by the host), its 41 voices
; (voices\<id>.bin), the voice catalogue (voices.json, which the Settings window reads too) and misaki's English lexicons
; (lexicon\*.json). uninsrestartdelete: a host that a screen reader starts again during the uninstall holds the model
; while it loads it, and the 325 MB file would stay behind for good.
Source: "{#StageDir}\model\*"; Excludes: "*.old"; DestDir: "{app}\model"; Flags: ignoreversion recursesubdirs createallsubdirs uninsrestartdelete
Source: "{#StageDir}\LICENSES\*"; Excludes: "*.old"; DestDir: "{app}\LICENSES"; Flags: ignoreversion
; The normalization bias dictionaries (spec 3.4a); the uninstaller removes them, and the folder with {app}.
Source: "{#StageDir}\bias\*.json"; DestDir: "{app}\bias"; Flags: ignoreversion

[Dirs]
; The voices the user adds (Add voice in the Settings window): never Setup's files, so an update leaves them alone and
; the uninstaller asks (AskAboutAddedVoices).
Name: "{app}\voices"

[Registry]
Root: HKLM64; Subkey: "{#TokenKey}"; Flags: uninsdeletekey
Root: HKLM64; Subkey: "{#TokenKey}"; ValueType: string; ValueName: ""; ValueData: "Kokoro TTS"
Root: HKLM64; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "409"; ValueData: "Kokoro TTS"
Root: HKLM64; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "CLSID"; ValueData: "{#EngineClsid}"
Root: HKLM64; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "InstallDir"; ValueData: "{app}"
Root: HKLM64; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "DefaultVoice"; ValueData: "{#DefaultVoice}"
Root: HKLM64; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Name"; ValueData: "Kokoro TTS"
Root: HKLM64; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Vendor"; ValueData: "Kokoro (hexgrad)"
Root: HKLM64; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Language"; ValueData: "{#TokenLanguages}"
Root: HKLM64; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Gender"; ValueData: "Female"
Root: HKLM64; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Age"; ValueData: "Adult"
Root: HKLM64; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Version"; ValueData: "{#MyAppVersion}"
Root: HKLM64; Subkey: "{#TokenKey}\UI\EngineProperties"; ValueType: string; ValueName: "CLSID"; ValueData: "{#EngineClsid}"
Root: HKLM32; Subkey: "{#TokenKey}"; Flags: uninsdeletekey
Root: HKLM32; Subkey: "{#TokenKey}"; ValueType: string; ValueName: ""; ValueData: "Kokoro TTS"
Root: HKLM32; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "409"; ValueData: "Kokoro TTS"
Root: HKLM32; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "CLSID"; ValueData: "{#EngineClsid}"
Root: HKLM32; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "InstallDir"; ValueData: "{app}"
Root: HKLM32; Subkey: "{#TokenKey}"; ValueType: string; ValueName: "DefaultVoice"; ValueData: "{#DefaultVoice}"
Root: HKLM32; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Name"; ValueData: "Kokoro TTS"
Root: HKLM32; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Vendor"; ValueData: "Kokoro (hexgrad)"
Root: HKLM32; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Language"; ValueData: "{#TokenLanguages}"
Root: HKLM32; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Gender"; ValueData: "Female"
Root: HKLM32; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Age"; ValueData: "Adult"
Root: HKLM32; Subkey: "{#TokenKey}\Attributes"; ValueType: string; ValueName: "Version"; ValueData: "{#MyAppVersion}"
Root: HKLM32; Subkey: "{#TokenKey}\UI\EngineProperties"; ValueType: string; ValueName: "CLSID"; ValueData: "{#EngineClsid}"

[Icons]
Name: "{group}\Kokoro TTS Voice Settings"; Filename: "{app}\bin\KokoroVoiceSettings.exe"
Name: "{group}\Uninstall Kokoro TTS"; Filename: "{uninstallexe}"

[Run]
Filename: "{app}\bin\KokoroVoiceSettings.exe"; Parameters: "--set-default"; Flags: runhidden runasoriginaluser waituntilterminated; Tasks: defaultvoice
Filename: "{app}\bin\KokoroVoiceSettings.exe"; Description: "Open Kokoro TTS Voice Settings"; Flags: postinstall nowait skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{app}\bin\KokoroSapiHost.exe"; Parameters: "--shutdown-all"; Flags: runhidden waituntilterminated skipifdoesntexist; RunOnceId: "StopKokoroHosts"

#include "engine_dll.iss"

[Code]
const
  WM_CLOSE = $0010;
  SettingsWindowTitle = 'Kokoro TTS Voice Settings';

var
  ResultCode: Integer;

{ Installing into another folder: the host of the old one would hold the user's voice pipe against the new one. Run as
  the user and not elevated, because an old folder outside Program Files may be writable for anyone. }
procedure StopHostOfOtherFolder();
var
  OldDir: String;
begin
  if RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Speech\Voices\Tokens\KokoroTTS', 'InstallDir', OldDir) and (OldDir <> '')
    and (CompareText(RemoveBackslashUnlessRoot(OldDir), RemoveBackslashUnlessRoot(ExpandConstant('{app}'))) <> 0)
    and FileExists(AddBackslash(OldDir) + 'bin\KokoroSapiHost.exe') then
    ExecAsOriginalUser(AddBackslash(OldDir) + 'bin\KokoroSapiHost.exe', '--shutdown-all', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then   { before the registry section names the new folder }
    StopHostOfOtherFolder();
  { On an upgrade, stop the running hosts so the host exe and the runtime DLLs can be replaced (it waits for them to
    exit). Once more when everything is in place: a screen reader that speaks with Kokoro TTS while Setup copies starts a
    host again, which loaded the old model, lexicons and catalogue and would serve them until that program exits. Its
    next utterance starts a new host. }
  if ((CurStep = ssInstall) or (CurStep = ssPostInstall)) and FileExists(ExpandConstant('{app}\bin\KokoroSapiHost.exe')) then
    Exec(ExpandConstant('{app}\bin\KokoroSapiHost.exe'), '--shutdown-all', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

{ The Settings window runs from bin: close it, as its Cancel button would (nothing is saved), so that its exe can be
  deleted. A window still there after 3 s only keeps the exe until the next restart (uninsrestartdelete). Not from
  InitializeUninstall: that runs before Uninstall asks "Are you sure", and a No there must leave the window, and what
  is not yet saved in it, alone. }
procedure CloseSettingsWindow();
var
  Wnd, Posted: HWND;
  Waited: Integer;
begin
  Posted := 0;
  Waited := 0;
  Wnd := FindWindowByWindowName(SettingsWindowTitle);
  while (Wnd <> 0) and (Waited < 3000) do begin
    if Wnd <> Posted then begin   { once per window: a second one open is closed too }
      PostMessage(Wnd, WM_CLOSE, 0, 0);
      Posted := Wnd;
    end;
    Sleep(100);
    Waited := Waited + 100;
    Wnd := FindWindowByWindowName(SettingsWindowTitle);
  end;
  if Posted <> 0 then begin
    if Wnd = 0 then
      Log('The Kokoro TTS Voice Settings window was closed.')
    else
      Log('The Kokoro TTS Voice Settings window is still open: its exe is deleted at the next restart.');
  end;
end;

{ The voices the user added are the user's: deleted only on a Yes; a silent uninstall keeps them. }
procedure AskAboutAddedVoices();
var
  Dir: String;
  Found: TFindRec;
  Any: Boolean;
begin
  Dir := ExpandConstant('{app}\voices');
  Any := False;
  if FindFirst(Dir + '\*', Found) then
  try
    repeat
      if (Found.Name <> '.') and (Found.Name <> '..') then
        Any := True;
    until not FindNext(Found);
  finally
    FindClose(Found);
  end;
  { SuppressibleMsgBox alone would still ask in a silent uninstall without /SUPPRESSMSGBOXES. }
  if Any and not UninstallSilent() and (SuppressibleMsgBox('Delete the voices you added to Kokoro TTS as well?' + #13#10 + #13#10 + Dir, mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES) then begin
    DelTree(Dir, True, True, True);
    RemoveDir(ExpandConstant('{app}'));
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then begin
    { SetupMutex is Setup's alone. A screen reader starts a host again while its files are deleted one by one: without
      the mutex that host tells the user that Kokoro TTS is damaged and Setup should repair it. }
    CreateMutex('Global\KokoroTTS.SAPI.Setup');
    CloseSettingsWindow();
  end;
  if CurUninstallStep = usPostUninstall then   { the hosts are stopped by now }
    AskAboutAddedVoices();
end;
