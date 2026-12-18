#!/usr/bin/env python3
"""Build driver for Kokoro TTS, SAPI 5 edition (Windows, MSVC).

    python build.py fetch                  pinned inputs: onnxruntime zip, eSpeak NG source archive, doctest, Inno Setup (portable)
    python build.py build [--debug]        configure + build build/x64 and build/x86 (Ninja + MSVC from Visual Studio)
    python build.py test [--sapi]          unit tests (x64 + x86), the host test and the settings self-test (dark, then light);
                                           --sapi adds the SAPI smoke (after register-dev)
    python build.py stage                  dist/stage in the install layout
    python build.py installer              source-zip, then dist/KokoroTTS-Setup-<version>.exe: two packages, the setup holds no source
    python build.py source-zip             dist/KokoroTTS-Source-<version>.zip: the committed sources (git archive HEAD)
    python build.py register-dev           (elevated) COM-register the staged DLLs + a token pointing at dist/stage
                                           (refuses while the installed product owns the token)
    python build.py unregister-dev         (elevated) undo register-dev (only a token that points at dist/stage)
    python build.py all                    build, test, stage, source-zip, installer

Phase 1 (scaffold): the host synthesizes silence (src/host/stub_backend.cpp). The Kokoro model, its voices and the
eSpeak NG build come in the next phases.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
VERSION = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
DOWNLOADS = ROOT / "downloads"
VENDOR = ROOT / "vendor"
BUILD = ROOT / "build"
DIST = ROOT / "dist"
STAGE = DIST / "stage"
TOOLS = ROOT / "tools"
ARCHES = ("x64", "x86")

ORT_VER = "1.22.0"
ORT_ZIP = DOWNLOADS / "onnxruntime" / f"onnxruntime-win-x64-{ORT_VER}.zip"
ORT_URL = f"https://github.com/microsoft/onnxruntime/releases/download/v{ORT_VER}/onnxruntime-win-x64-{ORT_VER}.zip"
ORT_SHA = "174c616efc0271194488642a72f1a514e01487da4dfe84c49296d66e40ebe0da"
ORT_DIR = BUILD / f"onnxruntime-win-x64-{ORT_VER}"   # the zip's root folder, unpacked
ORT_DLLS = ("onnxruntime.dll", "onnxruntime_providers_shared.dll")
INNO_EXE = DOWNLOADS / "innosetup" / "innosetup-6.7.3.exe"
INNO_URL = "https://github.com/jrsoftware/issrc/releases/download/is-6_7_3/innosetup-6.7.3.exe"
INNO_SHA = "9c73c3bae7ed48d44112a0f48e66742c00090bdb5bef71d9d3c056c66e97b732"
ISCC = TOOLS / "innosetup" / "ISCC.exe"
DOCTEST_URL = "https://raw.githubusercontent.com/doctest/doctest/v2.4.11/doctest/doctest.h"
DOCTEST_SHA = "44faa038e9c3f9728efbda143748d01124ea0a27f4bf78f35a15d8fab2e039fb"   # the LF file, as committed
# eSpeak NG at the commit Piper's libpiper pinned (the one patches/espeak-ng and the English dictionary checks below were
# made against): GitHub's source archive of that commit, fetched only; it is built in phase 2.
ESPEAK_COMMIT = "212928b394a96e8fd2096616bfd54e17845c48f6"
ESPEAK_ZIP = DOWNLOADS / "espeak-ng" / f"espeak-ng-{ESPEAK_COMMIT}.zip"
ESPEAK_URL = f"https://github.com/espeak-ng/espeak-ng/archive/{ESPEAK_COMMIT}.zip"
ESPEAK_SHA = "abe04978a2ed21623153d713a5151342673ced9f67773b72a129b39396ea9b74"   # 19,523,850 bytes, fetched 2026-12-18
# Upstream's en_dict at that commit (checked 2026-11-13 for the Piper edition): phase 2's dictionary compile must
# reproduce it from the unpatched sources before it applies patches/espeak-ng (spec 3.4c).
UPSTREAM_EN_DICT_SIZE = 168_204
UPSTREAM_EN_DICT_SHA256 = "1053f74a34af38abb6fbd64b7838dacbc655a687c48ce1bb663d364a127b05de"
ESPEAK_PATCHES = ROOT / "patches" / "espeak-ng"

ENGINE_CLSID = "{CBC5DA50-4E49-489D-B376-E9887EDE667A}"
TOKEN_SUBKEY = r"SOFTWARE\Microsoft\Speech\Voices\Tokens\KokoroTTS"
DEFAULT_VOICE = "af_heart"
# The languages of the voice catalogue (data/voices.json) as SAPI's hex LCIDs: en-US first (the default voice),
# en-GB, es-ES, fr-FR, it-IT, pt-BR, hi-IN.
TOKEN_LANGUAGES = "409;809;C0A;40C;410;416;439"
CATALOGUE = ROOT / "data" / "voices.json"
SOURCE_ZIP = DIST / f"KokoroTTS-Source-{VERSION}.zip"


def run(cmd, env=None, cwd=None):
    cmd = [str(c) for c in cmd]
    print("+", " ".join(cmd), flush=True)
    if env is not None:   # Windows finds the program on our own PATH, never on env's: resolve it against env's PATH
        path = next((v for k, v in env.items() if k.upper() == "PATH"), None)
        cmd[0] = shutil.which(cmd[0], path=path) or cmd[0]
    subprocess.check_call(cmd, env=env, cwd=str(cwd) if cwd else None)


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def download(url: str, dest: Path, sha: str | None = None):
    if dest.exists() and (sha is None or sha256(dest) == sha):
        return
    dest.parent.mkdir(parents=True, exist_ok=True)
    DOWNLOADS.mkdir(parents=True, exist_ok=True)
    # The partial file waits in downloads/ (git-ignored), never beside dest: vendor/ is committed.
    tmp = DOWNLOADS / (dest.name + ".part")
    print(f"downloading {url}", flush=True)
    req = urllib.request.Request(url, headers={"User-Agent": "kokoro-sapi-build"})
    with urllib.request.urlopen(req, timeout=60) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f)
    got = sha256(tmp)
    if sha and got != sha:
        tmp.unlink()
        sys.exit(f"sha256 mismatch for {url}: {got}")
    tmp.replace(dest)
    print(f"  sha256 {got}")


def vswhere() -> Path:
    return Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"


def vs_path() -> Path:
    if not vswhere().exists():
        sys.exit("vswhere.exe not found: install Visual Studio with 'Desktop development with C++'")
    # An installation with ATL first: the SDK's sphelper.h, which tests/sapi_smoke uses, includes atlbase.h (Build
    # Tools installs often lack it). Without one, any installation with the C++ tools.
    out = ""
    for extra in (["Microsoft.VisualStudio.Component.VC.ATL"], []):
        out = subprocess.check_output([str(vswhere()), "-latest", "-products", "*", "-requires",
                                       "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", *extra,
                                       "-property", "installationPath"], text=True).strip()
        if out:
            break
    if not out:
        sys.exit("no Visual Studio with the C++ x86/x64 tools found")
    return Path(out)


def vc_env(arch: str) -> dict:
    """Environment after `vcvarsall.bat <arch>`, with Visual Studio's CMake and Ninja first on PATH."""
    vs = vs_path()
    vcvars = vs / "VC" / "Auxiliary" / "Build" / "vcvarsall.bat"
    call_env = dict(os.environ)
    call_env["PATH"] = str(vswhere().parent) + ";" + call_env.get("PATH", "")   # vcvarsall runs vswhere by name
    out = subprocess.check_output(f'"{vcvars}" {arch} >nul && set', shell=True, text=True, env=call_env)
    env = {}
    for line in out.splitlines():
        key, sep, value = line.partition("=")
        if sep:
            env[key] = value
    path_key = next((k for k in env if k.upper() == "PATH"), "Path")
    cmake_dir = vs / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "CMake" / "bin"
    ninja_dir = vs / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "Ninja"
    env[path_key] = f"{cmake_dir};{ninja_dir};" + env.get(path_key, "")
    return env


def cmd_fetch(args):
    download(ORT_URL, ORT_ZIP, ORT_SHA)
    download(ESPEAK_URL, ESPEAK_ZIP, ESPEAK_SHA)
    download(INNO_URL, INNO_EXE, INNO_SHA)
    if not (VENDOR / "doctest.h").exists():   # committed; a CRLF checkout of it would not match the LF hash
        download(DOCTEST_URL, VENDOR / "doctest.h", DOCTEST_SHA)
    if not (VENDOR / "json.hpp").exists():
        sys.exit("vendor/json.hpp is missing: it is committed (nlohmann/json 3.11.3, see vendor/README.md)")
    if not ISCC.exists():
        run([INNO_EXE, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/PORTABLE=1", f"/DIR={TOOLS / 'innosetup'}"])
    if not ISCC.exists():
        sys.exit("Inno Setup portable unpack failed: tools/innosetup/ISCC.exe missing")


def require_onnxruntime() -> Path:
    """build/onnxruntime-win-x64-<ver>, unpacked from the pinned zip when missing."""
    if not (ORT_DIR / "lib" / "onnxruntime.dll").exists():
        if not ORT_ZIP.exists() or sha256(ORT_ZIP) != ORT_SHA:
            sys.exit(f"{ORT_ZIP.relative_to(ROOT).as_posix()} missing or damaged: run `python build.py fetch`")
        BUILD.mkdir(exist_ok=True)
        with zipfile.ZipFile(ORT_ZIP) as z:
            z.extractall(BUILD)
    return ORT_DIR


def cmd_build(args):
    for need in ("doctest.h", "json.hpp"):
        if not (VENDOR / need).exists():
            sys.exit(f"vendor/{need} missing: run `python build.py fetch`")
    cfg = "Debug" if args.debug else "Release"
    for arch in ARCHES:
        env = vc_env(arch)
        b = BUILD / arch
        run(["cmake", "-S", ROOT, "-B", b, "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={cfg}"], env)
        run(["cmake", "--build", b], env)


def require_built(exe: Path) -> Path:
    """exe, or an exit naming it: a program the build makes is never skipped quietly."""
    if not exe.exists():
        sys.exit(f"{exe} is missing: run `python build.py build`")
    return exe


def cmd_test(args):
    # The Roman numeral word lists compiled into the engine must be what data/roman/lists.json says (spec 3.4c).
    run([sys.executable, ROOT / "tools" / "gen_roman_lists.py", "--check"], cwd=ROOT)
    for arch in ARCHES:
        run([BUILD / arch / "tests" / "unit_tests.exe"], cwd=ROOT)
    # Every one of them is built with x64 (tests/CMakeLists.txt): a missing one fails the run instead of being skipped.
    # Phase 1's host reads the catalogue only (data/ holds voices.json); its espeak-ng-data is not used yet.
    host_test = require_built(BUILD / "x64" / "tests" / "host_test.exe")
    run([host_test, "--host", BUILD / "x64" / "src" / "host" / "KokoroSapiHost.exe",
         "--model-dir", ROOT / "data", "--espeak-data", ROOT / "data"], cwd=ROOT)
    settings_exe = require_built(BUILD / "x64" / "src" / "settings" / "KokoroVoiceSettings.exe")
    # The self-test's voice tab checks start the staged host (on a pipe of their own): stage it when it is missing
    # or older than the build, or the stage lacks the voice catalogue.
    built_host = BUILD / "x64" / "src" / "host" / "KokoroSapiHost.exe"
    staged_host = STAGE / "bin" / "KokoroSapiHost.exe"
    stage_incomplete = not (STAGE / "model" / "voices.json").exists()
    if stage_incomplete or not staged_host.exists() or staged_host.stat().st_mtime < built_host.stat().st_mtime:
        print("staging for the settings self-test")
        cmd_stage(args)
    # Twice: driven through the dark painting (the self-test's default), and light, the default Windows look.
    for theme in ([], ["--theme", "light"]):
        rc = subprocess.call([str(settings_exe), "--selftest", "--install-dir", str(STAGE),
                              "--settings-key", r"Software\Kokoro TTS Test\SAPI", *theme], timeout=240)
        run_name = "light" if theme else "dark"
        if rc != 0:
            sys.exit(f"KokoroVoiceSettings --selftest ({run_name}) failed with {rc}")
        print(f"settings self-test passed ({run_name})")
    if args.sapi:
        for arch in ARCHES:
            run([BUILD / arch / "tests" / "sapi_smoke.exe"], cwd=ROOT)
    print("ALL TESTS PASSED")


def vc_runtime_dlls() -> list[Path]:
    crt_dirs = sorted((vs_path() / "VC" / "Redist" / "MSVC").glob("*/x64/Microsoft.VC*.CRT"))
    if not crt_dirs:
        sys.exit("no VC redistributable CRT folder under Visual Studio's VC/Redist/MSVC")
    crt = crt_dirs[-1]
    return [crt / n for n in ("msvcp140.dll", "msvcp140_1.dll", "vcruntime140.dll", "vcruntime140_1.dll")]


def _retire_locked(path: Path):
    """Moves a file Windows will not delete or overwrite out of the way: a DLL that a SAPI program (NVDA, say) has
    loaded, or the running host. Windows still lets it be renamed, to <name>.old, or <name>.<n>.old while an older
    retired copy is loaded too. The next stage deletes it once nothing holds it."""
    for n in range(10):
        old = path.with_name(f"{path.name}.{n}.old" if n else f"{path.name}.old")
        try:
            old.unlink(missing_ok=True)
            path.rename(old)
            return
        except PermissionError:
            continue   # that name belongs to an older copy that is still loaded
    raise PermissionError(f"{path} is in use and cannot be moved out of the way")


def _retire_on_error(func, path, exc_info):
    """shutil.rmtree's onerror for dist/stage: a file that cannot be deleted is retired (see _retire_locked) and the
    folders holding a retired file stay; any other error is raised as before."""
    p = Path(path)
    if func is os.unlink and isinstance(exc_info[1], PermissionError):
        if p.suffix != ".old":   # a copy retired earlier that is still loaded just stays where it is
            _retire_locked(p)
    elif not (func is os.rmdir and any(p.rglob("*.old"))):
        raise exc_info[1]


def cmd_stage(args):
    bias = sorted((ROOT / "data" / "bias").glob("*.json"))   # the normalization bias dictionaries (data/bias/README.md)
    if not bias:
        sys.exit("data/bias holds no *.json dictionary")
    ort = require_onnxruntime()
    if STAGE.exists():   # deletes everything it can, .old files left by an earlier stage included
        if sys.version_info >= (3, 12):
            shutil.rmtree(STAGE, onexc=lambda func, path, exc: _retire_on_error(func, path, (type(exc), exc, None)))
        else:
            shutil.rmtree(STAGE, onerror=_retire_on_error)
    for sub in ("bin/x64", "bin/x86", "model", "bias"):
        (STAGE / sub).mkdir(parents=True, exist_ok=True)
    # A KokoroSapi.dll that a SAPI program still has loaded was renamed to .old just above, so these copies cannot hit it.
    shutil.copy2(require_built(BUILD / "x64" / "src" / "engine" / "KokoroSapi.dll"), STAGE / "bin" / "x64" / "KokoroSapi.dll")
    shutil.copy2(require_built(BUILD / "x86" / "src" / "engine" / "KokoroSapi.dll"), STAGE / "bin" / "x86" / "KokoroSapi.dll")
    for exe in ("src/host/KokoroSapiHost.exe", "src/settings/KokoroVoiceSettings.exe"):
        src = require_built(BUILD / "x64" / exe)
        shutil.copy2(src, STAGE / "bin" / src.name)
    for name in ORT_DLLS:   # for phase 2's model backend; phase 1's stub host does not load them
        shutil.copy2(ort / "lib" / name, STAGE / "bin" / name)
    for dll in vc_runtime_dlls():
        shutil.copy2(dll, STAGE / "bin" / dll.name)
    if (ROOT / "LICENSES").exists():
        shutil.copytree(ROOT / "LICENSES", STAGE / "LICENSES", dirs_exist_ok=True)
    shutil.copy2(CATALOGUE, STAGE / "model" / CATALOGUE.name)
    for f in bias:   # the dictionaries only, not the README
        shutil.copy2(f, STAGE / "bias" / f.name)
    print(f"staged into {STAGE}")


def _compile_installer():
    if not ISCC.exists():
        sys.exit("tools/innosetup/ISCC.exe missing: run `python build.py fetch`")
    DIST.mkdir(exist_ok=True)
    # The setup holds the stage only; the source zip goes beside it as a package of its own.
    run([ISCC, f"/DMyAppVersion={VERSION}", f"/DStageDir={STAGE}", f"/DOutputDir={DIST}",
         ROOT / "installer" / "KokoroTTS.iss"])
    setup = DIST / f"KokoroTTS-Setup-{VERSION}.exe"
    print(f"installer: {setup} ({setup.stat().st_size:,} bytes)")


def cmd_source_zip(args):
    """dist/KokoroTTS-Source-<version>.zip, the source that goes beside every binary release as a package of its own
    (LICENSES/README.txt says so; the setup does not hold it): the files git tracks, as committed at HEAD."""
    if not (ROOT / ".git").exists():
        print("  note: no .git here (not a git checkout): the source zip is skipped")
        return
    refuse_released_package()   # `source-zip` on its own would write over a released version's zip as well
    # The zip is named for the working tree's VERSION and holds HEAD's files: with VERSION raised and not committed it
    # would be this version's source by name and the last one's by content.
    head = subprocess.run(["git", "show", "HEAD:VERSION"], cwd=str(ROOT), capture_output=True, text=True)
    if head.returncode == 0 and head.stdout.strip() != VERSION:
        sys.exit(f"VERSION is {VERSION} but the last commit's is {head.stdout.strip()}: the source zip is made from the "
                 "last commit, so commit first")
    DIST.mkdir(exist_ok=True)
    run(["git", "archive", "--format=zip", "-o", SOURCE_ZIP, "HEAD"], cwd=ROOT)
    print(f"source zip: {SOURCE_ZIP} ({SOURCE_ZIP.stat().st_size:,} bytes)")
    warn_uncommitted()


def warn_uncommitted():
    """Says so when the working tree differs from HEAD (changed or untracked files): the binaries are built from the
    working tree and the source zip from HEAD, so such a package must not be released."""
    status = subprocess.run(["git", "status", "--porcelain"], cwd=str(ROOT), capture_output=True, text=True)
    if status.returncode == 0 and status.stdout.strip():
        print(f"  WARNING: {len(status.stdout.splitlines())} uncommitted or untracked file(s) are not in the source zip: "
              "it is not the source of these binaries. Commit and build again before releasing.")


def refuse_released_package():
    """Exits when dist/ already holds the setup of a version that is tagged as released: building it again would write
    another file over the released package (HANDOFF, Releasing, step 7). Raise VERSION first."""
    setup = DIST / f"KokoroTTS-Setup-{VERSION}.exe"
    if not setup.exists() and not SOURCE_ZIP.exists():
        return
    tagged = subprocess.call(["git", "rev-parse", "-q", "--verify", f"refs/tags/v{VERSION}"], cwd=str(ROOT),
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) == 0
    if tagged:
        sys.exit(f"dist holds the released {VERSION} (tag v{VERSION}; {setup.name} or {SOURCE_ZIP.name}): raise VERSION "
                 "before building another installer or source zip (or move those files out of dist first)")


def cmd_installer(args):
    refuse_released_package()   # before the source zip or anything else is written into dist
    if not (STAGE / "model" / "voices.json").exists() or not (STAGE / "bin" / "KokoroSapiHost.exe").exists():
        sys.exit("dist/stage is incomplete: run `python build.py stage` before `installer`")
    cmd_source_zip(args)   # the other package of the release, beside the setup
    _compile_installer()
    if (ROOT / ".git").exists():
        warn_uncommitted()   # again, as the last line: the one above has scrolled away


def _write_token(view_flag: int, install_dir: str):
    import winreg
    key = winreg.CreateKeyEx(winreg.HKEY_LOCAL_MACHINE, TOKEN_SUBKEY, 0, winreg.KEY_WRITE | view_flag)
    for name, value in ((None, "Kokoro TTS"), ("409", "Kokoro TTS"), ("CLSID", ENGINE_CLSID), ("InstallDir", install_dir),
                        ("DefaultVoice", DEFAULT_VOICE)):
        winreg.SetValueEx(key, name, 0, winreg.REG_SZ, value)
    attrs = winreg.CreateKeyEx(key, "Attributes", 0, winreg.KEY_WRITE | view_flag)
    for name, value in (("Name", "Kokoro TTS"), ("Vendor", "Kokoro (hexgrad)"), ("Language", TOKEN_LANGUAGES),
                        ("Gender", "Female"), ("Age", "Adult"), ("Version", VERSION)):
        winreg.SetValueEx(attrs, name, 0, winreg.REG_SZ, value)
    ui = winreg.CreateKeyEx(key, r"UI\EngineProperties", 0, winreg.KEY_WRITE | view_flag)
    winreg.SetValueEx(ui, "CLSID", 0, winreg.REG_SZ, ENGINE_CLSID)


def _delete_tree(root, subkey: str, view_flag: int):
    import winreg
    try:
        key = winreg.OpenKeyEx(root, subkey, 0, winreg.KEY_ALL_ACCESS | view_flag)
    except FileNotFoundError:
        return
    with key:
        while True:
            try:
                child = winreg.EnumKey(key, 0)
            except OSError:
                break
            _delete_tree(key, child, view_flag)
    winreg.DeleteKeyEx(root, subkey, view_flag, 0)


def _token_install_dir(view_flag: int) -> str | None:
    """InstallDir of the KokoroTTS voice token in one registry view: None when there is no token, "" when the token
    has no InstallDir value."""
    import winreg
    try:
        key = winreg.OpenKeyEx(winreg.HKEY_LOCAL_MACHINE, TOKEN_SUBKEY, 0, winreg.KEY_READ | view_flag)
    except FileNotFoundError:
        return None
    with key:
        try:
            value, _ = winreg.QueryValueEx(key, "InstallDir")
        except FileNotFoundError:
            return ""
    return str(value)


def _same_path(a: str, b: Path) -> bool:
    return os.path.normcase(os.path.normpath(a)) == os.path.normcase(os.path.normpath(str(b)))


def _foreign_token_dirs() -> list[str]:
    """InstallDir of each KokoroTTS token (64- and 32-bit registry views) that does not point at dist/stage."""
    import winreg
    dirs = []
    for view in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
        d = _token_install_dir(view)
        if d is not None and not (d and _same_path(d, STAGE)) and d not in dirs:
            dirs.append(d)
    return dirs


def cmd_register_dev(args):
    import winreg
    # The installed product owns the token (and the COM class) while its uninstaller sits in the folder the token
    # names: overwriting both would point the user's installed voice at the stage.
    installed = [d for d in _foreign_token_dirs() if d and (Path(d) / "unins000.exe").exists()]
    if installed:
        sys.exit(f"Kokoro TTS is installed in {installed[0]}: uninstall Kokoro TTS first (Settings > Apps), "
                 "then run register-dev again")
    for dll in ("bin/x64/KokoroSapi.dll", "bin/x86/KokoroSapi.dll"):
        if not (STAGE / dll).exists():
            sys.exit(f"{STAGE / dll} missing: run `python build.py stage` first")
    run([r"C:\Windows\System32\regsvr32.exe", "/s", STAGE / "bin" / "x64" / "KokoroSapi.dll"])
    run([r"C:\Windows\SysWOW64\regsvr32.exe", "/s", STAGE / "bin" / "x86" / "KokoroSapi.dll"])
    for view in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
        _write_token(view, str(STAGE))
    print("dev registration done: token KokoroTTS -> dist/stage (model in dist/stage/model)")


def cmd_unregister_dev(args):
    import winreg
    foreign = _foreign_token_dirs()
    if foreign:   # the installed product's token, or someone else's: deleting it (or the COM class) breaks that voice
        sys.exit(f"the KokoroTTS voice token points at {foreign[0] or '(no InstallDir)'}, not at {STAGE}: "
                 "it is not a dev registration, nothing was removed (to remove an installed Kokoro TTS, uninstall it)")
    for view in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
        _delete_tree(winreg.HKEY_LOCAL_MACHINE, TOKEN_SUBKEY, view)
    for exe, dll in ((r"C:\Windows\System32\regsvr32.exe", "x64"), (r"C:\Windows\SysWOW64\regsvr32.exe", "x86")):
        path = STAGE / "bin" / dll / "KokoroSapi.dll"
        if path.exists():
            rc = subprocess.call([exe, "/u", "/s", str(path)])
            if rc != 0:
                sys.exit(f"{exe} /u {path} failed with {rc} (an elevated prompt is needed): the COM class may still be registered")
    print("dev registration removed")


def cmd_all(args):
    refuse_released_package()   # before an hour of building ends in the refusal
    cmd_build(args)
    cmd_test(args)
    cmd_stage(args)
    cmd_installer(args)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("fetch").set_defaults(fn=cmd_fetch)
    b = sub.add_parser("build")
    b.add_argument("--debug", action="store_true")
    b.set_defaults(fn=cmd_build)
    t = sub.add_parser("test")
    t.add_argument("--sapi", action="store_true", help="also run the SAPI smoke tests (needs register-dev)")
    t.set_defaults(fn=cmd_test)
    sub.add_parser("stage").set_defaults(fn=cmd_stage)
    sub.add_parser("installer").set_defaults(fn=cmd_installer)
    sub.add_parser("source-zip").set_defaults(fn=cmd_source_zip)
    sub.add_parser("register-dev").set_defaults(fn=cmd_register_dev)
    sub.add_parser("unregister-dev").set_defaults(fn=cmd_unregister_dev)
    a = sub.add_parser("all")
    a.add_argument("--debug", action="store_true")
    a.add_argument("--sapi", action="store_true")
    a.set_defaults(fn=cmd_all)
    args = p.parse_args()
    for name, default in (("debug", False), ("sapi", False)):
        if not hasattr(args, name):
            setattr(args, name, default)
    args.fn(args)


if __name__ == "__main__":
    main()
