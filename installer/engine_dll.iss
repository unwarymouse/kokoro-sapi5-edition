; KokoroSapi.dll while programs hold it: a DLL that a program has loaded cannot be overwritten or deleted, but Windows
; lets it be renamed. So the held one is moved aside and the new one goes to the registered path at once: programs that
; run keep the old engine until they are opened again, all others load the new one. (With restartreplace alone, up to
; 1.1.3, every program loaded the old engine until Windows was restarted, beside the new host and Settings window.)
; Also here: an update that an earlier setup left for the next restart must not undo this one.
; Included by KokoroTTS.iss and by tests\setup_test\engine_update_test.iss, which tries it out.

[Code]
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

{ BeforeInstall of both KokoroSapi.dll entries. A copy of the old engine takes the place of the moved one, for Setup to
  replace like any file: a program that starts just then, or an installation that is cancelled before the new engine is
  there, finds a working one. When a step fails, the DLL stays where it was and restartreplace replaces it at the next
  restart. }
procedure MoveHeldEngineAside();
var
  Dll, Aside: String;
  N: Integer;
begin
  Dll := ExpandConstant(CurrentFilename);
  DeleteLeftovers(ExtractFileDir(Dll));
  if not FileExists(Dll) or not IsHeld(Dll) then
    Exit;
  Aside := Dll + '.old';
  N := 0;
  while FileExists(Aside) do begin   { an older engine that is still loaded has that name }
    N := N + 1;
    Aside := Dll + '.' + IntToStr(N) + '.old';
  end;
  if not RenameFile(Dll, Aside) then begin
    Log('A program holds ' + Dll + ' and it could not be moved aside.');
    Exit;
  end;
  if not CopyFile(Aside, Dll, True) then begin
    Log('No room for a copy of ' + Dll + ': the one that a program holds is put back.');
    RenameFile(Aside, Dll);
    Exit;
  end;
  Log('A program holds ' + Dll + ': moved to ' + Aside + '.');
  { Not a reason to restart Windows: it goes with the next restart whenever that is, else with the next setup or the
    uninstaller. }
  try
    RestartReplace(Aside, '');
  except
    Log('Windows will not delete it at the next restart: ' + GetExceptionMessage);
  end;
end;

<event('CurStepChanged')>
procedure DeleteLeftoverHostFiles(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
    DeleteLeftovers(ExpandConstant('{app}\bin'));
end;

<event('CurUninstallStepChanged')>
procedure DeleteLeftoversOnUninstall(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then begin   { before the uninstaller removes the emptied folders }
    DeleteLeftovers(ExpandConstant('{app}\bin\x64'));
    DeleteLeftovers(ExpandConstant('{app}\bin\x86'));
    DeleteLeftovers(ExpandConstant('{app}\bin'));
  end;
end;
