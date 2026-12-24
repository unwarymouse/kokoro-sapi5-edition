#include <doctest.h>
#include <string>
#include "bias.h"
#include "protocol.h"
#include "speak_plan.h"

using namespace kokoro_sapi;

static SPVTEXTFRAG frag(SPVACTIONS action, const wchar_t* text, ULONG offset, SPVTEXTFRAG* next = nullptr) {
    SPVTEXTFRAG f{};
    f.pNext = next; f.State.eAction = action; f.State.Volume = 100; f.State.RateAdj = 0;
    f.pTextStart = text; f.ulTextLen = static_cast<ULONG>(wcslen(text)); f.ulTextSrcOffset = offset;
    return f;
}

TEST_CASE("speak, silence, bookmark and spell-out fragments") {
    SPVTEXTFRAG f4 = frag(SPVA_SpellOut, L"abc", 40);
    SPVTEXTFRAG f3 = frag(SPVA_Bookmark, L"mark42", 30, &f4);
    SPVTEXTFRAG f2 = frag(SPVA_Silence, L"", 20, &f3); f2.State.SilenceMSecs = 250;
    SPVTEXTFRAG f1 = frag(SPVA_Speak, L"Hello there.", 0, &f2); f1.State.RateAdj = 3; f1.State.Volume = 60;
    const auto plan = plan_fragments(&f1);
    REQUIRE(plan.size() == 4);
    CHECK(plan[0].kind == PlanItem::Kind::Text); CHECK(plan[0].text == L"Hello there."); CHECK(plan[0].src_offset == 0);
    CHECK(plan[0].src_length == 12); CHECK(plan[0].rate_adj == 3); CHECK(plan[0].volume == 60); CHECK_FALSE(plan[0].spell_out);
    CHECK(plan[1].kind == PlanItem::Kind::Silence); CHECK(plan[1].silence_ms == 250);
    CHECK(plan[2].kind == PlanItem::Kind::Bookmark); CHECK(plan[2].text == L"mark42");
    CHECK(plan[3].kind == PlanItem::Kind::Text); CHECK(plan[3].spell_out); CHECK(plan[3].text == L"a, b, c");
    CHECK(plan_has_speech(plan));
}

TEST_CASE("a long spell-out fragment becomes parts of at most 200, each with its own stretch of the text") {
    const std::wstring text = std::wstring(100, L'b') + L"  " + std::wstring(50, L'c') + L" \U0001F602 ";
    SPVTEXTFRAG f = frag(SPVA_SpellOut, text.c_str(), 7);
    f.State.RateAdj = 2; f.State.Volume = 60;
    const auto plan = plan_fragments(&f);
    REQUIRE(plan.size() == 3);   // a letter and its ", " weigh 3: 66 to a part
    size_t letters = 0;
    ULONG next = 7;
    for (const PlanItem& p : plan) {
        CHECK(p.spell_out); CHECK(p.rate_adj == 2); CHECK(p.volume == 60);
        CHECK(text_weight(p.text) <= 200);
        CHECK(p.src_offset == next);
        next = p.src_offset + p.src_length;
        for (const wchar_t c : p.text) letters += c == L'b' || c == L'c';
    }
    CHECK(letters == 150);
    CHECK(next == 7 + text.size());
    CHECK(plan[0].src_length == 66);
    CHECK(plan[2].text.ends_with(L", \U0001F602"));
    // One sentence for a skip, whatever the number of parts.
    for (const SpeakStep& s : build_steps(plan)) { CHECK(s.spell_out); CHECK_FALSE(s.sentence_end); }
    SPVTEXTFRAG blank = frag(SPVA_SpellOut, L"  ", 0);
    CHECK(plan_fragments(&blank).empty());
    // A punctuation mark is said by its name, a word or two: as many to a part as take about as long to say.
    const std::wstring marks(100, L')');
    SPVTEXTFRAG m = frag(SPVA_SpellOut, marks.c_str(), 0);
    const auto named = plan_fragments(&m);
    CHECK(named.size() == 5);
    for (const std::wstring& said : spoken_texts(build_steps(named), TextRules{}, true)) CHECK(said.size() <= 400);
}

TEST_CASE("empty, whitespace and unknown-tag fragments carry no speech") {
    SPVTEXTFRAG e = frag(SPVA_Speak, L"", 0);
    CHECK(plan_fragments(&e).empty());
    CHECK_FALSE(plan_has_speech(plan_fragments(&e)));
    SPVTEXTFRAG ws = frag(SPVA_Speak, L"   ", 0);
    CHECK_FALSE(plan_has_speech(plan_fragments(&ws)));
    SPVTEXTFRAG unk = frag(SPVA_ParseUnknownTag, L"<foo>", 0);
    CHECK(plan_fragments(&unk).empty());
    SPVTEXTFRAG bm = frag(SPVA_Bookmark, L"only", 0);
    const auto only_bookmark = plan_fragments(&bm);
    CHECK(only_bookmark.size() == 1); CHECK_FALSE(plan_has_speech(only_bookmark));
    CHECK(plan_fragments(nullptr).empty());
}

TEST_CASE("pronounce and section fragments speak their text") {
    SPVTEXTFRAG s = frag(SPVA_Section, L"B", 5);
    SPVTEXTFRAG p = frag(SPVA_Pronounce, L"tomato", 0, &s);
    const auto plan = plan_fragments(&p);
    REQUIRE(plan.size() == 2);
    CHECK(plan[0].text == L"tomato"); CHECK(plan[1].text == L"B"); CHECK(plan[1].src_offset == 5);
}

// build_steps: plan items as plan_fragments makes them. SAPI drops the whitespace right after a tag (measured:
// "<spell>ab<bookmark mark="1"/>  cd  </spell>" gives "ab" and "cd  "), so a fragment after a tag starts at a non-space.
static PlanItem text_item(const wchar_t* text, ULONG src_offset, int rate_adj = 0, ULONG volume = 100) {
    PlanItem item;
    item.kind = PlanItem::Kind::Text; item.text = text; item.src_offset = src_offset;
    item.src_length = static_cast<ULONG>(wcslen(text)); item.rate_adj = rate_adj; item.volume = volume;
    return item;
}
static PlanItem spell_item(const wchar_t* spelled, ULONG src_offset, ULONG src_length) {
    PlanItem item = text_item(spelled, src_offset);
    item.src_length = src_length; item.spell_out = true;
    return item;
}
static PlanItem bookmark_item(const wchar_t* name) { PlanItem item; item.kind = PlanItem::Kind::Bookmark; item.text = name; return item; }
static PlanItem silence_item(ULONG ms) { PlanItem item; item.kind = PlanItem::Kind::Silence; item.silence_ms = ms; return item; }

using Kind = SpeakStep::Kind;

TEST_CASE("build_steps: a bookmark inside a sentence stays inside its piece") {
    // Hello <bookmark mark="a"/> world. Next one.   ("world." starts at 27: the tag spans 6..25)
    const auto steps = build_steps({text_item(L"Hello ", 0), bookmark_item(L"a"), text_item(L"world. Next one.", 27)});
    REQUIRE(steps.size() == 2);
    CHECK(steps[0].kind == Kind::Piece);
    CHECK(steps[0].text == L"Hello world.");
    CHECK(steps[0].src_offset == 0);
    CHECK(steps[0].src_length == 33);              // through "world." (27..32), the tag included
    REQUIRE(steps[0].bookmarks.size() == 1);
    CHECK(steps[0].bookmarks[0].name == L"a");
    CHECK(steps[0].bookmarks[0].char_offset == 6);
    CHECK(steps[0].sentence_end);
    CHECK_FALSE(steps[0].last_in_plan);
    CHECK(steps[1].kind == Kind::Piece);
    CHECK(steps[1].text == L"Next one.");
    CHECK(steps[1].src_offset == 34);
    CHECK(steps[1].src_length == 9);
    CHECK(steps[1].bookmarks.empty());
    CHECK(steps[1].last_in_plan);
    const SourceRange world = source_range(steps[0], 6, 6);   // a word of the second fragment: its own place
    CHECK(world.offset == 27); CHECK(world.length == 6);
    const SourceRange hello = source_range(steps[0], 0, 5);
    CHECK(hello.offset == 0); CHECK(hello.length == 5);
}

TEST_CASE("build_steps: a change of rate or volume starts a new piece") {
    // This is <rate speed="5">fast</rate> text.
    const auto steps = build_steps({text_item(L"This is ", 0), text_item(L"fast", 24, 5), text_item(L"text.", 36)});
    REQUIRE(steps.size() == 3);
    CHECK(steps[0].text == L"This is"); CHECK(steps[0].rate_adj == 0); CHECK_FALSE(steps[0].sentence_end);
    CHECK(steps[1].text == L"fast"); CHECK(steps[1].rate_adj == 5); CHECK_FALSE(steps[1].sentence_end);
    CHECK(steps[1].src_offset == 24); CHECK(steps[1].src_length == 4);
    CHECK(steps[2].text == L"text."); CHECK(steps[2].src_offset == 36); CHECK(steps[2].sentence_end); CHECK(steps[2].last_in_plan);
    const auto loud = build_steps({text_item(L"Quiet ", 0, 0, 40), text_item(L"loud.", 30)});
    REQUIRE(loud.size() == 2);
    CHECK(loud[0].volume == 40); CHECK(loud[1].volume == 100);
    CHECK_FALSE(loud[0].sentence_end);
    const auto ended = build_steps({text_item(L"Done. ", 0), text_item(L"Next.", 20, 3)});   // that run ended a sentence
    REQUIRE(ended.size() == 2);
    CHECK(ended[0].sentence_end);
    const auto line = build_steps({text_item(L"First line\n", 0), text_item(L"Second.", 20, 3)});   // so did this one
    REQUIRE(line.size() == 2);
    CHECK(line[0].sentence_end);
    const auto abbr = build_steps({text_item(L"Ask Dr. ", 0), text_item(L"Smith.", 20, 3)});   // "Dr." ends nothing
    REQUIRE(abbr.size() == 2);
    CHECK_FALSE(abbr[0].sentence_end);
    // "a.m." and "etc." end a sentence before a capital only: the text after the break decides, as unbroken.
    const auto am = build_steps({text_item(L"We met at 10 a.m. ", 0), text_item(L"Then we left.", 30, 3)});
    REQUIRE(am.size() == 2);
    CHECK(am[0].sentence_end);
    const auto am_mid = build_steps({text_item(L"We met at 10 a.m. ", 0), text_item(L"sharp.", 30, 3)});
    REQUIRE(am_mid.size() == 2);
    CHECK_FALSE(am_mid[0].sentence_end);
}

TEST_CASE("build_steps: a silence breaks the run and is a step of its own") {
    const auto steps = build_steps({text_item(L"One.", 0), silence_item(300), text_item(L"Two.", 30)});
    REQUIRE(steps.size() == 3);
    CHECK(steps[0].kind == Kind::Piece); CHECK(steps[0].text == L"One."); CHECK_FALSE(steps[0].last_in_plan);
    CHECK(steps[1].kind == Kind::Silence); CHECK(steps[1].silence_ms == 300);
    CHECK(steps[2].kind == Kind::Piece); CHECK(steps[2].text == L"Two."); CHECK(steps[2].src_offset == 30);
    CHECK(steps[2].last_in_plan);
    const auto silences = build_steps({silence_item(100), silence_item(200)});   // no text: silences only
    REQUIRE(silences.size() == 2);
    CHECK(silences[0].kind == Kind::Silence); CHECK(silences[1].silence_ms == 200);
}

TEST_CASE("build_steps: a spelled-out fragment is a piece of its own") {
    // Press <spell>ab</spell> now.
    const auto steps = build_steps({text_item(L"Press ", 0), spell_item(L"a, b", 13, 2), text_item(L"now.", 24)});
    REQUIRE(steps.size() == 3);
    CHECK(steps[0].text == L"Press"); CHECK_FALSE(steps[0].spell_out); CHECK_FALSE(steps[0].sentence_end);
    // A spelled-out piece ends no sentence: no pause after it, the text after it carries its own sentence end.
    CHECK(steps[1].text == L"a, b"); CHECK(steps[1].spell_out); CHECK_FALSE(steps[1].sentence_end);
    CHECK(steps[1].src_offset == 13); CHECK(steps[1].src_length == 2);
    CHECK_FALSE(steps[1].last_in_plan);
    CHECK(steps[2].text == L"now."); CHECK(steps[2].src_offset == 24); CHECK_FALSE(steps[2].spell_out);
    CHECK(steps[2].last_in_plan);
}

TEST_CASE("build_steps: a bookmark after all the text ends the last piece") {
    const auto steps = build_steps({text_item(L"Hello there. ", 0), bookmark_item(L"end")});
    REQUIRE(steps.size() == 1);
    REQUIRE(steps[0].bookmarks.size() == 1);
    CHECK(steps[0].bookmarks[0].name == L"end");
    CHECK(steps[0].bookmarks[0].char_offset == steps[0].text.length());
    const auto tight = build_steps({text_item(L"Hi.", 0), bookmark_item(L"end")});
    REQUIRE(tight.size() == 1);
    REQUIRE(tight[0].bookmarks.size() == 1);
    CHECK(tight[0].bookmarks[0].char_offset == tight[0].text.length());
}

TEST_CASE("build_steps: a plan of bookmarks alone has no steps") {
    CHECK(build_steps({bookmark_item(L"1"), bookmark_item(L"2")}).empty());
    CHECK(build_steps({}).empty());
    CHECK(build_steps({text_item(L"   ", 0), bookmark_item(L"1"), text_item(L"\n", 9)}).empty());
}

TEST_CASE("build_steps: a long run is cut into pieces that do not end sentences") {
    std::wstring longer;
    for (int i = 0; i < 12; ++i) longer += L"this clause has some words in it, ";
    const ULONG tail_offset = static_cast<ULONG>(longer.size()) + 20;
    const auto steps = build_steps({text_item(longer.c_str(), 0), bookmark_item(L"m"), text_item(L"and it ends here.", tail_offset)}, 100);
    REQUIRE(steps.size() >= 4);
    for (size_t i = 0; i + 1 < steps.size(); ++i) {
        CHECK_FALSE(steps[i].sentence_end);
        CHECK(steps[i].text.back() == L',');
        CHECK_FALSE(steps[i].last_in_plan);
    }
    CHECK(steps.back().sentence_end);
    CHECK(steps.back().last_in_plan);
    size_t marks = 0;
    for (const SpeakStep& s : steps) marks += s.bookmarks.size();
    CHECK(marks == 1);
}

TEST_CASE("build_steps: fragments that meet without whitespace get a space, words map to their own fragment") {
    // This is <emph>very</emph> important.   ->  "This is ", "very", "important." (SAPI dropped the space at 25)
    const auto steps = build_steps({text_item(L"This is ", 0), text_item(L"very", 14), text_item(L"important.", 26)});
    REQUIRE(steps.size() == 1);
    CHECK(steps[0].text == L"This is very important.");
    CHECK(steps[0].src_offset == 0); CHECK(steps[0].src_length == 36);
    const SourceRange very = source_range(steps[0], 8, 4);
    CHECK(very.offset == 14); CHECK(very.length == 4);
    const SourceRange important = source_range(steps[0], 13, 10);
    CHECK(important.offset == 26); CHECK(important.length == 10);
    // no space before punctuation that belongs to the word in front of it
    const auto comma = build_steps({text_item(L"It is ", 0), text_item(L"very", 12), text_item(L", really.", 23)});
    REQUIRE(comma.size() == 1);
    CHECK(comma[0].text == L"It is very, really.");
    // a bookmark between them stays before the space
    const auto marked = build_steps({text_item(L"One", 0), bookmark_item(L"b"), text_item(L"two.", 24)});
    REQUIRE(marked.size() == 1);
    CHECK(marked[0].text == L"One two.");
    REQUIRE(marked[0].bookmarks.size() == 1);
    CHECK(marked[0].bookmarks[0].char_offset == 3);
}

TEST_CASE("build_steps: bookmarks between pieces, before the text and around silences") {
    // in the whitespace between two pieces: the start of the next one
    const auto gap = build_steps({text_item(L"One.   ", 0), bookmark_item(L"g"), text_item(L"Two.", 30)});
    REQUIRE(gap.size() == 2);
    CHECK(gap[0].bookmarks.empty());
    REQUIRE(gap[1].bookmarks.size() == 1);
    CHECK(gap[1].bookmarks[0].char_offset == 0);
    // before any text: the first piece at 0
    const auto first = build_steps({bookmark_item(L"s"), text_item(L"  Hello.", 20)});
    REQUIRE(first.size() == 1);
    REQUIRE(first[0].bookmarks.size() == 1);
    CHECK(first[0].bookmarks[0].char_offset == 0);
    // a run without pieces: the next step, here a silence (before it), so it still fires at offset 0
    const auto lead = build_steps({bookmark_item(L"a"), silence_item(300), text_item(L"Hi.", 40)});
    REQUIRE(lead.size() == 2);
    REQUIRE(lead[0].kind == Kind::Silence);
    REQUIRE(lead[0].bookmarks.size() == 1);
    CHECK(lead[0].bookmarks[0].name == L"a");
    CHECK(lead[0].bookmarks[0].char_offset == 0);
    CHECK(lead[1].bookmarks.empty());
    // between two silences: before the second one
    const auto between = build_steps({text_item(L"One.", 0), silence_item(100), bookmark_item(L"b"), silence_item(200), text_item(L"Two.", 60)});
    REQUIRE(between.size() == 4);
    CHECK(between[1].bookmarks.empty());
    REQUIRE(between[2].bookmarks.size() == 1);
    CHECK(between[2].bookmarks[0].char_offset == 0);
    // a bookmark before a silence stays with the piece in front of it, at its end
    const auto before = build_steps({text_item(L"One. ", 0), bookmark_item(L"e"), silence_item(100), text_item(L"Two.", 60)});
    REQUIRE(before.size() == 3);
    REQUIRE(before[0].bookmarks.size() == 1);
    CHECK(before[0].bookmarks[0].char_offset == 4);
    // a run without pieces before a spelled-out piece: that piece at 0
    const auto spell = build_steps({text_item(L"One.", 0), silence_item(100), bookmark_item(L"x"), spell_item(L"a, b", 50, 2)});
    REQUIRE(spell.size() == 3);
    REQUIRE(spell[2].bookmarks.size() == 1);
    CHECK(spell[2].bookmarks[0].char_offset == 0);
    // no step after it: the end of the last step, after a silence
    const auto tail = build_steps({text_item(L"Hi.", 0), silence_item(500), bookmark_item(L"z")});
    REQUIRE(tail.size() == 2);
    REQUIRE(tail[1].bookmarks.size() == 1);
    CHECK(tail[1].bookmarks[0].char_offset == 500);
    // several bookmarks keep their order
    const auto order = build_steps({bookmark_item(L"1"), silence_item(100), bookmark_item(L"2"), text_item(L"Go.", 40), bookmark_item(L"3")});
    REQUIRE(order.size() == 2);
    REQUIRE(order[0].bookmarks.size() == 1);
    CHECK(order[0].bookmarks[0].name == L"1");
    REQUIRE(order[1].bookmarks.size() == 2);
    CHECK(order[1].bookmarks[0].name == L"2"); CHECK(order[1].bookmarks[0].char_offset == 0);
    CHECK(order[1].bookmarks[1].name == L"3"); CHECK(order[1].bookmarks[1].char_offset == 3);
}

// What the pieces say, as the engine works it out (spec 3.4a): a symbol run longer than a piece is cut hard by the
// splitter, and the pieces cut from it keep three symbols in all, not three each ('=' weighs 4, an emoji 8: 50 '=' or
// 25 emoji fill a piece of 200). A cut at a space ends the run as the space does.
TEST_CASE("spoken_texts: a symbol run cut into pieces keeps three symbols in all") {
    const std::wstring equals(80, L'=');
    const auto steps = build_steps({text_item(equals.c_str(), 0)}, 200);
    REQUIRE(steps.size() == 2);
    CHECK(steps[1].src_offset == steps[0].src_offset + steps[0].src_length);   // a hard cut: the second goes on from the first
    TextRules runs_only;   // the symbol-run rule alone: since 1.6 (3.4d) a repeated symbol is said once before it
    runs_only.symbol_repeats = false;
    const auto said = spoken_texts(steps, runs_only, true);
    REQUIRE(said.size() == 2);
    CHECK(said[0] == L"===");
    CHECK(said[1].empty());   // all of it the same run: silent
    std::wstring laughing = L"lol ";
    for (int i = 0; i < 100; ++i) laughing += L"\U0001F602";
    laughing += L" ok";
    const auto emoji = build_steps({text_item(laughing.c_str(), 0)}, 200);
    REQUIRE(emoji.size() == 6);   // "lol", four pieces of 25 emoji, "ok"
    const auto emoji_said = spoken_texts(emoji, runs_only, true);
    REQUIRE(emoji_said.size() == 6);
    CHECK(emoji_said[0] == L"lol");
    CHECK(emoji_said[1] == L"\U0001F602\U0001F602\U0001F602");
    CHECK(emoji_said[2].empty());
    CHECK(emoji_said[3].empty());
    CHECK(emoji_said[4].empty());
    CHECK(emoji_said[5] == L"ok");
    // Two runs a space apart, cut at that space: each keeps its own three.
    const std::wstring two = std::wstring(40, L'=') + L" " + std::wstring(40, L'=');
    const auto spaced = build_steps({text_item(two.c_str(), 0)}, 200);
    REQUIRE(spaced.size() == 2);
    const auto spaced_said = spoken_texts(spaced, runs_only, true);
    CHECK(spaced_said[0] == L"===");
    CHECK(spaced_said[1] == L"===");
    // The defaults (3.4d first): the same runs are said once in all, the carried repeat crossing every hard cut.
    CHECK(spoken_texts(steps, TextRules{}, true) == std::vector<std::wstring>{L"=", L""});
    CHECK(spoken_texts(emoji, TextRules{}, true) == std::vector<std::wstring>{L"lol", L"\U0001F602", L"", L"", L"", L"ok"});
    CHECK(spoken_texts(spaced, TextRules{}, true) == std::vector<std::wstring>{L"=", L"="});
    // The rule off, or a silence between: nothing goes on.
    TextRules off = runs_only;
    off.symbols = false;
    CHECK(spoken_texts(steps, off, true)[1] == std::wstring(30, L'='));
    const auto broken = build_steps({text_item(L"!!!!", 0), silence_item(100), text_item(L"!!!!", 4)}, 200);
    REQUIRE(broken.size() == 3);
    const auto broken_said = spoken_texts(broken, TextRules{}, true);
    CHECK(broken_said[0] == L"!!!");
    CHECK(broken_said[1].empty());   // the silence says nothing
    CHECK(broken_said[2] == L"!!!");
}

// The 1.2 rules go on across the same hard cuts (spec 3.4a): a run of one letter longer than a piece keeps three letters
// in all, and a word cut in two by the splitter is skipped in both of its pieces ('a' weighs 1: 200 fill a piece).
// A CJK sentence end needs no space after it, so the next sentence starts where the last one ended: that is no hard
// cut, and the symbol run of the first ("？！」") must not eat the opening bracket of the second.
TEST_CASE("spoken_texts: a sentence that starts right after a CJK sentence end starts a new symbol run") {
    const auto steps = build_steps({text_item(L"「本当？！」「うん」", 0)}, 200);
    REQUIRE(steps.size() == 2);
    CHECK(steps[0].sentence_end);
    CHECK(steps[1].src_offset == steps[0].src_offset + steps[0].src_length);
    TextRules runs_only;
    runs_only.symbol_repeats = false;
    const auto said = spoken_texts(steps, runs_only, false);
    REQUIRE(said.size() == 2);
    CHECK(said[1] == L"「うん」");
}

TEST_CASE("spoken_texts: a letter run and a long word cut into pieces go on from piece to piece") {
    const std::wstring letters(300, L'a');
    const auto steps = build_steps({text_item(letters.c_str(), 0)}, 200);
    REQUIRE(steps.size() == 2);
    CHECK(steps[1].src_offset == steps[0].src_offset + steps[0].src_length);
    const auto said = spoken_texts(steps, TextRules{}, true);
    REQUIRE(said.size() == 2);
    CHECK(said[0] == L"aaa");   // the long-word rule sees what the letter rule left: three letters
    CHECK(said[1].empty());
    // 210 letters, none repeated (the letter rule leaves it to the long-word rule): the 10 after the cut are within the
    // limit on their own and go only because the word goes on from the piece before (review fix, Task 14 m4).
    std::wstring token;
    for (int i = 0; i < 210; ++i) token += i % 2 ? L'y' : L'x';
    const std::wstring ok_token = L"ok " + token + L" done";
    const auto cut = build_steps({text_item(ok_token.c_str(), 0)}, 200);
    REQUIRE(cut.size() == 3);   // "ok" (cut at the space), 200 letters, then 10 letters and " done" (a hard cut)
    CHECK(cut[2].src_offset == cut[1].src_offset + cut[1].src_length);
    CHECK(cut[2].text == token.substr(200) + L" done");
    const auto cut_said = spoken_texts(cut, TextRules{}, true);
    REQUIRE(cut_said.size() == 3);
    CHECK(cut_said[0] == L"ok");
    CHECK(cut_said[1].empty());
    CHECK(cut_said[2] == L" done");   // its last 10 letters go too; the space after them stays ("ok" + " done")
    TextRules words_only;
    words_only.repeated_letters = false;
    const std::wstring ok_letters = L"ok " + letters;
    const auto long_word = build_steps({text_item(ok_letters.c_str(), 0)}, 200);
    REQUIRE(long_word.size() == 3);
    const auto long_said = spoken_texts(long_word, words_only, true);
    CHECK(long_said[0] == L"ok");   // a 300-letter word: skipped in both pieces
    CHECK(long_said[1].empty());
    CHECK(long_said[2].empty());
    const std::wstring ok_210 = L"ok " + std::wstring(210, L'a') + L" ok";
    const auto tail = build_steps({text_item(ok_210.c_str(), 0)}, 200);
    REQUIRE(tail.size() == 3);
    const auto tail_said = spoken_texts(tail, words_only, true);
    CHECK(tail_said[2] == L" ok");   // ten a's after the cut: skipped only through the carry
    // A silence between: each run starts afresh.
    const auto broken = build_steps({text_item(L"aaaa", 0), silence_item(100), text_item(L"aaaa", 4)}, 200);
    REQUIRE(broken.size() == 3);
    const auto broken_said = spoken_texts(broken, TextRules{}, true);
    CHECK(broken_said[0] == L"aaa");
    CHECK(broken_said[2] == L"aaa");
    const auto halves = build_steps({text_item(L"abcdefghijklmno", 0), silence_item(100), text_item(L"pqrstuvwxyzabcd", 15)}, 200);
    REQUIRE(halves.size() == 3);
    const auto halves_said = spoken_texts(halves, TextRules{}, true);
    CHECK(halves_said[0] == L"abcdefghijklmno");   // 15 and 15: no word of 30
    CHECK(halves_said[2] == L"pqrstuvwxyzabcd");
}

// Kokoro's English G2P reads "a" before a comma or at the end as the article ("uh") and takes a currency sign as the
// unit of every number after it.
TEST_CASE("spoken_texts: a spelled-out piece says the letter A and currency signs, for an English voice") {
    const auto say = [](const wchar_t* text, bool english) {
        SPVTEXTFRAG f = frag(SPVA_SpellOut, text, 0);
        return spoken_texts(build_steps(plan_fragments(&f)), TextRules{}, english).at(0);
    };
    CHECK(say(L"a", true) == L"a.");
    CHECK(say(L"cAt", true) == L"c, A., t");
    CHECK(say(L"$5\u20AC", true) == L"dollar, 5, euro");
    CHECK(say(L",a,", true) == L"comma, a., comma");
    CHECK(say(L"cat$", false) == L"c, a, t, $");
    CHECK(spoken_texts(build_steps({text_item(L"a", 0)}), TextRules{}, true).at(0) == L"a");   // not spelled out
}

// The voices say nothing at all for most punctuation marks that stand alone (kokoro_test asks the G2P which).
TEST_CASE("spoken_texts: a spelled-out piece names the punctuation marks its voice is silent for") {
    const auto say = [](const std::wstring& text, const char* language, const TextRules& rules = {}, const BiasDictionary* bias = nullptr) {
        SPVTEXTFRAG f = frag(SPVA_SpellOut, text.c_str(), 0);
        std::wstring all;   // the parts of a long one, one after the other
        for (const std::wstring& part : spoken_texts(build_steps(plan_fragments(&f)), rules, language[0] == 'e' && language[1] == 'n', bias, language))
            all.append(all.empty() ? L"" : L", ").append(part);
        return all;
    };
    CHECK(say(L"v1.1.4", "en-US") == L"v, 1, dot, 1, dot, 4");
    CHECK(say(L"C:\\a_b", "en-GB") == L"C, colon, backslash, a., underscore, b");
    CHECK(say(L", ,,", "en-US") == L"comma, comma, comma");                              // the separator's own characters
    CHECK(say(L"x+y=z*2/3&4@%", "en-US") == L"x, +, y, =, z, *, 2, /, 3, &, 4, @, %");   // these it says itself
    CHECK(say(L"a.b", "es-ES") == L"a, punto, b");
    CHECK(say(L"a#b/c", "es-ES") == L"a, #, b, /, c");
    CHECK(say(L"a#b/c", "fr-FR") == L"a, symbole di\u00e8se, b, slash, c");
    CHECK(say(L"?", "it-IT") == L"punto interrogativo");
    CHECK(say(L"_", "pt-BR") == L"tra\u00e7o baixo");
    CHECK(say(L",", "hi-IN") == L"\u0915\u0949\u092e\u093e");
    CHECK(say(L"a.b", "xx") == L"a, ., b");                                              // a language without names
    // The rules before it leave a lone mark as it is, and a replacement of the user's wins.
    const std::wstring marks = L".,;:?!()[]{}-_#\"'\\<>~^|`";
    BiasDictionary common;
    std::string error;
    REQUIRE_MESSAGE(load_bias_file(TEST_REPO_ROOT L"\\data\\bias\\common.json", common, &error), error);
    CHECK(say(marks, "en-US", {}, &common) ==
          L"dot, comma, semicolon, colon, question mark, exclamation mark, open parenthesis, close parenthesis, open bracket, "
          L"close bracket, open brace, close brace, hyphen, underscore, hash, quote, apostrophe, backslash, less than, "
          L"greater than, tilde, caret, vertical bar, backtick");
    TextRules own;
    own.replacements = {{L"#", L"number sign", false}};
    CHECK(say(L"#1.", "en-US", own) == L"number sign, 1, dot");
    // Text that is not spelled out stays as it is.
    for (const wchar_t* text : {L".", L"#", L"a, ., b", L"Wait - what?"})
        CHECK(spoken_texts(build_steps({text_item(text, 0)}), TextRules{}, true, nullptr, "en-US").at(0) == text);
}

TEST_CASE("build_steps: the early cut applies to a Speak's first piece only") {
    const std::wstring a = L"When the download has finished, open the folder and run the installer.";   // 70; cut at 31
    const std::wstring text = a + L" " + a;
    const auto steps = build_steps({text_item(text.c_str(), 0)}, 200, 60, 20);
    REQUIRE(steps.size() == 3);
    CHECK(steps[0].text == L"When the download has finished,"); CHECK_FALSE(steps[0].sentence_end);
    CHECK(steps[0].src_offset == 0); CHECK(steps[0].src_length == 31); CHECK_FALSE(steps[0].last_in_plan);
    CHECK(steps[1].text == L"open the folder and run the installer."); CHECK(steps[1].sentence_end);
    CHECK(steps[1].src_offset == 32); CHECK(steps[1].src_length == 38);
    CHECK(steps[2].text == a); CHECK(steps[2].sentence_end); CHECK(steps[2].last_in_plan);   // the second sentence stays whole
    CHECK(steps[2].src_offset == 71);
    const auto whole = build_steps({text_item(text.c_str(), 0)}, 200, 0, 20);                 // QuickStart off
    REQUIRE(whole.size() == 2); CHECK(whole[0].text == a); CHECK(whole[0].sentence_end);
    CHECK(build_steps({text_item(text.c_str(), 0)}, 200).size() == 2);                        // the default is off
}

TEST_CASE("build_steps: the early cut and what comes before the first text") {
    const std::wstring a = L"When the download has finished, open the folder and run the installer.";
    // A silence is no piece: the text after it is still the first piece.
    const auto after_silence = build_steps({silence_item(200), text_item(a.c_str(), 0)}, 200, 60, 20);
    REQUIRE(after_silence.size() == 3);
    CHECK(after_silence[0].kind == Kind::Silence); CHECK(after_silence[1].text == L"When the download has finished,");
    // A spell-out piece is a piece: the text after it is not cut.
    const auto after_spell = build_steps({spell_item(L"a, b", 0, 2), text_item(a.c_str(), 10)}, 200, 60, 20);
    REQUIRE(after_spell.size() == 2);
    CHECK(after_spell[1].text == a);
    // The last piece of a run that more follows keeps its rule: a cut run's second part ends no sentence when the
    // run did not.
    const std::wstring open = L"When the download has finished, open the folder and run the installer and then";
    const auto run = build_steps({text_item(open.c_str(), 0), spell_item(L"x", 100, 1)}, 200, 60, 20);
    REQUIRE(run.size() == 3);
    CHECK_FALSE(run[0].sentence_end); CHECK_FALSE(run[1].sentence_end);
}

TEST_CASE("build_steps: bookmarks around the early cut") {
    // "When the download has finished," <bookmark a> "open the folder and run the installer." <bookmark b>
    const auto steps = build_steps({text_item(L"When the download has finished,", 0), bookmark_item(L"a"),
                                    text_item(L"open the folder and run the installer.", 50), bookmark_item(L"b")}, 200, 60, 20);
    REQUIRE(steps.size() == 2);
    CHECK(steps[0].text == L"When the download has finished,");
    REQUIRE(steps[0].bookmarks.size() == 1);
    CHECK(steps[0].bookmarks[0].name == L"a"); CHECK(steps[0].bookmarks[0].char_offset == 31);   // at the cut: the end of the first part
    CHECK(steps[1].src_offset == 50);
    REQUIRE(steps[1].bookmarks.size() == 1);
    CHECK(steps[1].bookmarks[0].name == L"b"); CHECK(steps[1].bookmarks[0].char_offset == steps[1].text.size());
}

TEST_CASE("build_steps: the early cut of a Speak whose only piece it is") {
    // 70 characters, cut after "finished," (31): the first part has no pause after it, the second ends the Speak.
    const auto steps = build_steps({text_item(L"When the download has finished, open the folder and run the installer.", 100)}, 200, 60, 20);
    REQUIRE(steps.size() == 2);
    CHECK(steps[0].text == L"When the download has finished,");
    CHECK(steps[0].src_offset == 100); CHECK(steps[0].src_length == 31);
    CHECK_FALSE(steps[0].sentence_end); CHECK_FALSE(steps[0].last_in_plan);
    CHECK(steps[1].text == L"open the folder and run the installer.");
    CHECK(steps[1].src_offset == 132); CHECK(steps[1].src_length == 38);
    CHECK(steps[1].sentence_end); CHECK(steps[1].last_in_plan);
}

TEST_CASE("build_steps: a first sentence over 200 is cut by the splitter, then its first part early") {
    // 206 of weight: the splitter cuts after "installer," (70), within the budget; that part (70 > 60) is cut early
    // after "finished," (31). Neither of the first two ends the sentence: no pause inside it.
    const std::wstring text = L"When the download has finished, open the folder and run the installer, then wait for the window "
                              L"that asks where the voice should go and choose the folder you want before you press the "
                              L"button that says next.";
    const auto steps = build_steps({text_item(text.c_str(), 0)}, 200, 60, 20);
    REQUIRE(steps.size() == 3);
    CHECK(steps[0].text == L"When the download has finished,");
    CHECK(steps[0].src_offset == 0); CHECK(steps[0].src_length == 31);
    CHECK_FALSE(steps[0].sentence_end); CHECK_FALSE(steps[0].last_in_plan);
    CHECK(steps[1].text == L"open the folder and run the installer,");
    CHECK(steps[1].src_offset == 32); CHECK(steps[1].src_length == 38);
    CHECK_FALSE(steps[1].sentence_end); CHECK_FALSE(steps[1].last_in_plan);
    CHECK(steps[2].src_offset == 71); CHECK(steps[2].src_length == 135);
    CHECK(steps[2].text.starts_with(L"then wait")); CHECK(steps[2].text.ends_with(L"says next."));
    CHECK(steps[2].sentence_end); CHECK(steps[2].last_in_plan);
}

// Pieces for plan_sentence_skip: sentence_end, and whether the piece is passed over already (skipped or silent).
static SkipPiece sp(bool sentence_end, bool passed_over = false) { return {sentence_end, passed_over}; }

TEST_CASE("plan_sentence_skip: a sentence is its pieces up to the one that ends it") {
    // A1 (the early cut's first part), A2, B, C
    const std::vector<SkipPiece> p = {sp(false), sp(true), sp(true), sp(true)};
    const SkipPlan during_a1 = plan_sentence_skip(p, 1, true, 1);           // the rest of A goes with A1
    CHECK(during_a1.drop == std::vector<size_t>{1}); CHECK(during_a1.skipped == 1);
    const SkipPlan two_during_a1 = plan_sentence_skip(p, 1, true, 2);
    CHECK(two_during_a1.drop == std::vector<size_t>{1, 2}); CHECK(two_during_a1.skipped == 2);
    const SkipPlan during_a2 = plan_sentence_skip(p, 2, true, 1);           // as before 1.5: resume at B
    CHECK(during_a2.drop.empty()); CHECK(during_a2.skipped == 1);
    const SkipPlan three_during_b = plan_sentence_skip(p, 3, true, 3);      // the text runs out: 2
    CHECK(three_during_b.drop == std::vector<size_t>{3}); CHECK(three_during_b.skipped == 2);
    const SkipPlan before_any = plan_sentence_skip(p, 0, false, 1);         // a silence before the first piece
    CHECK(before_any.drop == std::vector<size_t>{0, 1}); CHECK(before_any.skipped == 1);
    const SkipPlan at_end = plan_sentence_skip(p, 4, false, 2);             // after the last piece
    CHECK(at_end.drop.empty()); CHECK(at_end.skipped == 0);
    const SkipPlan pieces_uncut = plan_sentence_skip({sp(true), sp(true), sp(true)}, 1, true, 2);   // one piece each
    CHECK(pieces_uncut.drop == std::vector<size_t>{1}); CHECK(pieces_uncut.skipped == 2);
}

TEST_CASE("plan_sentence_skip: spell-out, silent and skipped pieces") {
    // X, a spell-out S (never a sentence end), B, C: S goes with the sentence after it
    const std::vector<SkipPiece> p = {sp(true), sp(false), sp(true), sp(true)};
    const SkipPlan one = plan_sentence_skip(p, 1, true, 1);
    CHECK(one.drop.empty()); CHECK(one.skipped == 1);
    const SkipPlan two = plan_sentence_skip(p, 1, true, 2);
    CHECK(two.drop == std::vector<size_t>{1, 2}); CHECK(two.skipped == 2);
    const SkipPlan during_s = plan_sentence_skip(p, 2, true, 1);            // B goes with S
    CHECK(during_s.drop == std::vector<size_t>{2}); CHECK(during_s.skipped == 1);
    // A silent piece never counts on its own, but its sentence end closes the sentence it ends.
    const std::vector<SkipPiece> q = {sp(true), sp(false), sp(true, true), sp(true)};
    const SkipPlan closes = plan_sentence_skip(q, 1, true, 2);
    CHECK(closes.drop == std::vector<size_t>{1}); CHECK(closes.skipped == 2);   // B1 and the silent B2: one sentence
    const std::vector<SkipPiece> r = {sp(true), sp(true, true), sp(true)};
    const SkipPlan alone = plan_sentence_skip(r, 1, true, 2);               // a sentence of a silent piece alone: no count
    CHECK(alone.drop == std::vector<size_t>{2}); CHECK(alone.skipped == 2);
    // A piece an earlier skip dropped is passed over: it goes with its sentence but is not dropped again.
    const std::vector<SkipPiece> s = {sp(false), sp(true, true), sp(true), sp(true)};
    const SkipPlan after_earlier = plan_sentence_skip(s, 1, true, 1);
    CHECK(after_earlier.drop.empty()); CHECK(after_earlier.skipped == 1);   // resumes at the third piece
    const SkipPlan two_after = plan_sentence_skip(s, 1, true, 2);
    CHECK(two_after.drop == std::vector<size_t>{2}); CHECK(two_after.skipped == 2);
}

TEST_CASE("build_steps: the splitter's cuts away from a clause mark are joins, whatever cuts the first part further") {
    const auto words = [](std::initializer_list<int> before_and) {   // words of 6 with their space, "and" after each count
        std::wstring text;
        for (const int n : before_and) {
            for (int i = 0; i < n; ++i) text += L"river ";
            text += L"and ";
        }
        return text + L"river river.";
    };
    size_t cut_further = 0;
    for (const std::wstring& text : {words({70}), words({5, 21, 60}), words({5, 21, 6, 27, 60}), L"First, " + words({60})}) {
        const size_t uncut = build_steps({text_item(text.c_str(), 0)}).size();
        for (const int level : {0, 1, 2}) {
            CAPTURE(text); CAPTURE(level);
            const auto steps = build_steps({text_item(text.c_str(), 0)}, 200, quick_start_cut(level, "en-US"));
            REQUIRE(steps.size() >= 3);
            cut_further += steps.size() > uncut;
            for (size_t i = 0; i < steps.size(); ++i) {
                CAPTURE(i);
                const bool joins_next = i + 1 < steps.size() && steps[i].text.back() != L',';
                const bool joins_prev = i > 0 && steps[i - 1].text.back() != L',';
                CHECK(((steps[i].synth_flags & proto::kSynthJoinNext) != 0) == joins_next);
                CHECK(((steps[i].synth_flags & proto::kSynthJoinPrev) != 0) == joins_prev);
            }
        }
    }
    CHECK(cut_further >= 6);
    // The end of a sentence and a break of the run are no joins.
    const std::wstring two = words({40}) + L" Then stop.";
    const auto after = build_steps({text_item(two.c_str(), 0), text_item(L"More", 400, 5)});
    REQUIRE(after.size() == 4);
    CHECK(after[1].synth_flags == proto::kSynthJoinPrev);
    CHECK(after[2].synth_flags == 0);
    CHECK(after[3].synth_flags == 0);
}

TEST_CASE("build_steps with QuickStart: short, then longer parts of one sentence, offsets kept, joins flagged") {
    const std::wstring text = L"The old lighthouse keeper climbed the narrow spiral staircase every evening at dusk to light the great lamp "
                              L"that guided the fishing boats safely home through the rocky waters of the bay. Then he slept.";
    const auto steps = build_steps({text_item(text.c_str(), 10)}, 200, quick_start_cut(1, "en-US"));
    REQUIRE(steps.size() >= 3);
    CHECK(steps[0].text == L"The old lighthouse keeper");
    CHECK_FALSE(steps[0].sentence_end);
    CHECK(steps[0].synth_flags == proto::kSynthJoinNext);                       // a plain cut: the next part goes on from it
    CHECK((steps[1].synth_flags & proto::kSynthJoinPrev) != 0);
    CHECK(text_weight(steps[1].text) > text_weight(steps[0].text));            // growing
    std::wstring joined;
    size_t end = 10;
    for (const SpeakStep& s : steps) {
        CHECK(s.src_offset >= end);                                             // offsets rise, into the original text
        CHECK(text.substr(s.src_offset - 10, s.text.size()) == s.text);
        end = s.src_offset + s.src_length;
        joined += (joined.empty() ? L"" : L" ") + s.text;
    }
    CHECK(joined == text);
    CHECK(steps.back().text == L"Then he slept.");
    CHECK(steps.back().sentence_end);
    // A skip of one sentence from the first piece drops every part of the first sentence.
    std::vector<SkipPiece> view;
    for (const SpeakStep& s : steps) view.push_back({s.sentence_end, false});
    const SkipPlan skip = plan_sentence_skip(view, 0, false, 1);
    CHECK(skip.skipped == 1);
    CHECK(skip.drop.size() == steps.size() - 1);
    // Off: as build_steps without a cut.
    const auto off = build_steps({text_item(text.c_str(), 10)}, 200, quick_start_cut(0, "en-US"));
    const auto plain = build_steps({text_item(text.c_str(), 10)}, 200, 0, 20);
    REQUIRE(off.size() == plain.size());
    for (size_t i = 0; i < off.size(); ++i) CHECK(off[i].text == plain[i].text);
    // The voice's language reaches the sentence split at every level: "Sr." is a title for a Spanish voice.
    for (int level : {0, 1, 2}) {
        CHECK(build_steps({text_item(L"Hola. El Sr. Ruiz est\u00e1 aqu\u00ed.", 0)}, 200, quick_start_cut(level, "es-ES")).size() == 2);
        CHECK(build_steps({text_item(L"Ol\u00e1. O Sr. Silva est\u00e1 aqui.", 0)}, 200, quick_start_cut(level, "pt-BR")).size() == 2);
        CHECK(build_steps({text_item(L"Hello. It was John Smith Sr. Then he left.", 0)}, 200, quick_start_cut(level, "en-US")).size() == 3);
    }
    // A run broken by a rate change after "Sr.": for a Spanish voice the sentence goes on into the next run.
    const auto broken = build_steps({text_item(L"El Sr.", 0), text_item(L"Ruiz lleg\u00f3.", 7, 5)}, 200, quick_start_cut(0, "es-ES"));
    REQUIRE(broken.size() == 2);
    CHECK_FALSE(broken[0].sentence_end);
    const auto broken_en = build_steps({text_item(L"John Smith Sr.", 0), text_item(L"Then he left.", 15, 5)}, 200, quick_start_cut(0, "en-US"));
    REQUIRE(broken_en.size() == 2);
    CHECK(broken_en[0].sentence_end);
    // A cut after a clause mark keeps the usual silence (no join flags).
    const auto clause = build_steps({text_item(L"When the download has finished, open the folder and run the installer.", 0)}, 200,
                                    quick_start_cut(1, "en-US"));
    REQUIRE(clause.size() == 2);
    CHECK(clause[0].text == L"When the download has finished,");
    CHECK(clause[0].synth_flags == 0);
    CHECK(clause[1].synth_flags == 0);
}
