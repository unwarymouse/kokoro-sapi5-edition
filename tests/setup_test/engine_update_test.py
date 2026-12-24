#!/usr/bin/env python3
"""Updates over a KokoroSapi.dll that programs have loaded (installer/engine_dll.iss), without an administrator and
without touching an installed Kokoro TTS: engine_update_test.iss, a small setup with the real one's engine files and its
code for them, runs silently into a temporary folder. The DLLs are the built ones with a mark (OLD, NEW) in place of
their DOS stub's text, which a program that has loaded one can read in its own memory. The programs are Windows
PowerShell, 64-bit and 32-bit, one for each DLL.

    python tests/setup_test/engine_update_test.py      (part of `python build.py test`; about 30 seconds)

It gives up administrator rights when it is started with them: Setup would queue replacements and deletions for the
next restart in HKLM. So it cannot show that Windows is told to delete the moved DLL then, nor COM registration:
tools/test_installer.ps1 checks those with the real setup. Nor does Setup leave a new engine for the next restart here:
a variant of the small setup puts the files where Setup would.
"""
import _winapi
import base64
import ctypes
import msvcrt
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ISCC = ROOT / "tools" / "innosetup" / "ISCC.exe"
ARCHES = ("x64", "x86")
DLL = "KokoroSapi.dll"
STUB_TEXT = b"This program cannot be run in DOS mode"
POWERSHELL = {"x64": r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
              "x86": r"C:\Windows\SysWOW64\WindowsPowerShell\v1.0\powershell.exe"}
# Loads the DLL as a program does and answers each line it is sent with the mark of the image it has in memory.
LOADER = """
$k = Add-Type -PassThru -Namespace EngineTest -Name Kernel32 -MemberDefinition '[DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] public static extern IntPtr LoadLibraryW(string path);'
$module = $k::LoadLibraryW('{path}')
while ($null -ne [Console]::In.ReadLine()) {{
    $mark = if ($module -eq [IntPtr]::Zero) {{ 'NOT LOADED' }} else {{ [Runtime.InteropServices.Marshal]::PtrToStringAnsi([IntPtr]($module.ToInt64() + {offset}), {length}).Trim() }}
    [Console]::Out.WriteLine($mark)
}}
"""
failed = 0
programs = []


def check(ok, what):
    global failed
    print(f"  {'ok  ' if ok else 'FAIL'} {what}")
    failed += not ok


def marked_engine(arch: str, mark: str) -> bytes:
    built = ROOT / "build" / arch / "src" / "engine" / DLL
    if not built.is_file():
        sys.exit(f"{built} is missing: run `python build.py build`")
    data = built.read_bytes()
    if data.count(STUB_TEXT) != 1:
        sys.exit(f"{built} has no DOS stub text to mark")
    return data.replace(STUB_TEXT, mark.encode("ascii").ljust(len(STUB_TEXT)))


class Program:
    """A program of one bitness that has loaded `dll` and keeps it until close()."""
    def __init__(self, arch: str, dll: Path):
        script = LOADER.format(path=str(dll).replace("'", "''"), offset=marked_engine(arch, "OLD").index(b"OLD "),
                               length=len(STUB_TEXT))
        self.process = subprocess.Popen(
            [POWERSHELL[arch], "-NoProfile", "-NonInteractive", "-EncodedCommand",
             base64.b64encode(script.encode("utf-16-le")).decode("ascii")],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        programs.append(self)

    def engine(self) -> str:
        self.process.stdin.write("\n")
        self.process.stdin.flush()
        return self.process.stdout.readline().strip()

    def close(self):
        if self in programs:
            programs.remove(self)
            self.process.stdin.close()
            try:
                self.process.wait(20)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()


def start(app: Path) -> dict:
    """A 64-bit and a 32-bit program that load the engine at its registered path now."""
    started = {arch: Program(arch, app / "bin" / arch / DLL) for arch in ARCHES}
    for program in started.values():
        program.engine()   # answered once the DLL is loaded
    return started


def engines(started: dict) -> list:
    return [started[arch].engine() for arch in ARCHES]


def run_setup(exe: Path, *args) -> int:
    # Setup and the uninstaller unpack themselves into TEMP, where the uninstaller leaves its copy until a restart
    environment = {**os.environ, "TEMP": tempfile.gettempdir(), "TMP": tempfile.gettempdir()}
    process = subprocess.Popen([str(exe), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", *args], env=environment)
    try:
        return process.wait(60)
    except subprocess.TimeoutExpired:
        subprocess.call(["taskkill", "/T", "/F", "/PID", str(process.pid)], stdout=subprocess.DEVNULL)
        return -1


def run_uninstaller(app: Path, log: Path, *args):
    """Its exit code, once it has finished: unins000.exe exits earlier, when its copy in TEMP has deleted the files."""
    if not (app / "unins000.exe").exists():
        return "no uninstaller"
    code = run_setup(app / "unins000.exe", f"/LOG={log}", *args)
    for _ in range(100):
        if log.exists() and "Log closed." in log_text(log):
            return code
        time.sleep(0.2)
    return "not finished"


def log_text(log: Path) -> str:
    return log.read_text(encoding="utf-8-sig", errors="replace")


def files(app: Path) -> dict:
    """What lies in bin\\x64 and bin\\x86: each file's mark by its name (the name alone for a file without one)."""
    found = {}
    for arch in ARCHES:
        for f in sorted((app / "bin" / arch).glob("*")):
            data = f.read_bytes()
            mark = next((m for m in ("OLD", "NEW") if m.encode().ljust(len(STUB_TEXT)) in data), "")
            found[f"{arch}\\{f.name}"] = mark
    return found


def both(names: dict) -> dict:
    return {f"{arch}\\{name}": mark for arch in ARCHES for name, mark in names.items()}


def put_old_engine(app: Path):
    for arch in ARCHES:
        folder = app / "bin" / arch
        folder.mkdir(parents=True)
        (folder / DLL).write_bytes(marked_engine(arch, "OLD"))


def read_only(app: Path) -> list:
    """The files in bin\\x64 and bin\\x86 with the read-only attribute: Windows does not delete such a file at a restart."""
    return [f"{arch}\\{f.name}" for arch in ARCHES for f in sorted((app / "bin" / arch).glob("*"))
            if f.stat().st_file_attributes & stat.FILE_ATTRIBUTE_READONLY]


def not_deleted_at_restart(log: Path) -> list:
    """What the uninstaller asked Windows to delete at the next restart, in that order: refused without an administrator."""
    return [line.split("Windows will not delete ")[1].split(" at the next restart")[0]
            for line in log_text(log).splitlines() if "Windows will not delete " in line]


def test(work: Path):
    setup_engines = work / "new"
    for arch in ARCHES:
        (setup_engines / arch).mkdir(parents=True)
        (setup_engines / arch / DLL).write_bytes(marked_engine(arch, "NEW"))
    for variant in ([], ["/DAtRestart"]):
        compiled = subprocess.run([str(ISCC), "/Q", f"/DEngineDir={setup_engines}", f"/DOutputDir={work}", *variant,
                                   str(Path(__file__).with_suffix(".iss"))], capture_output=True, text=True)
        if compiled.returncode:
            sys.exit(f"ISCC failed:\n{compiled.stdout}{compiled.stderr}")
    setup = work / "engine-update-test.exe"
    setup_at_restart = work / "engine-update-test-at-restart.exe"

    print("1. nothing holds the engine; an earlier setup left files behind")
    app = work / "not held"
    put_old_engine(app)
    for arch in ARCHES:   # a moved engine whose programs have exited, and the file of a replacement that never came
        (app / "bin" / arch / f"{DLL}.old").write_bytes(marked_engine(arch, "OLD"))
        (app / "bin" / arch / "is-0A1B2.tmp").write_bytes(marked_engine(arch, "OLD"))
    waiting_host = app / "bin" / "is-3C4D5.tmp"   # the same for one of the host's files, which lie in bin itself
    others = app / "bin" / "is-notes.txt"
    for f in (waiting_host, others):
        f.write_bytes(b"x")
    code = run_setup(setup, f"/DIR={app}")
    check(code == 0, f"setup exit code 0 (got {code})")
    check(files(app) == both({DLL: "NEW"}), f"the new engine is in place and nothing else is left: {files(app)}")
    check(not waiting_host.exists(), "no older host file is left for the next restart to put over the new one")
    check(others.exists(), "a file that is not Setup's stays")

    print("2. a 64-bit and a 32-bit program hold the engine")
    app = work / "held"
    put_old_engine(app)
    first = start(app)
    check(engines(first) == ["OLD", "OLD"], f"both have loaded the old engine: {engines(first)}")
    log = work / "held.log"
    code = run_setup(setup, f"/DIR={app}", f"/LOG={log}")
    check(code == 0, f"setup exit code 0 (got {code})")
    check(files(app) == both({DLL: "NEW", f"{DLL}.old": "OLD"}),
          f"the new engine is at the registered path, the old one beside it: {files(app)}")
    second = start(app)
    check(engines(second) == ["NEW", "NEW"], f"programs started from now on load the new engine: {engines(second)}")
    check(engines(first) == ["OLD", "OLD"], f"the programs that ran keep the old one: {engines(first)}")
    check("Need to restart Windows? No" in log_text(log), "Setup asks for no restart")

    print("3. the next update, while programs hold both engines")
    code = run_setup(setup, f"/DIR={app}")
    check(code == 0, f"setup exit code 0 (got {code})")
    check(files(app) == both({DLL: "NEW", f"{DLL}.old": "OLD", f"{DLL}.1.old": "NEW"}),
          f"each held engine keeps a name of its own: {files(app)}")
    check(engines(first) + engines(second) == ["OLD", "OLD", "NEW", "NEW"],
          f"every program keeps its engine: {engines(first) + engines(second)}")

    print("4. the uninstaller: while programs hold the moved engines, then when nothing does")
    log = work / "uninstall-held.log"
    code = run_uninstaller(app, log)
    check(code == 0, f"uninstaller exit code 0 (got {code})")
    check(files(app) == both({f"{DLL}.old": "OLD", f"{DLL}.1.old": "NEW"}), f"only the held engines stay: {files(app)}")
    folders = [str(folder) for folder in (app / "bin" / "x64", app / "bin" / "x86", app / "bin", app)]
    check(not_deleted_at_restart(log) == folders,
          f"Windows is asked to delete their folders after them, the inner ones first: {not_deleted_at_restart(log)}")
    for program in [*first.values(), *second.values()]:
        program.close()
    app = work / "linked"   # the install folder is a link to another: Windows would delete the link, whatever is behind it
    target = work / "behind the link"
    put_old_engine(target)
    _winapi.CreateJunction(str(target), str(app))
    held = start(app)
    log = work / "uninstall-linked.log"
    # Setup follows a link that was made without administrator rights, as this one, only when it is told to
    code = (run_setup(setup, f"/DIR={app}", "/NOREDIRECTIONGUARD"), run_uninstaller(app, log, "/NOREDIRECTIONGUARD"))
    check(code == (0, 0), f"setup and uninstaller exit codes 0 (got {code})")
    folders = [str(folder) for folder in (app / "bin" / "x64", app / "bin" / "x86", app / "bin")]
    check(not_deleted_at_restart(log) == folders, f"the link itself is left alone: {not_deleted_at_restart(log)}")
    for program in held.values():
        program.close()
    app = work / "uninstalled"
    run_setup(setup, f"/DIR={app}")   # the uninstaller removes the folders that Setup made
    held = start(app)
    code = run_setup(setup, f"/DIR={app}")
    for program in held.values():
        program.close()
    waiting_host = app / "bin" / "is-3C4D5.tmp"
    waiting_host.write_bytes(b"x")
    log = work / "uninstall.log"
    code = (code, run_uninstaller(app, log))
    check(code == (0, 0), f"setup and uninstaller exit codes 0 (got {code})")
    check(not app.exists(), f"nothing is left: {files(app)}")
    check(not_deleted_at_restart(log) == [], f"so nothing is left to Windows: {not_deleted_at_restart(log)}")

    print("5. Setup fails after it moved the x86 engine and before it copied the new one (damaged data)")
    data = bytearray(setup.read_bytes())
    at = data.index(marked_engine("x86", "NEW")[:512])
    data[at + 400] ^= 0xFF
    damaged = work / "damaged-setup.exe"
    damaged.write_bytes(data)
    app = work / "failed"
    put_old_engine(app)
    first = start(app)
    code = run_setup(damaged, f"/DIR={app}")
    check(code == 5, f"setup exit code 5, aborted (got {code})")
    check(files(app).get(f"x86\\{DLL}") == "OLD", f"the old x86 engine is at the registered path: {files(app)}")
    second = start(app)
    check(engines(second)[1] == "OLD", f"a program started now loads it: {engines(second)[1]}")
    check(engines(first) == ["OLD", "OLD"], f"the programs that ran still have theirs: {engines(first)}")

    print("6. the engine is read-only: nothing holds it, then programs do")
    for name, expected in (("read-only", {DLL: "NEW"}), ("read-only, held", {DLL: "NEW", f"{DLL}.old": "OLD"})):
        app = work / name
        put_old_engine(app)
        first = start(app) if "held" in name else {}
        for arch in ARCHES:
            (app / "bin" / arch / DLL).chmod(stat.S_IREAD)
        code = run_setup(setup, f"/DIR={app}")
        check(code == 0, f"{name}: setup exit code 0 (got {code})")
        check(files(app) == both(expected), f"{name}: {files(app)}")
        check(read_only(app) == [], f"{name}: no file is read-only any more: {read_only(app)}")
        second = start(app)
        check(engines(second) == ["NEW", "NEW"], f"{name}: programs started from now on load the new engine: {engines(second)}")
        for program in [*first.values(), *second.values()]:
            program.close()
        for file in read_only(app):   # else the test cannot remove its folder
            (app / "bin" / file).chmod(stat.S_IWRITE)

    print("7. a program loaded the old engine again before Setup could replace it: the new one waits for a restart")
    app = work / "at restart"
    put_old_engine(app)
    for arch in ARCHES:   # the engine that Setup moved aside before
        shutil.copy(app / "bin" / arch / DLL, app / "bin" / arch / f"{DLL}.old")
    first = start(app)
    code = run_setup(setup_at_restart, f"/DIR={app}")
    check(code == 0, f"setup exit code 0 (got {code})")
    check(files(app) == both({DLL: "NEW", f"{DLL}.old": "OLD", f"{DLL}.1.old": "OLD"}),
          f"the new engine is at the registered path after all: {files(app)}")
    second = start(app)
    check(engines(second) == ["NEW", "NEW"], f"programs started from now on load the new engine: {engines(second)}")
    check(engines(first) == ["OLD", "OLD"], f"the programs that ran keep the old one: {engines(first)}")
    app = work / "at restart, new engine held"
    put_old_engine(app)
    first = start(app)
    log = work / "new-engine-held.log"
    code = run_setup(setup_at_restart, f"/DIR={app}", "/HOLDNEW=yes", f"/LOG={log}")
    check(code == 0, f"it cannot be moved: setup exit code 0 (got {code})")
    check(files(app) == both({DLL: "OLD", "is-TEST1.tmp": "NEW"}), f"the old engine is put back, the new one still waits: {files(app)}")
    check(log_text(log).count("is put back") == 2, "Setup had moved it, twice (x64 and x86)")
    second = start(app)
    check(engines(second) == ["OLD", "OLD"], f"programs started from now on have a working engine: {engines(second)}")


def run_without_admin_rights(command: list) -> int:
    """Runs `command` with this process's token less its administrator rights (a Safer "normal user" token, as
    `runas /trustlevel:0x20000` gives) and with its standard handles; returns the exit code."""
    class StartupInfo(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("reserved", wintypes.LPWSTR), ("desktop", wintypes.LPWSTR), ("title", wintypes.LPWSTR),
                    ("position", wintypes.DWORD * 7), ("flags", wintypes.DWORD), ("show", wintypes.WORD), ("size2", wintypes.WORD),
                    ("reserved2", ctypes.c_void_p), ("std", wintypes.HANDLE * 3)]

    class ProcessInformation(ctypes.Structure):
        _fields_ = [("process", wintypes.HANDLE), ("thread", wintypes.HANDLE), ("pid", wintypes.DWORD), ("tid", wintypes.DWORD)]

    advapi32, kernel32 = (ctypes.WinDLL(name, use_last_error=True) for name in ("advapi32", "kernel32"))
    level, token, code = wintypes.HANDLE(), wintypes.HANDLE(), wintypes.DWORD()
    startup, started = StartupInfo(), ProcessInformation()
    startup.cb, startup.flags = ctypes.sizeof(startup), 0x100   # STARTF_USESTDHANDLES
    for i, stream in enumerate((sys.__stdin__, sys.__stdout__, sys.__stderr__)):
        startup.std[i] = msvcrt.get_osfhandle(stream.fileno())
        os.set_handle_inheritable(startup.std[i], True)
    sys.stdout.flush()
    if not (advapi32.SaferCreateLevel(2, 0x20000, 1, ctypes.byref(level), None)   # SCOPEID_USER, LEVELID_NORMALUSER, LEVEL_OPEN
            and advapi32.SaferComputeTokenFromLevel(level, None, ctypes.byref(token), 0, None)
            and advapi32.CreateProcessAsUserW(token, None, ctypes.create_unicode_buffer(subprocess.list2cmdline(command)), None, None,
                                              True, 0, None, None, ctypes.byref(startup), ctypes.byref(started))):
        raise ctypes.WinError(ctypes.get_last_error())
    kernel32.WaitForSingleObject(started.process, 0xFFFFFFFF)
    kernel32.GetExitCodeProcess(started.process, ctypes.byref(code))
    return code.value


def main():
    if ctypes.windll.shell32.IsUserAnAdmin():
        if "--without-admin-rights" in sys.argv:
            sys.exit("could not give up administrator rights")
        return run_without_admin_rights([sys.executable, str(Path(__file__).resolve()), "--without-admin-rights"])
    if not ISCC.exists():
        sys.exit("tools/innosetup/ISCC.exe missing: run `python build.py fetch`")
    work = Path(tempfile.mkdtemp(prefix="kokoro-engine-update-"))
    tempfile.tempdir = str(work)
    try:
        test(work)
    finally:
        for program in list(programs):
            program.close()
        for _ in range(20):   # the uninstaller's copy may still run for a moment
            shutil.rmtree(work, ignore_errors=True)
            if not work.exists():
                break
            time.sleep(0.5)
    if work.exists():
        check(False, f"{work} could not be removed")
    print(f"ENGINE UPDATE TEST {'FAILED: ' + str(failed) + ' check(s)' if failed else 'PASSED'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
