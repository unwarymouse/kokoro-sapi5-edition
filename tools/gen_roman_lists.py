#!/usr/bin/env python3
"""Generate src/common/roman_lists.inc, the word lists of the rule rewrite_roman_numerals (spec 3.4c), from
data/roman/lists.json.

    python tools/gen_roman_lists.py            write the file
    python tools/gen_roman_lists.py --check    exit 1 when the committed file is not what this would write

The output is deterministic: every list sorted by code point (for ASCII, as std::wstring_view compares, so the engine
searches it with std::binary_search), LF line endings whatever the platform. git on Windows may check the file out
with CRLF (core.autocrlf), so --check compares with the file's CRLFs read as LFs.

Errors (exit 1, one line, no traceback): a missing or unreadable lists.json, one that is not JSON, a missing or extra
key, an entry that is not lower-case ASCII letters with single inner spaces (an apostrophe and one final full stop
allowed), a hyphen anywhere but inside a one-word regnal name ("hans-adam": only the ruler part reads a name written
with a hyphen), a duplicate, a title whose numerals are not a non-empty subset of V, X and VI, a ruler whose numerals
are not a non-empty subset of V and X, a ruler of regnal_single_letter that regnal does not hold.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "data" / "roman" / "lists.json"
TARGET = ROOT / "src" / "common" / "roman_lists.inc"

# key in lists.json -> the C++ array it becomes
WORD_LISTS = {
    "heading": "kHeadingWords",
    "regnal": "kRegnalNames",
    "royal_titles": "kRoyalTitles",
    "after_pronoun_i": "kAfterPronounI",
    "iv_before": "kIvBefore",
    "iv_before_weak": "kIvBeforeWeak",
    "iv_after_clear": "kIvAfterClear",
    "iv_after_generic": "kIvAfterGeneric",
    "iv_not_after": "kIvNotAfter",
    "iv_not_before": "kIvNotBefore",
}
# key in lists.json -> (the field that names the entry, the C++ array, its comment, the numerals it may list): lists
# of {<field>, numerals}, each saying which of those numerals the entry takes
NUMERAL_LISTS = {
    "titles": ("title", "kTitles", "the title", ("V", "X", "VI")),
    "regnal_single_letter": ("name", "kRegnalSingleLetter", "the regnal name", ("V", "X")),
}
ENTRY = re.compile(r"^[a-z][a-z']*\.?( [a-z][a-z']*\.?)*$")
HYPHENATED_NAME = re.compile(r"^[a-z][a-z']*(-[a-z][a-z']*)+$")   # one word, regnal only
# The hyphenated names the ruler part may match: those of regnal (kRegnalNames) and so of regnal_single_letter.
HYPHEN_KEYS = ("regnal", "regnal_single_letter")


def fail(message: str):
    sys.exit(f"gen_roman_lists: {message}")


def checked_words(key: str, values) -> list[str]:
    if not isinstance(values, list) or not values:
        fail(f"{key}: not a non-empty list")
    for v in values:
        if not isinstance(v, str):
            fail(f"{key}: {v!r} is not lower-case ASCII words with single spaces")
        if "-" in v:
            if key not in HYPHEN_KEYS or not HYPHENATED_NAME.match(v):
                fail(f"{key}: {v!r} holds a hyphen, which only a one-word regnal name may hold")
        elif not ENTRY.match(v):
            fail(f"{key}: {v!r} is not lower-case ASCII words with single spaces")
    if len(set(values)) != len(values):
        fail(f"{key}: duplicate entries")
    return sorted(values)


def max_words(values) -> int:
    return max(v.count(" ") + 1 for v in values)


def checked_numerals(key: str, field: str, allowed: tuple, entries) -> dict[str, list[str]]:
    """{entry: numerals} of a list of {<field>, numerals}."""
    if not isinstance(entries, list) or not entries:
        fail(f"{key}: not a non-empty list")
    result = {}
    for e in entries:
        if not isinstance(e, dict) or set(e) != {field, "numerals"}:
            fail(f"{key}: {e!r} is not {{{field}, numerals}}")
        if not isinstance(e[field], str):
            fail(f"{key}: {e[field]!r} is not lower-case ASCII words with single spaces")
        numerals = e["numerals"]
        if (not isinstance(numerals, list) or not numerals or not all(isinstance(n, str) for n in numerals)
                or not set(numerals) <= set(allowed) or len(set(numerals)) != len(numerals)):
            fail(f"{key}: {e[field]!r} has numerals {numerals!r}, not a subset of {', '.join(allowed)}")
        result[e[field]] = numerals
    checked_words(key, [e[field] for e in entries])   # the names themselves: words, no duplicates
    return result


def load() -> dict:
    try:
        data = json.loads(SOURCE.read_text(encoding="utf-8"))
    except OSError as e:
        fail(f"cannot read {SOURCE.relative_to(ROOT).as_posix()}: {e.strerror or e}")
    except (UnicodeDecodeError, json.JSONDecodeError) as e:
        fail(f"{SOURCE.relative_to(ROOT).as_posix()} is not JSON: {e}")
    keys = set(WORD_LISTS) | set(NUMERAL_LISTS)
    if not isinstance(data, dict) or set(data) != keys:
        fail(f"{SOURCE.name} must hold exactly the keys {sorted(keys)}")
    return data


def generate() -> bytes:
    data = load()
    lines = [
        "// GENERATED by tools/gen_roman_lists.py from data/roman/lists.json: do not edit. Change the JSON file and",
        "// run `python tools/gen_roman_lists.py`; `python build.py test` fails while this file is not what the script",
        "// writes. Every list is sorted by code point (ASCII: as std::wstring_view compares) for std::binary_search.",
        "",
    ]
    lists = {}
    for key, name in WORD_LISTS.items():
        words = checked_words(key, data[key])
        lists[key] = words
        lines.append(f"constexpr size_t {name}MaxWords = {max_words(words)};")
        lines.append(f"constexpr std::wstring_view {name}[] = {{")
        lines.extend(f'    L"{w}",' for w in words)
        lines.append("};")
        lines.append("")
    for key, (field, name, what, allowed) in NUMERAL_LISTS.items():
        entries = checked_numerals(key, field, allowed, data[key])
        if key == "regnal_single_letter":
            unknown = sorted(set(entries) - set(lists["regnal"]))
            if unknown:
                fail(f"{key}: {unknown!r} not in regnal")
        names = sorted(entries)
        lines.append(f"constexpr size_t {name}MaxWords = {max_words(names)};")
        lines.append(f"constexpr RomanListed {name}[] = {{   // {what}, then whether it takes V, X and VI")
        for n in names:
            v, x, vi = ("true" if numeral in entries[n] else "false" for numeral in ("V", "X", "VI"))
            lines.append(f'    {{L"{n}", {v}, {x}, {vi}}},')
        lines.append("};")
        lines.append("")
    return ("\n".join(lines[:-1]) + "\n").encode("ascii")


def main() -> int:
    wanted = generate()
    if "--check" in sys.argv[1:]:
        have = TARGET.read_bytes().replace(b"\r\n", b"\n") if TARGET.exists() else b""
        if have != wanted:
            print(f"{TARGET.relative_to(ROOT).as_posix()} is not what tools/gen_roman_lists.py writes from "
                  f"{SOURCE.relative_to(ROOT).as_posix()}: run `python tools/gen_roman_lists.py`", file=sys.stderr)
            return 1
        print(f"{TARGET.relative_to(ROOT).as_posix()} matches {SOURCE.relative_to(ROOT).as_posix()}")
        return 0
    TARGET.write_bytes(wanted)
    print(f"wrote {TARGET.relative_to(ROOT).as_posix()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
