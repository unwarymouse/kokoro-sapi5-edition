# -*- coding: utf-8 -*-
"""
Rule-level reference values for tests/g2p_en_test/test_rules.cpp: misaki 0.9.4 Lexicon methods, apply_stress,
subtokenize, num2words and the spaCy tokenizer, each called directly.

Usage: python gen_unit_reference.py <out.json>
"""
import sys, json
from loguru import logger
logger.remove()
from misaki import en
from num2words import num2words
import spacy

out = []
C = en.TokenContext
nlp = spacy.load('en_core_web_sm', enable=['tok2vec', 'tagger'])
for british in (False, True):
    lx = en.Lexicon(british)
    d = 'gb' if british else 'us'
    def add(kind, args, value):
        out.append({'kind': kind, 'dialect': d, 'args': args, 'expected': value})
    for w in ['churches', 'cats', 'babies', 'dogs', 'wolves', "James's", "teachers'", 'boxes', 'buses']:
        add('stem_s', [w, 'NNS'], lx.stem_s(w, 'NNS', None, C())[0])
    for w in ['walked', 'wanted', 'needed', 'planted', 'stopped', 'gamboled', 'frolicked', 'mended', 'painted']:
        add('stem_ed', [w, 'VBD'], lx.stem_ed(w, 'VBD', None, C())[0])
    for w in ['running', 'jumping', 'making', 'hoping', 'sitting', 'knitting', 'zigzagging', 'tinkering', 'humming']:
        add('stem_ing', [w, 'VBG'], lx.stem_ing(w, 'VBG', 0.5, C())[0])
    for w in ['BBC', 'NASA', 'U.S.', 'FBI', 'Ph.D.', 'abc']:
        add('nnp', [w], lx.get_NNP(w)[0])
    for w, tag, fv in [('the', 'DT', True), ('the', 'DT', False), ('The', 'DT', None), ('THE', 'DT', True),
                       ('a', 'DT', None), ('A', 'NNP', None), ('an', 'DT', True), ('AN', 'NNP', True),
                       ('to', 'TO', True), ('to', 'TO', False), ('to', 'TO', None), ('TO', 'TO', True),
                       ('in', 'IN', False), ('in', 'RP', False), ('in', 'IN', None), ('I', 'PRP', None),
                       ('by', 'RB', None), ('by', 'IN', None), ('am', 'VBP', True), ('am', 'VBP', None),
                       ('AM', 'NNP', True), ('am', 'NN', True), ('used', 'VBD', False), ('used', 'NN', False),
                       ('vs.', 'IN', False), ('vs', 'IN', True), ('&', 'CC', False), ('%', 'NN', True),
                       ('+', 'SYM', True), ('@', 'IN', True), ('.', 'ADD', True), ('/', 'ADD', False),
                       ('e.g.', 'RB', True), ('hello', 'UH', True)]:
        ctx = C(future_vowel=fv, future_to=(w.lower() == 'used'))
        add('special', [w, tag, fv], lx.get_special_case(w, tag, None, ctx)[0])
    for w, tag, fv in [('record', 'VB', False), ('record', 'NN', False), ('read', 'VBD', False), ('read', 'VB', False),
                       ('close', 'JJ', False), ('close', 'VB', False), ('wound', 'VBD', False),
                       ('that', 'DT', False), ('that', 'IN', False), ('have', 'VBP', None), ('have', 'VBP', False),
                       ('NASA', 'NNP', False), ('ACT', 'NN', False), ('ACT', 'VB', False), ('NOT', 'NNP', False),
                       ('NOT', 'RB', False), ('Paris', 'NNP', False), ('xyzzy', 'NN', False)]:
        add('lookup', [w, tag, fv], lx.lookup(w, tag, None, C(future_vowel=fv))[0])
    for w, tag in [('Hello', 'UH'), ('HELLO', 'UH'), ('Paris', 'NNP'), ('STOP', 'VB'), ('STOP', 'NNP'), ('don', 'VBP'),
                   ("n't", 'RB'), ("'s", 'POS'), ("'ll", 'MD'), ('Walked', 'VBD'), ('café', 'NN'),
                   ('1990s', 'CD'), ('3rd', 'JJ'), ('21st', 'JJ'), ('1,234', 'CD'), ('98.6', 'CD'), ('2024', 'CD'),
                   ('12.50', 'CD'), ('-5', 'CD'), ('.75', 'CD'), ('1.2.3', 'CD'), ('ﬁne', 'JJ')]:
        tk = en.MToken(text=w, tag=tag, whitespace='', _=en.MToken.Underscore(is_head=True, num_flags='', prespace=False))
        add('call', [w, tag], lx(tk, C(future_vowel=False))[0])
    for w, cur in [('12.50', '$'), ('300', '£'), ('1', '$'), ('0.99', '$'), ('45', '€')]:
        tk = en.MToken(text=w, tag='CD', whitespace='', _=en.MToken.Underscore(is_head=True, num_flags='', prespace=False, currency=cur))
        add('call_currency', [w, cur], lx(tk, C(future_vowel=False))[0])

def addg(kind, args, value):
    out.append({'kind': kind, 'dialect': '', 'args': args, 'expected': value})
for n in [0, 7, 13, 21, 99, 100, 101, 110, 999, 1000, 1001, 1050, 1234, 2000, 100000, 1234567, 2000500, 2000050,
          1000000000]:
    addg('cardinal', [n], num2words(n))
    addg('ordinal', [n], num2words(n, to='ordinal'))
for n in [1066, 1900, 1905, 1987, 2000, 2005, 2010, 2024, 1600, 999]:
    addg('year', [n], num2words(n, to='year'))
for f in ['98.6', '10.5', '3.14', '0.5', '3.05', '12.0', '10.50', '0.30000000000000004']:
    addg('float', [f], num2words(float(f)))
for w in ["B2B", "camelCase", "XMLHttpRequest", "rock'n'roll", "O'Reilly", "-12.5", "dogs'", "'tis", "state-of-the-art",
          "1,234.5", "a_b", "iPhone", "eBay", "McDonald", "ABCs", "hello!!", "’90s", "x--y"]:
    addg('subtokenize', [w], en.subtokenize(w))
for p in ['ðə', 'hˈɛlO', 'kˈæt', 'ɡˌʊd', 'ɐ', 'mˌIkɹəsˈɔft', 'bk', 'ˌAˈɛm']:
    for st in [-2, -1, -0.5, 0, 0.5, 1, 2]:
        addg('stress', [p, st], en.apply_stress(p, st))
for text in ["hello  world", "a\nb", "don't.", "(a.m.)", "U.S.", "state-of-the-art", "Y'all shouldn't've", "$12.50",
             "e.g.", "10:30", "3/4", "1990s", "co-op's", "'Tis", "O'Reilly", "\"Hi,\" she", "well...", "?!", "--",
             "a--b", "5km", "C++", "50%", "#1", "hello@x.com", "www.google.com", "3rd", "end.Next", "1.2m by 0.8m.",
             "Mr. Brown's dog", "It's 9am.", "and/or", "pre-1990", "x—y", "Wait…what", "(maybe),", "I'm—", "U.K.'s",
             "she said: 'no'", "N.Y.C.", "can't", "Can't", "CAN'T", "gonna", "dunno", "'90s", "ma'am", "o'clock"]:
    addg('tokenize', [text], [[t.text, t.whitespace_] for t in nlp(text)])

with open(sys.argv[1], 'w', encoding='utf-8', newline='\n') as f:
    json.dump(out, f, ensure_ascii=False, indent=0)
    f.write('\n')
print(len(out), 'reference values')
