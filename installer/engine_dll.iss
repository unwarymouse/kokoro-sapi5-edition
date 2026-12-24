; KokoroSapi.dll while programs hold it: a DLL that a program has loaded cannot be overwritten or deleted, but Windows
; lets it be renamed. So the held one is moved aside and the new one goes to the registered path at once: programs that
; run keep the old engine until they are opened again, all others load the new one. (With restartreplace alone, up to
; 1.1.3, every program loaded the old engine until Windows was restarted, beside the new host and Settings window.)
; Also here: an update that an earlier setup left for the next restart must not undo this one.
; Included by KokoroTTS.iss and by tests\setup_test\engine_update_test.iss, which tries it out.

[Code]
function SetFileAttributesW(Filename: String; Attributes: DWORD): BOOL;
external 'SetFileAttributesW@kernel32.dll stdcall setuponly';

{ What earlier setups left in bin\x64 or bin\x86 (the engine) or in bin itself (the host's files): engines they moved
  aside (*.old), and files that restartreplace put there to replace the ones in use at the next restart (is-*.tmp): not
  restarted since, Windows would then put those older files over the ones installed now. Setup means to stop when such a
  replacement is waiting, but 6.7.3 does not know Windows 10's way of writing it down ("*1!" before the name). With its
  file gone Windows has nothing to put there. Only before Setup makes an is-*.tmp of its own in Dir: at ssInstall or in
  the BeforeInstall of the first file there. An engine that a program still holds stays. }
procedure DeleteLeftovers(const Dir: String);
begin
  DelTree(Dir + '\KokoroSapi.dll*.old', False, True, False);
  DelTree(Dir + '\is-*.tmp', False, True, False);
end;

{ A loaded DLL cannot be opened for writing, nor can a file that a program has open without sharing it. }
function IsHeld(const Filename: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  try
    Stream := TFileStream.Create(Filename, fmOpenReadWrite or fmShareDenyNone);
    Stream.Free;
  except
    Result := True;
  end;
end;

{ Renames Dll to a free name beside it and returns that name, '' when Windows does not let it. }
function MoveAside(const Dll: String): String;
var
  N: Integer;
begin
  Result := Dll + '.old';
  N := 0;
  while FileExists(Result) do begin   { an older engine that is still loaded has that name }
    N := N + 1;
    Result := Dll + '.' + IntToStr(N) + '.old';
  end;
  if not RenameFile(Dll, Result) then begin
    Log('A program holds ' + Dll + ' and it could not be moved aside.');
    Result := '';
  end;
end;

{ Not a reason to restart Windows: a moved engine goes with the next restart whenever that is, else with the next setup
  or the uninstaller. A folder goes only if it is empty then (MoveFileEx). }
procedure DeleteAtRestart(const Path: String);
begin
  try
    RestartReplace(Path, '');
  except
    Log('Windows will not delete ' + Path + ' at the next restart: ' + GetExceptionMessage);
  end;
end;

{ BeforeInstall of both KokoroSapi.dll entries. A copy of the old engine takes the place of the moved one, for Setup to
  replace like any file: a program that starts just then, or an installation that is cancelled before the new engine is
  there, finds a working one. When a step fails, the DLL stays where it was, for restartreplace and
  PutNewEngineInPlace. }
procedure MoveHeldEngineAside();
var
  Dll, Aside: String;
begin
  Dll := ExpandConstant(CurrentFilename);
  DeleteLeftovers(ExtractFileDir(Dll));
  if not FileExists(Dll) then
    Exit;
  { A read-only DLL would pass for a held one, Setup would not overwrite its copy unasked, and Windows would not delete
    it at a restart. }
  SetFileAttributesW(Dll, FILE_ATTRIBUTE_NORMAL);
  if not IsHeld(Dll) then
    Exit;
  Aside := MoveAside(Dll);
  if Aside = '' then
    Exit;
  if not CopyFile(Aside, Dll, True) then begin
    Log('No room for a copy of ' + Dll + ': the one that a program holds is put back.');
    RenameFile(Aside, Dll);
    Exit;
  end;
  Log('A program holds ' + Dll + ': moved to ' + Aside + '.');
  DeleteAtRestart(Aside);
end;

{ A program that loaded the copy before Setup could replace it holds that one, and Setup (restartreplace) has left the
  new engine beside it, as is-*.tmp, for the next restart. MoveHeldEngineAside deleted older ones, so an is-*.tmp is this
  Setup's: it takes the registered path now, and Windows, which finds no such file at the restart, does nothing. What a
  script cannot take back: Setup still offers the restart, and it registers its DLLs at the next logon. Until then the
  registration of the version before serves, which names the same path. }
procedure PutNewEngineInPlace(const Dir: String);
var
  Dll, NewDll, Aside: String;
  Found: TFindRec;
begin
  if not FindFirst(Dir + '\is-*.tmp', Found) then
    Exit;
  FindClose(Found);
  NewDll := Dir + '\' + Found.Name;
  Dll := Dir + '\KokoroSapi.dll';
  Aside := MoveAside(Dll);
  if Aside = '' then
    Exit;
  if not RenameFile(NewDll, Dll) then begin
    Log(NewDll + ' could not take the place of ' + Dll + ': the old one is put back until the next restart.');
    RenameFile(Aside, Dll);
    Exit;
  end;
  Log('A program holds ' + Dll + ': moved to ' + Aside + ', and ' + NewDll + ' to its place.');
  DeleteAtRestart(Aside);
end;

<event('CurStepChanged')>
procedure EngineStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
    DeleteLeftovers(ExpandConstant('{app}\bin'));
  if CurStep = ssPostInstall then begin
    PutNewEngineInPlace(ExpandConstant('{app}\bin\x64'));
    PutNewEngineInPlace(ExpandConstant('{app}\bin\x86'));
  end;
end;

{ Not a folder that is a link to another: Windows would take the link away, also from under a Kokoro TTS that was
  installed again through it. }
procedure DeleteFolderAtRestart(const Dir: String);
var
  Found: TFindRec;
begin
  if not FindFirst(Dir, Found) then
    Exit;
  FindClose(Found);
  if Found.Attributes and FILE_ATTRIBUTE_REPARSE_POINT = 0 then
    DeleteAtRestart(Dir);
end;

<event('CurUninstallStepChanged')>
procedure EngineUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then begin   { before the uninstaller removes the emptied folders }
    DeleteLeftovers(ExpandConstant('{app}\bin\x64'));
    DeleteLeftovers(ExpandConstant('{app}\bin\x86'));
    DeleteLeftovers(ExpandConstant('{app}\bin'));
  end;
  { An engine that a program still holds keeps its folder. Windows deletes in the order in which it was asked to: the
    engine (asked when it was moved aside), then the folders, inner ones first. It leaves a folder that is not empty: one
    with voices that the user kept (AskAboutAddedVoices comes after this), or Kokoro TTS installed again before then. }
  if CurUninstallStep = usPostUninstall then begin
    DeleteFolderAtRestart(ExpandConstant('{app}\bin\x64'));
    DeleteFolderAtRestart(ExpandConstant('{app}\bin\x86'));
    DeleteFolderAtRestart(ExpandConstant('{app}\bin'));
    DeleteFolderAtRestart(ExpandConstant('{app}'));
  end;
end;
