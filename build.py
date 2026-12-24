#!/usr/bin/env python3
"""Build driver for Kokoro TTS, SAPI 5 edition (Windows, MSVC).

    python build.py fetch                  pinned inputs: onnxruntime zip, eSpeak NG source archive, doctest, Inno Setup (portable),
                                           the Kokoro model, its voices, config.json and misaki's lexicons (data/kokoro_downloads.json)
    python build.py espeak [--force]       third_party/espeak-ng: eSpeak NG built from the pinned source (static, /MT, x64) and
                                           its espeak-ng-data, the English dictionary compiled with patches/espeak-ng
    python build.py build [--debug]        configure + build build/x64 and build/x86 (Ninja + MSVC from Visual Studio); lays out
                                           build/model (the model, voices and lexicons, hard-linked) for the tests
    python build.py test [--sapi]          unit tests (x64 + x86), the host test, the settings self-test (dark, then light) and an
                                           update over an engine in use; --sapi adds the SAPI smoke (after register-dev)
    python build.py stage                  dist/stage in the install layout
    python build.py installer              source-zip, then dist/KokoroTTS-Setup-<version>.exe: two packages, the setup holds no source
    python build.py source-zip             dist/KokoroTTS-Source-<version>.zip: the committed sources (git archive HEAD)
    python build.py register-dev           (elevated) COM-register the staged DLLs + a token pointing at dist/stage
                                           (refuses while the installed product owns the token)
    python build.py unregister-dev         (elevated) undo register-dev (only a token that points at dist/stage)
    python build.py samples                build/samples: a WAV per language (and three English voices) through the host,
                                           with the time each took
    python build.py all                    espeak (when needed), build, test, stage, source-zip, installer

Phase 2: the host synthesizes with Kokoro (ONNX Runtime + eSpeak NG); `--backend stub` keeps phase 1's silence for the
fast deterministic tests. English goes through misaki's lexicons (src/g2p_en) with eSpeak NG for unknown words.
"""
from __future__ import annotations

import argparse
import hashlib
import json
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

ORT_VER = "1.32.0"   # 1.22.0 until phase 2: 1.32 rests about 220 MB lower with the Kokoro model, as fast
ORT_ZIP = DOWNLOADS / "onnxruntime" / f"onnxruntime-win-x64-{ORT_VER}.zip"
ORT_URL = f"https://github.com/microsoft/onnxruntime/releases/download/v{ORT_VER}/onnxruntime-win-x64-{ORT_VER}.zip"
ORT_SHA = "aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127"
ORT_DIR = BUILD / f"onnxruntime-win-x64-{ORT_VER}"   # the zip's root folder, unpacked
# What the host needs of ONNX Runtime on the CPU: onnxruntime.dll alone. onnxruntime_providers_shared.dll is only
# loaded for the separately shipped execution providers (CUDA, TensorRT, OpenVINO, DNNL) and is not staged.
ORT_DLLS = ("onnxruntime.dll",)
INNO_EXE = DOWNLOADS / "innosetup" / "innosetup-6.7.3.exe"
INNO_URL = "https://github.com/jrsoftware/issrc/releases/download/is-6_7_3/innosetup-6.7.3.exe"
INNO_SHA = "9c73c3bae7ed48d44112a0f48e66742c00090bdb5bef71d9d3c056c66e97b732"
ISCC = TOOLS / "innosetup" / "ISCC.exe"
DOCTEST_URL = "https://raw.githubusercontent.com/doctest/doctest/v2.4.11/doctest/doctest.h"
DOCTEST_SHA = "44faa038e9c3f9728efbda143748d01124ea0a27f4bf78f35a15d8fab2e039fb"   # the LF file, as committed
# eSpeak NG at the commit Piper's libpiper pinned (the one patches/espeak-ng and the English dictionary checks below were
# made against): GitHub's source archive of that commit. `build.py espeak` unpacks it into ESPEAK_SRC, applies the
# source patches of patches/espeak-ng (0002: the IPA output of 1.52.0 back; 0003: an emoji crash; 0004: a leak), builds it in ESPEAK_BUILD and puts what
# the host needs into ESPEAK_DIR.
ESPEAK_COMMIT = "212928b394a96e8fd2096616bfd54e17845c48f6"
ESPEAK_ZIP = DOWNLOADS / "espeak-ng" / f"espeak-ng-{ESPEAK_COMMIT}.zip"
ESPEAK_URL = f"https://github.com/espeak-ng/espeak-ng/archive/{ESPEAK_COMMIT}.zip"
ESPEAK_SHA = "abe04978a2ed21623153d713a5151342673ced9f67773b72a129b39396ea9b74"   # 19,523,850 bytes, fetched 2026-12-18
ESPEAK_ZIP_ROOT = f"espeak-ng-{ESPEAK_COMMIT}"   # the archive's one top-level folder
# Upstream's en_dict at that commit (checked 2026-11-13 for the Piper edition): the dictionary compile must reproduce
# it from the unpatched sources before it applies patches/espeak-ng (spec 3.4c).
UPSTREAM_EN_DICT_SIZE = 168_204
UPSTREAM_EN_DICT_SHA256 = "1053f74a34af38abb6fbd64b7838dacbc655a687c48ce1bb663d364a127b05de"
ESPEAK_PATCHES = ROOT / "patches" / "espeak-ng"
THIRD = ROOT / "third_party"
ESPEAK_SRC = THIRD / "espeak-ng-src"     # the unpacked archive with the source patches (the dictionary patch works on copies)
ESPEAK_BUILD = BUILD / "espeak-ng"       # its CMake build tree
ESPEAK_DIR = THIRD / "espeak-ng"         # include/, lib/ (espeak-ng.lib, ucd.lib), bin/espeak-ng.exe, espeak-ng-data/
ESPEAK_FILES = ("include/espeak-ng/speak_lib.h", "lib/espeak-ng.lib", "lib/ucd.lib", "bin/espeak-ng.exe",
                "espeak-ng-data/phontab", "espeak-ng-data/phonindex", "espeak-ng-data/phondata",
                "espeak-ng-data/intonations", "espeak-ng-data/en_dict")
DICT_MANIFEST = "espeak-ng-patches.json"   # beside espeak-ng-data (not in it: the stage copies that folder whole)
# eSpeak NG's build options: the library only phonemizes here (espeak_TextToPhonemes), so no audio output, no async
# thread, no MBROLA, Klatt or speech-player synthesis and no libsonic. SONIC_LIB/SONIC_INC are given (and unused) only
# so that its CMake does not clone libsonic from GitHub when it finds none. The static CRT, like the rest (/MT).
ESPEAK_CMAKE_OPTIONS = (
    "-DBUILD_SHARED_LIBS=OFF", "-DUSE_ASYNC=OFF", "-DUSE_MBROLA=OFF", "-DUSE_LIBSONIC=OFF", "-DUSE_LIBPCAUDIO=OFF",
    "-DUSE_KLATT=OFF", "-DUSE_SPEECHPLAYER=OFF", "-DENABLE_TESTS=OFF", "-DESPEAK_BUILD_MANPAGES=OFF",
    "-DSONIC_LIB=unused", "-DSONIC_INC=unused",
    "-DEXTRA_cmn=OFF", "-DEXTRA_ru=OFF", "-DEXTRA_yue=OFF",   # the large extra word lists of languages Kokoro lacks here
    "-DCMAKE_POLICY_DEFAULT_CMP0091=NEW", "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
    # MSVC 19.5x refuses the compat headers' `#if __has_include_next(...)`: see that header
    f"-DCMAKE_C_FLAGS_INIT=/FI{(ESPEAK_PATCHES / 'msvc-has-include-next.h').as_posix()}",
)
# The Kokoro downloads (model, voices, config.json, lexicons, licences), pinned in data/kokoro_downloads.json.
KOKORO_PINS = ROOT / "data" / "kokoro_downloads.json"
KOKORO_DL = DOWNLOADS / "kokoro"
MODEL_FILE = "kokoro-v1.0.onnx"           # voice_catalogue.h kModelFileName
# misaki's English lexicons (downloads/kokoro/misaki), laid out as <model>/lexicon/<name> (src/host/g2p.h)
LEXICON_FILES = ("us_gold.json", "us_silver.json", "gb_gold.json", "gb_silver.json")
TEST_MODEL = BUILD / "model"              # the model folder the tests use: hard links into downloads/kokoro
SAMPLES = BUILD / "samples"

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
    # cmd /u: `set` in UTF-16. In the console's code page a letter like the u umlaut in a user's name is no text to Python.
    out = subprocess.check_output(f'"{vcvars}" {arch} >nul && cmd /u /d /c set', shell=True, env=call_env).decode("utf-16-le")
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
        sys.exit("vendor/json.hpp is missing: it is committed (nlohmann/json 3.11.2, see vendor/README.md)")
    if not ISCC.exists():
        run([INNO_EXE, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/PORTABLE=1", f"/DIR={TOOLS / 'innosetup'}"])
    if not ISCC.exists():
        sys.exit("Inno Setup portable unpack failed: tools/innosetup/ISCC.exe missing")
    fetch_kokoro()


def kokoro_pins() -> list[dict]:
    return json.loads(KOKORO_PINS.read_text(encoding="utf-8"))["files"]


def fetch_kokoro():
    """Every file of data/kokoro_downloads.json into downloads/kokoro/<path>, each one that is missing or whose
    SHA-256 differs (download() checks the hash of a file already there, so a damaged copy is fetched again)."""
    for pin in kokoro_pins():
        dest = KOKORO_DL / pin["path"]
        if dest.exists() and dest.stat().st_size == pin["bytes"] and sha256(dest) == pin["sha256"]:
            continue
        download(pin["url"], dest, pin["sha256"])


def require_kokoro():
    """Exits with what to do unless the model, the catalogue's voices and config.json are in downloads/kokoro (by
    size: the hashes are checked by fetch, and hashing 325 MB on every build would cost seconds)."""
    pins = {p["path"]: p for p in kokoro_pins()}
    needed = [MODEL_FILE, "config.json"] + [f"voices/{v['id']}.bin" for v in catalogue_voices()] + \
             [f"misaki/{f}" for f in LEXICON_FILES]
    for path in needed:
        f = KOKORO_DL / path
        if path not in pins:
            sys.exit(f"data/kokoro_downloads.json pins no {path}")
        if not f.is_file() or f.stat().st_size != pins[path]["bytes"]:
            sys.exit(f"downloads/kokoro/{path} missing or damaged: run `python build.py fetch`")


def catalogue_voices() -> list[dict]:
    return json.loads(CATALOGUE.read_text(encoding="utf-8"))["voices"]


def link_or_copy(src: Path, dest: Path):
    """dest as a hard link to src (same volume), else a copy; one that is already src's file (same size and time, or
    the same file) is left alone, so the 325 MB model is not copied again on every build."""
    if dest.exists():
        a, b = src.stat(), dest.stat()
        if (a.st_ino and a.st_ino == b.st_ino and a.st_dev == b.st_dev) or \
           (a.st_size == b.st_size and int(a.st_mtime) == int(b.st_mtime)):
            return
        dest.unlink()
    dest.parent.mkdir(parents=True, exist_ok=True)
    try:
        os.link(src, dest)
    except OSError:
        shutil.copy2(src, dest)


def lay_out_model(dest: Path):
    """dest/<model>, dest/voices/<id>.bin for every voice of the catalogue, dest/lexicon/<misaki lexicon>.json and
    dest/voices.json: what the host's --model-dir names. The model, the voices and the lexicons are hard links into
    downloads/kokoro where the volume allows."""
    require_kokoro()
    link_or_copy(KOKORO_DL / MODEL_FILE, dest / MODEL_FILE)
    for v in catalogue_voices():
        link_or_copy(KOKORO_DL / "voices" / f"{v['id']}.bin", dest / "voices" / f"{v['id']}.bin")
    for f in LEXICON_FILES:
        link_or_copy(KOKORO_DL / "misaki" / f, dest / "lexicon" / f)
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(CATALOGUE, dest / CATALOGUE.name)


def espeak_patch_hashes() -> dict[str, str]:
    return {p.name: sha256(p) for p in sorted(ESPEAK_PATCHES.glob("*.patch"))}


def espeak_problem(root: Path = ESPEAK_DIR) -> str | None:
    """None when `root` is a complete eSpeak NG tree whose English dictionary was compiled with patches/espeak-ng as
    they are now (its manifest names those patches and its en_dict); else what is wrong."""
    missing = [f for f in ESPEAK_FILES if not (root / f).is_file()]
    if missing:
        return f"{missing[0]} is missing"
    manifest = root / DICT_MANIFEST
    if not manifest.is_file():
        return f"{DICT_MANIFEST} is missing"
    try:
        m = json.loads(manifest.read_text(encoding="utf-8"))
        commit, patches, en_dict_sha = m["espeak_ng_commit"], m["patches"], m["en_dict_sha256"]
    except (ValueError, KeyError, TypeError) as e:
        return f"{DICT_MANIFEST} cannot be read ({e!r})"
    if commit != ESPEAK_COMMIT:
        return f"it was built from eSpeak NG {commit}, not {ESPEAK_COMMIT}"
    if patches != espeak_patch_hashes():
        return f"{DICT_MANIFEST} names other patches than patches/espeak-ng holds"
    if en_dict_sha == UPSTREAM_EN_DICT_SHA256:
        return f"{DICT_MANIFEST} names upstream's en_dict, not one compiled with patches/espeak-ng"
    if sha256(root / "espeak-ng-data" / "en_dict") != en_dict_sha:
        return f"espeak-ng-data/en_dict is not the file {DICT_MANIFEST} names"
    return None


def require_espeak():
    problem = espeak_problem()
    if problem:
        sys.exit(f"third_party/espeak-ng is not usable ({problem}): run `python build.py espeak`")


def _differing_files(a: Path, b: Path) -> list[str]:
    """The relative paths of the files that differ between two folders, or are in one of them only."""
    fa = {p.relative_to(a).as_posix() for p in a.rglob("*") if p.is_file()}
    fb = {p.relative_to(b).as_posix() for p in b.rglob("*") if p.is_file()}
    return sorted((fa ^ fb) | {f for f in fa & fb if (a / f).read_bytes() != (b / f).read_bytes()})


def espeak_patches(kind: str) -> list[Path]:
    """patches/espeak-ng/*.patch of one kind: "source" (they change src/, applied to the unpacked source before it is
    built) or "dictionary" (they change dictsource/, applied by compile_english_dictionary). A patch that touches both,
    or neither, stops the build."""
    out = []
    for patch in sorted(ESPEAK_PATCHES.glob("*.patch")):
        paths = [line.split()[2][2:] for line in patch.read_text(encoding="utf-8").splitlines() if line.startswith("diff --git a/")]
        kinds = {"source" if p.startswith("src/") else "dictionary" if p.startswith("dictsource/") else "other" for p in paths}
        if len(kinds) != 1 or "other" in kinds:
            sys.exit(f"patches/espeak-ng/{patch.name} must change files under src/ only or under dictsource/ only")
        if kind in kinds:
            out.append(patch)
    return out


def unpack_espeak_source():
    """third_party/espeak-ng-src: the pinned source archive unpacked, its top folder dropped, and the source patches of
    patches/espeak-ng applied. A tree whose stamp records another archive or other patches is unpacked again."""
    stamp = ESPEAK_SRC / ".kokoro-stamp.json"
    want = {"archive_sha256": ESPEAK_SHA, "source_patches": {p.name: sha256(p) for p in espeak_patches("source")}}
    if stamp.is_file() and json.loads(stamp.read_text(encoding="utf-8")) == want:
        return
    if not ESPEAK_ZIP.exists() or sha256(ESPEAK_ZIP) != ESPEAK_SHA:
        sys.exit(f"{ESPEAK_ZIP.relative_to(ROOT).as_posix()} missing or damaged: run `python build.py fetch`")
    if ESPEAK_SRC.exists():
        shutil.rmtree(ESPEAK_SRC)
    tmp = THIRD / "espeak-ng-src.unpack"
    if tmp.exists():
        shutil.rmtree(tmp)
    with zipfile.ZipFile(ESPEAK_ZIP) as z:
        z.extractall(tmp)
    (tmp / ESPEAK_ZIP_ROOT).rename(ESPEAK_SRC)
    shutil.rmtree(tmp)
    # GIT_CEILING_DIRECTORIES: git must not find this repository above third_party/ and read the paths against it.
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(THIRD))
    for patch in espeak_patches("source"):
        if subprocess.call(["git", "apply", "--whitespace=nowarn", str(patch)], cwd=str(ESPEAK_SRC), env=env) != 0:
            sys.exit(f"patches/espeak-ng/{patch.name} does not apply to eSpeak NG {ESPEAK_COMMIT[:8]} (git's message above)")
        print(f"  {patch.name}: applied to the source")
    stamp.write_text(json.dumps(want, indent=2) + "\n", encoding="utf-8")


def compile_english_dictionary(espeak_exe: Path, upstream_data: Path, dest_data: Path) -> dict:
    """Puts into dest_data/en_dict the English dictionary compiled from eSpeak NG's pinned dictsource/en_* with
    patches/espeak-ng applied, and returns the manifest that records it (the Piper edition's procedure, spec 3.4c).
    upstream_data is the espeak-ng-data the build compiled, unchanged. The sources are read from the pinned archive
    itself, never from the unpacked tree: the copies are patched in a work folder under build/. (The source patches
    change the library's text output only, not the dictionary compiler.) The unpatched sources
    are compiled first and must give upstream's en_dict byte for byte, the proof that this procedure reproduces
    upstream's file, so that the shipped one differs from it by the patch alone."""
    patches = espeak_patches("dictionary")
    if not patches:
        sys.exit("patches/espeak-ng holds no dictionary *.patch")
    work = BUILD / "espeak-ng-dict"
    if work.exists():
        shutil.rmtree(work)
    (work / "dictsource").mkdir(parents=True)
    shutil.copytree(upstream_data, work / "espeak-ng-data")
    prefix = f"{ESPEAK_ZIP_ROOT}/dictsource/"
    with zipfile.ZipFile(ESPEAK_ZIP) as z:
        sources = sorted(n for n in z.namelist() if n.startswith(prefix + "en_") and "/" not in n[len(prefix):])
        for name in sources:
            (work / "dictsource" / name[len(prefix):]).write_bytes(z.read(name))
    names = [n[len(prefix):] for n in sources]
    print(f"  English dictionary sources from eSpeak NG {ESPEAK_COMMIT[:8]}: {', '.join(names)}")

    def compile_en():
        run([espeak_exe, f"--path={work}", "--compile=en"], cwd=work / "dictsource")

    compile_en()
    changed = _differing_files(work / "espeak-ng-data", upstream_data)
    if changed:
        sys.exit(f"compiling eSpeak NG's unpatched English sources did not reproduce the built data ({', '.join(changed)} "
                 f"differ, in {work}): the dictionary cannot be patched by this procedure")
    unpatched = work / "espeak-ng-data" / "en_dict"
    if unpatched.stat().st_size != UPSTREAM_EN_DICT_SIZE or sha256(unpatched) != UPSTREAM_EN_DICT_SHA256:
        sys.exit(f"compiling eSpeak NG's unpatched English sources gave an en_dict of {unpatched.stat().st_size:,} bytes, "
                 f"sha256 {sha256(unpatched)}, not upstream's ({UPSTREAM_EN_DICT_SIZE:,} bytes, "
                 f"{UPSTREAM_EN_DICT_SHA256}): the dictionary cannot be patched by this procedure")
    print(f"  unpatched: en_dict is upstream's byte for byte ({UPSTREAM_EN_DICT_SIZE:,} bytes, {UPSTREAM_EN_DICT_SHA256})")
    # GIT_CEILING_DIRECTORIES: git must not find this repository above build/ and read the patch's paths against it.
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(BUILD))
    git = ["git", "apply", "--whitespace=nowarn"]
    for patch in patches:
        before = {n: (work / "dictsource" / n).read_bytes() for n in names}
        if subprocess.call(git + ["--check", str(patch)], cwd=str(work), env=env) != 0:
            sys.exit(f"patches/espeak-ng/{patch.name} does not apply to eSpeak NG {ESPEAK_COMMIT[:8]}'s English "
                     f"dictionary sources (git's message above)")
        if subprocess.call(git + [str(patch)], cwd=str(work), env=env) != 0:
            sys.exit(f"patches/espeak-ng/{patch.name} passed git apply --check but could not be applied")
        if all((work / "dictsource" / n).read_bytes() == b for n, b in before.items()):
            sys.exit(f"{patch.name} changed none of the English dictionary sources")
        print(f"  {patch.name}: applied")
    compile_en()
    changed = _differing_files(work / "espeak-ng-data", upstream_data)
    if changed != ["en_dict"]:
        sys.exit(f"the patched English sources changed {', '.join(changed) or 'nothing'} in the data, not en_dict alone "
                 f"(in {work})")
    shutil.copy2(work / "espeak-ng-data" / "en_dict", dest_data / "en_dict")
    en_dict = dest_data / "en_dict"
    print(f"  patched: en_dict {en_dict.stat().st_size:,} bytes, sha256 {sha256(en_dict)}")
    return {"about": "espeak-ng-data/en_dict is compiled by `python build.py espeak` from eSpeak NG's dictsource/en_* "
                     "with these patches applied; build, test and stage refuse a tree whose files differ from it",
            "espeak_ng_commit": ESPEAK_COMMIT,
            "patches": espeak_patch_hashes(),
            "en_dict_sha256": sha256(en_dict),
            "en_dict_size": en_dict.stat().st_size,
            "upstream_en_dict_sha256": sha256(upstream_data / "en_dict"),
            "upstream_en_dict_size": (upstream_data / "en_dict").stat().st_size}


def cmd_espeak(args):
    """third_party/espeak-ng from the pinned source: the static library (x64, /MT) and its headers, espeak-ng.exe (the
    dictionary compiler) and espeak-ng-data with the patched English dictionary. Skipped when the tree is complete and
    matches the pins and patches, unless --force. The new tree is put together beside the old one first."""
    if not getattr(args, "force", False) and espeak_problem() is None:
        print("third_party/espeak-ng is up to date")
        return
    unpack_espeak_source()
    env = vc_env("x64")
    if ESPEAK_BUILD.exists():   # from scratch: a cache from other options would keep them
        shutil.rmtree(ESPEAK_BUILD)
    run(["cmake", "-S", ESPEAK_SRC, "-B", ESPEAK_BUILD, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         *ESPEAK_CMAKE_OPTIONS], env)
    run(["cmake", "--build", ESPEAK_BUILD], env)
    new = THIRD / "espeak-ng.new"
    if new.exists():
        shutil.rmtree(new)
    (new / "lib").mkdir(parents=True)
    (new / "bin").mkdir()
    shutil.copytree(ESPEAK_SRC / "src" / "include" / "espeak-ng", new / "include" / "espeak-ng")
    shutil.copy2(ESPEAK_BUILD / "src" / "libespeak-ng" / "espeak-ng.lib", new / "lib" / "espeak-ng.lib")
    shutil.copy2(ESPEAK_BUILD / "src" / "ucd-tools" / "ucd.lib", new / "lib" / "ucd.lib")
    shutil.copy2(ESPEAK_BUILD / "src" / "espeak-ng.exe", new / "bin" / "espeak-ng.exe")
    data = ESPEAK_BUILD / "espeak-ng-data"
    shutil.copytree(data, new / "espeak-ng-data")
    for licence in ("COPYING", "COPYING.APACHE", "COPYING.BSD2", "COPYING.UCD"):
        shutil.copy2(ESPEAK_SRC / licence, new / licence)
    try:
        manifest = compile_english_dictionary(new / "bin" / "espeak-ng.exe", data, new / "espeak-ng-data")
    except BaseException:
        shutil.rmtree(new, ignore_errors=True)
        raise
    (new / DICT_MANIFEST).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    problem = espeak_problem(new)
    if problem:
        sys.exit(f"the new eSpeak NG tree in {new} is not usable: {problem}")
    old = THIRD / "espeak-ng.old"
    if old.exists():
        shutil.rmtree(old)
    if ESPEAK_DIR.exists():
        try:
            ESPEAK_DIR.rename(old)
        except OSError as e:
            shutil.rmtree(new)
            sys.exit(f"third_party/espeak-ng is in use ({e}); close what uses its files (a test, a host) and run again")
    new.rename(ESPEAK_DIR)
    shutil.rmtree(old, ignore_errors=True)
    size = sum(p.stat().st_size for p in (ESPEAK_DIR / "espeak-ng-data").rglob("*") if p.is_file())
    print(f"third_party/espeak-ng ready (espeak-ng-data {size / 1048576:.1f} MB)")


def require_onnxruntime() -> Path:
    """build/onnxruntime-win-x64-<ver>, unpacked from the pinned zip when missing."""
    if not (ORT_DIR / "lib" / "onnxruntime.dll").exists():
        if not ORT_ZIP.exists() or sha256(ORT_ZIP) != ORT_SHA:
            sys.exit(f"{ORT_ZIP.relative_to(ROOT).as_posix()} missing or damaged: run `python build.py fetch`")
        BUILD.mkdir(exist_ok=True)
        # Unpacked beside its place and moved there whole: an unpack cut short would leave half a DLL that the check
        # above takes for a good one ever after.
        tmp = BUILD / "onnxruntime.unpack"
        for left in (tmp, ORT_DIR):
            if left.exists():
                shutil.rmtree(left)
        with zipfile.ZipFile(ORT_ZIP) as z:
            z.extractall(tmp)
        (tmp / ORT_DIR.name).rename(ORT_DIR)
        shutil.rmtree(tmp)
    return ORT_DIR


def cmd_build(args):
    for need in ("doctest.h", "json.hpp"):
        if not (VENDOR / need).exists():
            sys.exit(f"vendor/{need} missing: run `python build.py fetch`")
    # The x64 host and its tests: eSpeak NG, ONNX Runtime's headers and DLLs, the model's vocabulary (src/host)
    require_espeak()
    require_onnxruntime()
    require_kokoro()
    cfg = "Debug" if args.debug else "Release"
    for arch in ARCHES:
        env = vc_env(arch)
        b = BUILD / arch
        run(["cmake", "-S", ROOT, "-B", b, "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={cfg}",
             f"-DPython3_EXECUTABLE={sys.executable}", f"-DKOKORO_ORT_DIR={ORT_DIR.as_posix()}"], env)
        run(["cmake", "--build", b], env)
    lay_out_model(TEST_MODEL)   # what the tests' hosts read (hard links: nothing is copied again)


def require_built(exe: Path) -> Path:
    """exe, or an exit naming it: a program the build makes is never skipped quietly."""
    if not exe.exists():
        sys.exit(f"{exe} is missing: run `python build.py build`")
    return exe


def cmd_test(args):
    if args.sapi:   # the smoke test speaks through whatever the KokoroTTS token names: it must be this build's stage
        import winreg
        named = [_token_install_dir(view) for view in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY)]
        if not all(d and _same_path(d, STAGE) for d in named):
            sys.exit(f"--sapi needs `python build.py register-dev` (elevated): the KokoroTTS voice token names "
                     f"{named[0] or '(nothing)'} (64-bit view) and {named[1] or '(nothing)'} (32-bit view), not {STAGE}")
    # The Roman numeral word lists compiled into the engine must be what data/roman/lists.json says (spec 3.4c).
    run([sys.executable, ROOT / "tools" / "gen_roman_lists.py", "--check"], cwd=ROOT)
    for arch in ARCHES:
        run([BUILD / arch / "tests" / "unit_tests.exe"], cwd=ROOT)
        run([require_built(BUILD / arch / "tests" / "speak_test.exe")], cwd=ROOT)
    # Every one of them is built with x64 (tests/CMakeLists.txt): a missing one fails the run instead of being skipped.
    # Both read the model folder cmd_build lays out (build/model) and the eSpeak NG data of third_party/espeak-ng.
    require_espeak()
    lay_out_model(TEST_MODEL)
    espeak_data = ESPEAK_DIR / "espeak-ng-data"
    # The English G2P library on its own, against the misaki reference (lexicons from downloads/kokoro/misaki, the
    # default it is built with); its report file goes beside it, not into the source tree.
    g2p_tests = BUILD / "x64" / "tests" / "g2p_en_test"
    run([require_built(g2p_tests / "g2p_en_test.exe")], cwd=g2p_tests)
    run([require_built(BUILD / "x64" / "tests" / "kokoro_test.exe"), "--model-dir", TEST_MODEL, "--espeak-data", espeak_data],
        cwd=ROOT)
    host_test = require_built(BUILD / "x64" / "tests" / "host_test.exe")
    run([host_test, "--host", BUILD / "x64" / "src" / "host" / "KokoroSapiHost.exe",
         "--model-dir", TEST_MODEL, "--espeak-data", espeak_data], cwd=ROOT)
    settings_exe = require_built(BUILD / "x64" / "src" / "settings" / "KokoroVoiceSettings.exe")
    # The self-test's voice tab checks start the staged host (on a pipe of their own): stage it when it is missing
    # or older than the build, or the stage lacks the voice catalogue.
    built_host = BUILD / "x64" / "src" / "host" / "KokoroSapiHost.exe"
    staged_host = STAGE / "bin" / "KokoroSapiHost.exe"
    stage_incomplete = stage_problem() is not None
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
    # A picture of each tab in each theme, for people to look at (the self-test checked the painting).
    shots = BUILD / "screenshots"
    for theme in ("dark", "light"):
        rc = subprocess.call([str(settings_exe), "--screenshot", str(shots), "--install-dir", str(STAGE),
                              "--settings-key", r"Software\Kokoro TTS Test\SAPI", "--theme", theme], timeout=60)
        if rc != 0:
            sys.exit(f"KokoroVoiceSettings --screenshot ({theme}) failed with {rc}")
    print(f"settings screenshots in {shots}")
    # An update while programs hold KokoroSapi.dll, with a small setup of its own (installer/engine_dll.iss).
    run([sys.executable, ROOT / "tests" / "setup_test" / "engine_update_test.py"], cwd=ROOT)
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


def stage_problem() -> str | None:
    """None when dist/stage holds the model, every voice of the catalogue, the English lexicons and the eSpeak NG data of third_party/espeak-ng
    (its English dictionary the patched one); else what is missing or differs."""
    model = STAGE / "model"
    for f in [MODEL_FILE, CATALOGUE.name] + [f"voices/{v['id']}.bin" for v in catalogue_voices()] + \
             [f"lexicon/{f}" for f in LEXICON_FILES]:
        if not (model / f).is_file():
            return f"model/{f} is missing"
    if (model / MODEL_FILE).stat().st_size != (KOKORO_DL / MODEL_FILE).stat().st_size:
        return f"model/{MODEL_FILE} is not the downloaded model"
    data = STAGE / "espeak-ng-data"
    if not (data / "en_dict").is_file():
        return "espeak-ng-data/en_dict is missing"
    manifest = json.loads((ESPEAK_DIR / DICT_MANIFEST).read_text(encoding="utf-8"))
    if sha256(data / "en_dict") != manifest["en_dict_sha256"]:
        return "espeak-ng-data/en_dict is not the patched dictionary of third_party/espeak-ng"
    return None


def espeak_manifest() -> str:
    """The text of the stage's espeak-ng-data/files.sha256 (src/host/espeak_files.h)."""
    sys.path.insert(0, str(ROOT / "tools"))
    import gen_espeak_hashes
    return gen_espeak_hashes.manifest(STAGE / "espeak-ng-data", CATALOGUE)


def stale_stage_problem() -> str | None:
    """None when dist/stage is what `stage` would put there now; else what is not. For the installer, which packs the
    stage as it finds it: binaries built since (or not built since VERSION was raised), and the model files against their
    pins by hash (stage checks their sizes only, and every voice file has the same size)."""
    built_version = BUILD / "x64" / "generated" / "version.h"
    if built_version.is_file() and f'"{VERSION}"' not in built_version.read_text(encoding="utf-8"):
        return f"the binaries were not built as version {VERSION}: run `python build.py build` first"
    for arch in ARCHES:   # `build --debug` uses the same folders
        cache = BUILD / arch / "CMakeCache.txt"
        if cache.is_file() and "CMAKE_BUILD_TYPE:STRING=Release" not in cache.read_text(encoding="utf-8", errors="replace").splitlines():
            return f"build/{arch} is not a Release build: run `python build.py build` first"
    sources = {f"bin/{arch}/KokoroSapi.dll": BUILD / arch / "src" / "engine" / "KokoroSapi.dll" for arch in ARCHES}
    sources["bin/KokoroSapiHost.exe"] = BUILD / "x64" / "src" / "host" / "KokoroSapiHost.exe"
    sources["bin/KokoroVoiceSettings.exe"] = BUILD / "x64" / "src" / "settings" / "KokoroVoiceSettings.exe"
    sources.update({f"bin/{name}": ORT_DIR / "lib" / name for name in ORT_DLLS})
    sources[f"model/{CATALOGUE.name}"] = CATALOGUE
    sources.update({f"bias/{f.name}": f for f in (ROOT / "data" / "bias").glob("*.json")})
    sources.update({f"LICENSES/{f.name}": f for f in (ROOT / "LICENSES").iterdir()})
    for rel, source in sources.items():
        if not (STAGE / rel).is_file():
            return f"{rel} is missing"
        if source.is_file() and sha256(source) != sha256(STAGE / rel):
            return f"{rel} is not the current {source.relative_to(ROOT).as_posix()}"
    # version.h is written before anything compiles, and the check above reads the x64 one only: the binaries themselves
    # (the host has no version resource, its log line holds the version) tell one that a failed build left behind.
    for rel in ("bin/x64/KokoroSapi.dll", "bin/x86/KokoroSapi.dll", "bin/KokoroVoiceSettings.exe", "bin/KokoroSapiHost.exe"):
        encoding = "ascii" if rel == "bin/KokoroSapiHost.exe" else "utf-16-le"
        if f"{VERSION}\0".encode(encoding) not in (STAGE / rel).read_bytes():
            return f"{rel} was not built as version {VERSION}: run `python build.py build` first"
    # The host refuses eSpeak NG data other than the files it was built with (src/host/espeak_files.cpp).
    if subprocess.call([sys.executable, str(ROOT / "tools" / "gen_espeak_hashes.py"), str(STAGE / "espeak-ng-data"), str(CATALOGUE),
                        str(BUILD / "x64" / "src" / "host" / "generated" / "espeak_hashes.inc"), "--check"]) != 0:
        return "espeak-ng-data is not what the host was built with: run `python build.py build` first"
    listed = STAGE / "espeak-ng-data" / "files.sha256"
    if not listed.is_file() or listed.read_text(encoding="ascii") != espeak_manifest():
        return "espeak-ng-data/files.sha256 does not list the staged files"
    pins = {p["path"]: p["sha256"] for p in kokoro_pins()}
    files = {MODEL_FILE: MODEL_FILE} | {f"voices/{v['id']}.bin": f"voices/{v['id']}.bin" for v in catalogue_voices()} | \
            {f"lexicon/{f}": f"misaki/{f}" for f in LEXICON_FILES}
    for rel, pinned in files.items():
        if sha256(STAGE / "model" / rel) != pins.get(pinned):
            return f"model/{rel} does not have the SHA-256 pinned in data/{KOKORO_PINS.name}: run `python build.py fetch` first"
    return None


def cmd_stage(args):
    bias = sorted((ROOT / "data" / "bias").glob("*.json"))   # the normalization bias dictionaries (data/bias/README.md)
    if not bias:
        sys.exit("data/bias holds no *.json dictionary")
    ort = require_onnxruntime()
    require_espeak()
    require_kokoro()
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
    for name in ORT_DLLS:   # the host loads them from its own folder (kokoro_model.cpp)
        shutil.copy2(ort / "lib" / name, STAGE / "bin" / name)
    for dll in vc_runtime_dlls():
        shutil.copy2(dll, STAGE / "bin" / dll.name)
    if (ROOT / "LICENSES").exists():
        shutil.copytree(ROOT / "LICENSES", STAGE / "LICENSES", dirs_exist_ok=True)
    # The model and the voices as hard links into downloads/kokoro where the volume allows (325 MB not copied on every
    # stage); the installer compiler reads them like any file. Then the catalogue.
    lay_out_model(STAGE / "model")
    # eSpeak NG's data, the English dictionary compiled with patches/espeak-ng among it (engine and settings look for
    # <install dir>/espeak-ng-data).
    shutil.copytree(ESPEAK_DIR / "espeak-ng-data", STAGE / "espeak-ng-data")
    differing = _differing_files(ESPEAK_DIR / "espeak-ng-data", STAGE / "espeak-ng-data")
    if differing:
        sys.exit(f"dist/stage/espeak-ng-data differs from third_party/espeak-ng's: {differing[:5]}")
    (STAGE / "espeak-ng-data" / "files.sha256").write_text(espeak_manifest(), encoding="ascii", newline="\n")
    for f in bias:   # the dictionaries only, not the README
        shutil.copy2(f, STAGE / "bias" / f.name)
    problem = stage_problem()
    if problem:
        sys.exit(f"dist/stage is incomplete after staging: {problem}")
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
    problem = stage_problem() if (STAGE / "bin" / "KokoroSapiHost.exe").exists() else "bin/KokoroSapiHost.exe is missing"
    if problem:
        sys.exit(f"dist/stage is incomplete ({problem}): run `python build.py stage` before `installer`")
    problem = stale_stage_problem()
    if problem:
        sys.exit(f"dist/stage is out of date ({problem}): run `python build.py stage` before `installer`")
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
    # A host started through the dev registration idles for ten minutes on the user's pipe; an installed Kokoro TTS
    # would refuse it ("another program answered on the voice pipe") until then, so stop it now.
    host = STAGE / "bin" / "KokoroSapiHost.exe"
    if host.exists():
        subprocess.call([str(host), "--shutdown-all"])
    print("dev registration removed")


def cmd_samples(args):
    """build/samples/*.wav: one passage per language (and the voices af_heart, am_michael, bf_emma), rendered by the
    built host through its pipe, as an application would get it; kokoro_samples prints the time each took."""
    require_espeak()
    lay_out_model(TEST_MODEL)
    run([require_built(BUILD / "x64" / "tests" / "kokoro_samples.exe"),
         "--host", require_built(BUILD / "x64" / "src" / "host" / "KokoroSapiHost.exe"),
         "--model-dir", TEST_MODEL, "--espeak-data", ESPEAK_DIR / "espeak-ng-data", "--out", SAMPLES], cwd=ROOT)


def cmd_all(args):
    refuse_released_package()   # before an hour of building ends in the refusal
    cmd_espeak(args)            # a no-op when third_party/espeak-ng is up to date
    cmd_build(args)
    cmd_test(args)
    cmd_stage(args)
    cmd_installer(args)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("fetch").set_defaults(fn=cmd_fetch)
    e = sub.add_parser("espeak")
    e.add_argument("--force", action="store_true", help="build it again even when third_party/espeak-ng is up to date")
    e.set_defaults(fn=cmd_espeak)
    sub.add_parser("samples").set_defaults(fn=cmd_samples)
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
    for name, default in (("debug", False), ("sapi", False), ("force", False)):
        if not hasattr(args, name):
            setattr(args, name, default)
    args.fn(args)


if __name__ == "__main__":
    main()
