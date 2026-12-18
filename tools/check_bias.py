#!/usr/bin/env python3
"""Check the normalization bias dictionaries (data/bias/*.json) against data/bias/README.md.

    python tools/check_bias.py [files...]      default: every data/bias/*.json

Errors (exit 1): invalid JSON or UTF-8 (a BOM counts), missing or wrong-typed fields, a `from` that is empty,
too long, has forbidden characters, leading/trailing whitespace or a double space, a duplicate `from` (exact
casing), a `to` that is empty, has digits, double spaces or characters outside letters, spaces, hyphens and
apostrophes, a unit that is not [singular, plural] of two non-empty strings, an unknown pattern name, `name` not
matching the file name, entries not sorted by `from` (ordinal), or a single-letter `from`.
Warnings (printed, exit 0): an all-lowercase alphabetic `from` (it matches any casing, so it must not be an
ordinary word: review the list), a `from` of two letters, and a `to` identical to its `from`.
"""
import json
import re
import sys
import unicodedata
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIAS_DIR = ROOT / "data" / "bias"
PATTERNS = {"military_time", "money_magnitudes"}
FROM_CHARS = re.compile(r"^[0-9A-Za-zÀ-ɏ./\-'&+#% ]+$")
TO_CHARS = re.compile(r"^[A-Za-zÀ-ɏ' \-]+$")


def check_file(path: Path):
    errors, warnings = [], []
    raw = path.read_bytes()
    if raw.startswith(b"\xef\xbb\xbf"):
        errors.append("file starts with a UTF-8 BOM")
    if b"\r\n" in raw:
        warnings.append("CRLF line endings (git normalises them; LF preferred)")
    try:
        data = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as e:
        return [f"not valid UTF-8 JSON: {e}"], warnings, 0, 0
    if not isinstance(data, dict):
        return ["top level is not an object"], warnings, 0, 0
    for key, kind in (("name", str), ("title", str), ("version", int), ("terms", list), ("units", dict), ("patterns", list)):
        if key not in data:
            errors.append(f"missing field {key!r}")
        elif not isinstance(data[key], kind):
            errors.append(f"field {key!r} is not a {kind.__name__}")
    if errors:
        return errors, warnings, 0, 0
    if data["name"] != path.stem:
        errors.append(f"name {data['name']!r} does not match the file name {path.stem!r}")
    if data["version"] != 1:
        errors.append(f"version {data['version']!r} is not 1")
    for p in data["patterns"]:
        if p not in PATTERNS:
            errors.append(f"unknown pattern {p!r}")
    seen = {}
    froms = []
    for i, term in enumerate(data["terms"]):
        where = f"terms[{i}]"
        if not isinstance(term, dict) or "from" not in term or "to" not in term:
            errors.append(f"{where}: not an object with 'from' and 'to'")
            continue
        src, dst = term["from"], term["to"]
        if not isinstance(src, str) or not isinstance(dst, str):
            errors.append(f"{where}: 'from' and 'to' must be strings")
            continue
        where = f"terms[{i}] {src!r}"
        for extra in term:
            if extra not in ("from", "to", "note"):
                errors.append(f"{where}: unknown field {extra!r}")
        if not src:
            errors.append(f"{where}: empty 'from'")
            continue
        if len(src) > 40:
            errors.append(f"{where}: 'from' longer than 40 characters")
        if src != src.strip() or "  " in src:
            errors.append(f"{where}: 'from' has leading/trailing whitespace or a double space")
        if not FROM_CHARS.match(src):
            errors.append(f"{where}: 'from' has a character outside letters, digits, . / - ' & + # % and spaces")
        letters = [c for c in src if c.isalpha()]
        if len(src) == 1:
            errors.append(f"{where}: single-character 'from'")
        if src in seen:
            errors.append(f"{where}: duplicate of terms[{seen[src]}]")
        seen[src] = i
        froms.append(src)
        if not dst:
            errors.append(f"{where}: empty 'to'")
        elif dst != dst.strip() or "  " in dst:
            errors.append(f"{where}: 'to' has leading/trailing whitespace or a double space")
        elif any(c.isdigit() for c in dst):
            errors.append(f"{where}: 'to' contains a digit (write numbers as words)")
        elif not TO_CHARS.match(dst):
            bad = sorted({c for c in dst if not TO_CHARS.match(c)})
            errors.append(f"{where}: 'to' has characters outside letters, spaces, hyphens and apostrophes: {bad}")
        if src == dst:
            warnings.append(f"{where}: 'to' equals 'from'")
        if letters and all(c.islower() for c in letters) and src.isalpha():
            if len(src) <= 3:
                warnings.append(f"{where}: short all-lowercase 'from' matches any casing: make sure it is no ordinary word")
            else:
                warnings.append(f"{where}: all-lowercase 'from' matches any casing: review")
        elif len(letters) == 2 and src.isalpha():
            warnings.append(f"{where}: two-letter 'from'")
    if froms != sorted(froms):
        errors.append("terms are not sorted by 'from' (ordinal order)")
    for key, val in data["units"].items():
        where = f"units[{key!r}]"
        if not key or key != key.strip() or " " in key:
            errors.append(f"{where}: bad unit key")
        if not (isinstance(val, list) and len(val) == 2 and all(isinstance(x, str) and x.strip() for x in val)):
            errors.append(f"{where}: value must be [singular, plural], two non-empty strings")
        elif any(c.isdigit() for c in val[0] + val[1]):
            errors.append(f"{where}: unit words contain a digit")
    return errors, warnings, len(data["terms"]), len(data["units"])


def main(argv):
    files = [Path(a) for a in argv[1:]] or sorted(BIAS_DIR.glob("*.json"))
    if not files:
        print(f"no files under {BIAS_DIR}")
        return 1
    failed = False
    for f in files:
        errors, warnings, nterms, nunits = check_file(f)
        status = "FAIL" if errors else "ok  "
        print(f"{status} {f.name}: {nterms} terms, {nunits} units, {len(errors)} errors, {len(warnings)} warnings")
        for e in errors:
            print(f"   error: {e}")
        for w in warnings:
            print(f"   warn:  {w}")
        failed = failed or bool(errors)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
