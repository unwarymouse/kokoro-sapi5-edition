# -*- coding: utf-8 -*-
"""
Generate reference G2P fixtures for the Kokoro SAPI5 C++ port.

Uses the official reference stack exactly as kokoro 0.9.4 / KPipeline builds it:
  en-us/en-gb : misaki.en.G2P(trf=False, british=B, fallback=misaki.espeak.EspeakFallback(british=B), unk='')
                + KPipeline.en_tokenize (510-phoneme chunking)
  es/fr-fr/it/pt-br/hi : misaki.espeak.EspeakG2P(language=L) (KPipeline chunking: 400 chars at sentence boundaries)
No model is loaded (KPipeline(model=False)); only phonemization is exercised.

Usage:
  python generate_g2p_fixtures.py <config.json> <out_dir>
"""
import sys, os, json, re, unicodedata, collections
from dataclasses import replace

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from sentences_en import EN, EN_DIGITS
from sentences_other import ES, FR, IT, PT_BR, HI, OOV_WORDS

import logging
from loguru import logger
logger.remove()

from misaki import en, espeak           # sets espeakng-loader library + data path
from misaki.espeak import EspeakFallback, EspeakG2P
from kokoro import KPipeline
import misaki, kokoro, phonemizer, spacy, espeakng_loader
from phonemizer.backend import EspeakBackend

config_path, out_dir = sys.argv[1], sys.argv[2]
os.makedirs(out_dir, exist_ok=True)
VOCAB = json.load(open(config_path, encoding="utf-8"))["vocab"]

# ---------------------------------------------------------------- instrumentation (observation only)
LEX_LOG, FB_LOG, VIA = [], [], []

_orig_lex_call = en.Lexicon.__call__
def lex_call(self, tk, ctx):
    VIA.clear()
    ps, rating = _orig_lex_call(self, tk, ctx)
    text = tk.text if tk._.alias is None else tk._.alias
    LEX_LOG.append({"text": text, "tag": tk.tag, "phonemes": ps, "rating": rating, "via": list(dict.fromkeys(VIA))})
    return ps, rating
en.Lexicon.__call__ = lex_call

def _wrap(name, labeler):
    orig = getattr(en.Lexicon, name)
    def f(self, *a, **k):
        r = orig(self, *a, **k)
        if isinstance(r, tuple) and len(r) == 2 and r[0] is not None:
            VIA.append(labeler(r))
        return r
    setattr(en.Lexicon, name, f)
_wrap("lookup", lambda r: "lookup:gold" if r[1] == 4 else ("lookup:silver_or_nnp" if r[1] == 3 else "lookup:%s" % r[1]))
_wrap("get_special_case", lambda r: "special_case")
_wrap("get_NNP", lambda r: "nnp_spell")
_wrap("get_number", lambda r: "number")
_wrap("stem_s", lambda r: "stem_s")
_wrap("stem_ed", lambda r: "stem_ed")
_wrap("stem_ing", lambda r: "stem_ing")

_orig_fb_call = EspeakFallback.__call__
def fb_call(self, token):
    raw = self.backend.phonemize([token.text])
    raw = raw[0].strip() if raw else None
    ps, rating = _orig_fb_call(self, token)
    FB_LOG.append({"text": token.text, "espeak_raw": raw, "phonemes": ps, "rating": rating})
    return ps, rating
EspeakFallback.__call__ = fb_call

# ---------------------------------------------------------------- helpers
def to_ids(ps):
    ids = [VOCAB[c] for c in ps if c in VOCAB]
    dropped = sorted({c for c in ps if c not in VOCAB})
    return ids, dropped

def is_punct_only(s):
    return not any(ch.isalnum() for ch in s)

RATING_NAMES = {5: "user_override", 4: "gold_or_rule", 3: "silver_or_rule", 2: "espeak", 1: "bart"}

def classify(tk, rating):
    """Best-effort provenance of a final token. See README for the caveats."""
    if is_punct_only(tk.text):
        return "punct"
    cands = [c for c in LEX_LOG if c["text"] == tk.text and c["phonemes"] is not None]
    fb = [c for c in FB_LOG if c["text"] == tk.text]
    if fb and not cands:
        return "espeak"
    if cands:
        via = cands[-1]["via"]
        if "special_case" in via: return "special_rule"
        if "number" in via: return "number"
        if "nnp_spell" in via: return "nnp_spelled"
        if any(v.startswith("stem_") for v in via): return "stem_" + ("gold" if "lookup:gold" in via else "silver")
        if "lookup:gold" in via: return "gold"
        if "lookup:silver_or_nnp" in via: return "silver"
        return RATING_NAMES.get(cands[-1]["rating"], "unknown")
    if fb:
        return "espeak"
    return "composite"   # merged from sub-tokens (hyphen, '.', camelCase, ...); see sub_calls / sub_fallbacks

def token_rec(tk):
    rating = tk._.rating if tk._.rating is not None else getattr(tk, "rating", None)
    rec = {
        "text": tk.text, "phonemes": tk.phonemes, "whitespace": tk.whitespace, "tag": tk.tag,
        "rating": rating, "source": classify(tk, rating),
    }
    if rec["source"] == "composite":
        rec["sub_calls"] = [{"text": c["text"], "phonemes": c["phonemes"], "rating": c["rating"], "via": c["via"]}
                            for c in LEX_LOG if c["phonemes"] is not None and c["text"] and c["text"] in tk.text]
        rec["sub_fallbacks"] = [{"text": c["text"], "phonemes": c["phonemes"]} for c in FB_LOG if c["text"] in tk.text]
    if rec["source"] == "espeak":
        f = [c for c in FB_LOG if c["text"] == tk.text]
        if f: rec["espeak_raw"] = f[-1]["espeak_raw"]
    return rec

# ---------------------------------------------------------------- English
def run_english(entries, british, label):
    lang = "b" if british else "a"
    pipe = KPipeline(lang_code=lang, model=False)
    out, counts = [], collections.Counter()
    for n, (cat, text, digits) in enumerate(entries, 1):
        ref = [r.phonemes for r in pipe(text)]   # real KPipeline.__call__ path, used as cross-check only
        LEX_LOG.clear(); FB_LOG.clear()
        g2p_string, tokens = pipe.g2p(text)
        chunks, flat_tokens = [], []
        for gs, ps, tks in pipe.en_tokenize(tokens):
            if not ps:
                continue
            if len(ps) > 510:
                ps = ps[:510]
            ids, dropped = to_ids(ps)
            chunks.append({"graphemes": gs, "phonemes": ps, "token_ids": ids, "dropped_chars": dropped})
            flat_tokens.extend(tks)
        # cross-check against the real KPipeline.__call__ path
        assert ref == [c["phonemes"] for c in chunks], (text, ref, chunks)
        toks = [token_rec(t) for t in flat_tokens]
        if not digits:
            for t in toks:
                counts[t["source"] + ("_with_espeak_part" if t["source"] == "composite" and t.get("sub_fallbacks") else "")] += 1
        ids_all = [i for c in chunks for i in c["token_ids"]]
        out.append({
            "id": "%s-%03d" % (label, n), "category": cat, "digits": digits, "text": text,
            "g2p_string": g2p_string,
            "phonemes": " ".join(c["phonemes"] for c in chunks),
            "token_ids": ids_all,
            "dropped_chars": sorted({d for c in chunks for d in c["dropped_chars"]}),
            "chunks": chunks, "tokens": toks,
            "lexicon_calls": list(LEX_LOG), "fallback_calls": list(FB_LOG),
        })
    return out, counts

# ---------------------------------------------------------------- non-English
def mirror_input(text):
    """The text EspeakG2P actually hands to espeak (see misaki/espeak.py)."""
    return text.replace('«', chr(8220)).replace('»', chr(8221)).replace('(', '«').replace(')', '»')

def run_other(sentences, lang_code, label):
    pipe = KPipeline(lang_code=lang_code, model=False)
    out = []
    for n, text in enumerate(sentences, 1):
        results = list(pipe(text))
        chunks = []
        for r in results:
            ids, dropped = to_ids(r.phonemes)
            inp = mirror_input(r.graphemes)
            raw = pipe.g2p.backend.phonemize([inp])
            raw = raw[0].strip() if raw else ""
            # self-check: our independent call reproduces the pipeline output
            assert pipe.g2p(r.graphemes)[0] == r.phonemes
            chunks.append({"graphemes": r.graphemes, "espeak_input": inp, "espeak_raw": raw,
                           "phonemes": r.phonemes, "token_ids": ids, "dropped_chars": dropped})
        out.append({
            "id": "%s-%03d" % (label, n), "category": "prose", "digits": False, "text": text,
            "phonemes": " ".join(c["phonemes"] for c in chunks),
            "espeak_raw": " ".join(c["espeak_raw"] for c in chunks),
            "token_ids": [i for c in chunks for i in c["token_ids"]],
            "dropped_chars": sorted({d for c in chunks for d in c["dropped_chars"]}),
            "chunks": chunks,
        })
    return out

def dump(name, obj):
    with open(os.path.join(out_dir, name), "w", encoding="utf-8", newline="\n") as f:
        json.dump(obj, f, ensure_ascii=False, indent=1)
        f.write("\n")

# ---------------------------------------------------------------- main
entries = [(c, t, False) for c, t in EN] + [(c, t, True) for c, t in EN_DIGITS]
summary = {}
all_dropped = collections.defaultdict(set)

for british, name in ((False, "en-us"), (True, "en-gb")):
    data, counts = run_english(entries, british, name)
    dump(name + ".json", data)
    summary[name] = {"sentences": len(data), "digit_sentences": sum(1 for d in data if d["digits"]),
                     "tokens_non_digit_by_source": dict(counts.most_common())}
    for d in data:
        for c in d["dropped_chars"]: all_dropped[name].add(c)

for code, label, sents in (("e", "es", ES), ("f", "fr-fr", FR), ("i", "it", IT), ("p", "pt-br", PT_BR), ("h", "hi", HI)):
    data = run_other(sents, code, label)
    dump(label + ".json", data)
    summary[label] = {"sentences": len(data)}
    for d in data:
        for c in d["dropped_chars"]: all_dropped[label].add(c)

# ---- OOV words
oov = []
for w in OOV_WORDS:
    rec = {"word": w}
    for british, tag in ((False, "en-us"), (True, "en-gb")):
        b = EspeakBackend(language=tag, preserve_punctuation=True, with_stress=True, tie='^')
        raw = b.phonemize([w])
        raw = raw[0].strip() if raw else None
        fb = EspeakFallback(british=british)
        fps, frating = fb(en.MToken(text=w, tag="NN", whitespace=""))
        pipe = KPipeline(lang_code="b" if british else "a", model=False)
        LEX_LOG.clear(); FB_LOG.clear()
        g, toks = pipe.g2p(w)
        ids, dropped = to_ids(fps or "")
        gids, gdropped = to_ids(g)
        rec[tag] = {
            "espeak_raw": raw,
            "fallback_phonemes": fps, "fallback_rating": frating,
            "fallback_token_ids": ids, "fallback_dropped_chars": dropped,
            "g2p_alone_phonemes": g.strip(), "g2p_alone_token_ids": to_ids(g.strip())[0],
            "g2p_alone_sources": [token_rec(t)["source"] for t in toks],
        }
        for c in dropped + gdropped: all_dropped[tag + "-oov"].add(c)
    oov.append(rec)
dump("en-oov-words.json", oov)
summary["en-oov-words"] = {"words": len(oov)}

summary["dropped_chars"] = {k: sorted(v) for k, v in all_dropped.items()}
summary["dropped_chars_codepoints"] = {k: {c: "U+%04X %s" % (ord(c), unicodedata.name(c, "?")) for c in sorted(v)} for k, v in all_dropped.items()}
summary["versions"] = {
    "python": sys.version, "misaki": getattr(misaki, "__version__", "0.9.4"), "kokoro": "0.9.4",
    "phonemizer-fork": getattr(phonemizer, "__version__", None), "spacy": spacy.__version__,
    "espeak-ng": ".".join(str(x) for x in EspeakBackend.version()) if EspeakBackend.version() else None,
    "espeakng_loader_library": os.path.basename(espeakng_loader.get_library_path()),
}
dump("_summary.json", summary)
print(json.dumps(summary, ensure_ascii=False, indent=1))
