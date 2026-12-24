; A small setup that installs nothing but KokoroSapi.dll (x64 and x86), the way installer\KokoroTTS.iss does: the same
; file flags without regserver, and the same installer\engine_dll.iss. It needs no administrator, writes no registry and
; goes into the folder given with /DIR. Compiled and run by engine_update_test.py:
;   ISCC /DEngineDir=<folder with x64 and x86> /DOutputDir=<folder> [/DAtRestart] engine_update_test.iss
; With AtRestart it leaves the folders as Setup does when it cannot replace an engine before Windows restarts, which it
; does only for an administrator: the old engine at the registered path, the new one beside it as is-*.tmp. With
; /HOLDNEW=yes on its command line it also keeps that file open, so that it cannot be moved.
[Setup]
AppId=KokoroTTS.EngineUpdateTest
AppName=Kokoro TTS engine update test
AppVersion=1.0
DefaultDirName={tmp}\unused
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
CreateUninstallRegKey=no
CloseApplications=no
DisableProgramGroupPage=yes
; stored, not packed: engine_update_test.py damages the x86 engine in a copy of the setup
Compression=none
OutputDir={#OutputDir}
#ifdef AtRestart
OutputBaseFilename=engine-update-test-at-restart
#else
OutputBaseFilename=engine-update-test
#endif

[Files]
#ifdef AtRestart
Source: "{#EngineDir}\x64\KokoroSapi.dll"; DestDir: "{app}\bin\x64"; DestName: "is-TEST1.tmp"; Flags: ignoreversion 64bit; AfterInstall: HoldNewEngine
Source: "{#EngineDir}\x86\KokoroSapi.dll"; DestDir: "{app}\bin\x86"; DestName: "is-TEST1.tmp"; Flags: ignoreversion 32bit; AfterInstall: HoldNewEngine
#else
Source: "{#EngineDir}\x64\KokoroSapi.dll"; DestDir: "{app}\bin\x64"; Flags: ignoreversion 64bit restartreplace uninsrestartdelete; BeforeInstall: MoveHeldEngineAside
Source: "{#EngineDir}\x86\KokoroSapi.dll"; DestDir: "{app}\bin\x86"; Flags: ignoreversion 32bit restartreplace uninsrestartdelete; BeforeInstall: MoveHeldEngineAside
#endif

#include "..\..\installer\engine_dll.iss"

#ifdef AtRestart
[Code]
var
  NewEngine: TFileStream;

procedure HoldNewEngine();
begin
  if ExpandConstant('{param:HOLDNEW}') = 'yes' then
    NewEngine := TFileStream.Create(ExpandConstant(CurrentFilename), fmOpenRead or fmShareDenyNone);   { until Setup exits }
end;
#endif
