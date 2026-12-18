# -*- coding: utf-8 -*-
"""
Reference data for the native English G2P port (src/g2p_en): runs sentences through the exact KPipeline English path
(misaki 0.9.4 G2P(trf=False, british=B, fallback=EspeakFallback(british=B), unk='') + KPipeline.en_tokenize) and records

  - the spaCy tokens (text, fine tag, whitespace) the reference started from ("oracle" tokens: lets the C++ side test
    its rule port independent of its own tokenizer / tag guesser),
  - the final phoneme string for en-us and en-gb,
  - a fallback map: EspeakFallback result for every string the reference sent to espeak, plus for every token /
    subtoken / whitespace word that is not in the lexicons (so a C++ tokenisation that differs still finds a
    recorded espeak answer instead of needing espeak itself).

Usage: python gen_oracle_corpus.py <out.json> <sentences.txt|sentences_en> [more files...]
  `sentences_en` means the fixture list in sentences_en.py (EN + EN_DIGITS, with the digits flag).
  A .txt file is one sentence per line; lines of a file whose name starts with "digits" get digits=true.
"""
import sys, os, json, re
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from loguru import logger
logger.remove()
from misaki import en
from misaki.espeak import EspeakFallback
from kokoro import KPipeline

out_path, inputs = sys.argv[1], sys.argv[2:]
entries = []
for src in inputs:
    if src == 'sentences_en':
        from sentences_en import EN, EN_DIGITS
        entries += [(t, False) for _, t in EN] + [(t, True) for _, t in EN_DIGITS]
    else:
        dig = os.path.basename(src).startswith('digits')
        with open(src, encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if line:
                    entries.append((line, dig or bool(re.search(r'[0-9$£€]', line))))
# de-duplicate, keep order
seen = set(); uniq = []
for t, d in entries:
    if t not in seen:
        seen.add(t); uniq.append((t, d))
entries = uniq

FB_CALLS = []
_orig = EspeakFallback.__call__
def fb_call(self, token):
    r = _orig(self, token)
    FB_CALLS.append((token.text, r[0]))
    return r
EspeakFallback.__call__ = fb_call

pipes = {False: KPipeline(lang_code='a', model=False), True: KPipeline(lang_code='b', model=False)}
fbs = {False: EspeakFallback(british=False), True: EspeakFallback(british=True)}
fbmap = {'en-us': {}, 'en-gb': {}}
subtok = en.subtokenize

def known(lex, w):
    return w in lex.golds or w in lex.silvers or w.lower() in lex.golds or w.lower() in lex.silvers

records = []
for n, (text, digits) in enumerate(entries, 1):
    rec = {'id': 'c%04d' % n, 'digits': digits, 'text': text}
    for british, name in ((False, 'en-us'), (True, 'en-gb')):
        pipe = pipes[british]
        g2p = pipe.g2p
        ptext, toks, feats = en.G2P.preprocess(text)
        doc = g2p.nlp(ptext)
        if not british:
            rec['spacy'] = [[t.text, t.tag_, t.whitespace_] for t in doc]
        FB_CALLS.clear()
        _, tokens = g2p(text)
        chunks = [ps_ for _, ps_, _ in pipe.en_tokenize(tokens)]
        rec[name] = ' '.join(chunks)
        m = fbmap[name]
        for w, p in FB_CALLS:
            m[w] = p
        cands = set()
        for t in doc:
            cands.add(t.text)
            for s in subtok(t.text):
                cands.add(s)
        for w in ptext.split():
            cands.add(w.strip('.,;:!?"“”()[]'))
        for w in cands:
            if not w or w in m or w.isspace() or known(g2p.lexicon, w):
                continue
            if not any(c.isalpha() for c in w):
                continue
            p, _ = fbs[british](en.MToken(text=w, tag='NN', whitespace=''))
            m[w] = p
    records.append(rec)
    if n % 200 == 0:
        print(n, file=sys.stderr)

with open(out_path, 'w', encoding='utf-8', newline='\n') as f:
    json.dump({'sentences': records, 'fallback': fbmap}, f, ensure_ascii=False, separators=(',', ':'))
    f.write('\n')
print(len(records), 'sentences;', {k: len(v) for k, v in fbmap.items()}, 'fallback entries')
