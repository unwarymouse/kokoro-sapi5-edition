; A small setup that installs nothing but KokoroSapi.dll (x64 and x86), the way installer\KokoroTTS.iss does: the same
; file flags without regserver, and the same installer\engine_dll.iss. It needs no administrator, writes no registry and
; goes into the folder given with /DIR. Compiled and run by engine_update_test.py:
;   ISCC /DEngineDir=<folder with x64 and x86> /DOutputDir=<folder> engine_update_test.iss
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
OutputBaseFilename=engine-update-test

[Files]
Source: "{#EngineDir}\x64\KokoroSapi.dll"; DestDir: "{app}\bin\x64"; Flags: ignoreversion 64bit restartreplace uninsrestartdelete; BeforeInstall: MoveHeldEngineAside
Source: "{#EngineDir}\x86\KokoroSapi.dll"; DestDir: "{app}\bin\x86"; Flags: ignoreversion 32bit restartreplace uninsrestartdelete; BeforeInstall: MoveHeldEngineAside

#include "..\..\installer\engine_dll.iss"
