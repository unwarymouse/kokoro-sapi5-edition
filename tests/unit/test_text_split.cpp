#include <windows.h>
#include <doctest.h>
#include <cwchar>
#include <cwctype>
#include <string>
#include "text_split.h"
#include "utf.h"

using namespace kokoro_sapi;

static std::vector<std::wstring> pieces_of(std::wstring_view text, size_t max_weight = 200) {
    std::vector<std::wstring> out;
    for (const TextSpan& s : split_sentences(text, max_weight)) out.emplace_back(text.substr(s.offset, s.length));
    return out;
}

TEST_CASE("plain sentences") {
    CHECK(pieces_of(L"Hello world. How are you? Fine!") == std::vector<std::wstring>{L"Hello world.", L"How are you?", L"Fine!"});
    const auto spans = split_sentences(L"  Hello world.  How are you?");
    REQUIRE(spans.size() == 2);
    CHECK(spans[0].offset == 2); CHECK(spans[0].length == 12);
    CHECK(spans[1].offset == 16); CHECK(spans[1].length == 12);
    CHECK(pieces_of(L"It costs 3.50 now. Done.").size() == 2);                         // no whitespace after the '.'
    CHECK(pieces_of(L"(It works.) Next.") == std::vector<std::wstring>{L"(It works.)", L"Next."});   // closing bracket
}

TEST_CASE("abbreviations and single letters do not end a sentence") {
    CHECK(pieces_of(L"Dr. Smith lives at 5 St. James St. in the U.S. today.").size() == 1);
    CHECK(pieces_of(L"La Sra. Ruiz y la Dra. Gil llegaron.").size() == 1);   // the titles of the other languages
    CHECK(pieces_of(L"Il Dott. Bianchi e il Sig. Rossi sono qui.").size() == 1);
    CHECK(pieces_of(L"Mme. Dubois est l\u00e0.").size() == 1);
    CHECK(pieces_of(L"See e.g. the manual. Then stop.").size() == 2);
    CHECK(pieces_of(L"Item No. 5 is here. Done.").size() == 2);
    CHECK(pieces_of(L"I didn't. She did.").size() == 2);                    // an apostrophe does not split a letter run
    CHECK(pieces_of(L"I didn\u2019t. She did.").size() == 2);               // nor does the typographic one
    CHECK(pieces_of(L"The book is John's. I borrowed it.").size() == 2);    // a possessive
    CHECK(pieces_of(L"It was the 1990s. Then it changed.").size() == 2);    // a word with a digit is no abbreviation
    CHECK(pieces_of(L"(See note B). Then stop.").size() == 2);              // the '.' follows a bracket, not a letter
    CHECK(pieces_of(L"\u7d42\u308f\u308a\u3002Dr. Smith came.") ==          // the word starts with the piece
          std::vector<std::wstring>{L"\u7d42\u308f\u308a\u3002", L"Dr. Smith came."});
    // A word cut at 64 characters back from its dot is no listed abbreviation; a single letter still is.
    CHECK(pieces_of(std::wstring(70, L'-') + L"Dr. Smith came.").size() == 2);
    CHECK(pieces_of(std::wstring(70, L'-') + L"a. then more.").size() == 1);
}

TEST_CASE("Sr. is a title in Spanish and Portuguese, an English suffix elsewhere") {
    const auto pieces = [](std::wstring_view text, std::string_view language) {
        std::vector<std::wstring> out;
        for (const TextSpan& s : split_sentences(text, 200, language)) out.emplace_back(text.substr(s.offset, s.length));
        return out;
    };
    // Spanish and Portuguese (any region, any case of the tag): "Sr." and its plurals stand before a name.
    CHECK(pieces(L"El Sr. Ruiz lleg\u00f3 tarde.", "es-ES").size() == 1);
    CHECK(pieces(L"Los Sres. Ruiz y Gil llegaron. Luego se fueron.", "es-ES").size() == 2);
    CHECK(pieces(L"O Sr. Silva e os Srs. Costa chegaram.", "pt-BR").size() == 1);
    CHECK(pieces(L"SR. RUIZ.", "ES").size() == 1);
    CHECK(pieces(L"El Sr. Ruiz lleg\u00f3.", "es_MX").size() == 1);
    // English (and no language, and the other languages): "Sr." after a name, a sentence end before a capital.
    for (std::string_view language : {"en-US", "en-GB", "", "fr-FR", "it-IT", "hi-IN"}) {
        CHECK(pieces(L"It was John Smith Sr. Then he left.", language) ==
              std::vector<std::wstring>{L"It was John Smith Sr.", L"Then he left."});
        CHECK(pieces(L"John Smith Sr. was there.", language).size() == 1);   // lower case after it: no sentence end
    }
    CHECK(pieces(L"El Sr. Ruiz lleg\u00f3.", "en-US").size() == 2);     // what an English voice hears in it
    // Spanish keeps the other rules: "Jr." is still a suffix, a plain word still ends a sentence.
    CHECK(pieces(L"Vino Juan Jr. Luego Ana.", "es-ES").size() == 2);
    CHECK(pieces(L"Vino el se\u00f1or. Luego Ana.", "es-ES").size() == 2);
    CHECK(pieces(L"Vino Sr. Luego.", "es").size() == 1);
    CHECK(pieces(L"Mi amigo Asr. Luego Ana.", "es-ES").size() == 2);   // only the whole word
}

TEST_CASE("a long stretch of abbreviation dots without whitespace is split in one pass") {
    // "a." before a CJK full stop, 30,000 times and no space: every dot read the word back to the piece's start
    // (12 s for these 90,000 characters before the fix).
    std::wstring text;
    for (int i = 0; i < 30000; ++i) text += L"a.\u3002";
    const ULONGLONG t0 = GetTickCount64();
    const auto spans = split_sentences(text, 200);
    const ULONGLONG ms = GetTickCount64() - t0;
    CHECK_FALSE(spans.empty());
    CHECK_MESSAGE(ms < 2000, "split_sentences took ", ms, " ms");
}

// The titles and abbreviations the bias research met (Task 16 fix round), in two kinds (confirmation review I-1). A title
// that stands before a name or a number ends no sentence. An abbreviation that stands after a word (a company, a street,
// a month, "etc.", "a.m.") ends one when whitespace and a capital letter follow, or an opening quote or bracket and a
// capital, so a term that reads it ("Corp." -> "corporation") ends its piece and keeps the full stop.
TEST_CASE("titles before a name end no sentence; abbreviations after a word end one before a capital") {
    CHECK(pieces_of(L"Sgt. Smith arrived.").size() == 1);
    CHECK(pieces_of(L"Sept. 5 is the day.").size() == 1);
    CHECK(pieces_of(L"Call Gov. Lee.").size() == 1);
    CHECK(pieces_of(L"The best. Then").size() == 2);                         // "best" is no title
    CHECK(pieces_of(L"Dr. Smith lives in the U.S. today. Mr. Jones too.").size() == 2);
    CHECK(pieces_of(L"He works for Acme Corp. Then he left.") == std::vector<std::wstring>{L"He works for Acme Corp.", L"Then he left."});
    CHECK(pieces_of(L"Acme Corp. is big").size() == 1);
    CHECK(pieces_of(L"Meet at 9 a.m. Then we go.") == std::vector<std::wstring>{L"Meet at 9 a.m.", L"Then we go."});
    CHECK(pieces_of(L"Meet at 9 A.M. Then we go. At 5 p.m. sharp.").size() == 3);
    CHECK(pieces_of(L"I saw Dr. Smith. Then") == std::vector<std::wstring>{L"I saw Dr. Smith.", L"Then"});
    CHECK(pieces_of(L"I met Jan. Then we left.").size() == 2);
    CHECK(pieces_of(L"apples, etc. Then more.").size() == 2);
    CHECK(pieces_of(L"etc. and more").size() == 1);
    CHECK(pieces_of(L"Acme Corp. \"Then\" he said. Acme Inc. (Then) more.").size() == 4);   // an opening quote or bracket, then a capital
    CHECK(pieces_of(L"I am. Then we go. I am. then").size() == 4);                         // "am" without its dots is a word
    for (const wchar_t* title : {L"Mr", L"Mrs", L"Ms", L"Dr", L"Prof", L"St", L"No", L"Sgt", L"Lt", L"Col", L"Capt", L"Cpt", L"Maj", L"Gen",
                                 L"Cpl", L"Pvt", L"Pfc", L"Cmdr", L"Cdr", L"Adm", L"Lcdr", L"Gov", L"Rep", L"Sen", L"Hon", L"Rev", L"Fr",
                                 L"Pres", L"Fig", L"Figs", L"Vol", L"Mt", L"Dept", L"Tel", L"Ext", L"Attn", L"Appt", L"Mfg", L"Mgmt", L"Mgr",
                                 L"Pkg", L"Govt", L"Intl", L"Assn", L"Est", L"Misc", L"Univ", L"Bldg", L"Hwy", L"Pkwy", L"Apt", L"Vs", L"SGT",
                                 L"sgt"}) {
        const std::wstring text = std::wstring(L"See ") + title + L". Smith now.";
        CHECK_MESSAGE(pieces_of(text).size() == 1, to_utf8(text));             // before a name: no sentence end
    }
    for (const wchar_t* abbreviation : {L"Corp", L"Bros", L"Co", L"Inc", L"Ltd", L"Rd", L"Ave", L"Blvd", L"Esq", L"Jr", L"Sr", L"etc",
                                        L"approx", L"Jan", L"Feb", L"Mar", L"Apr", L"Jun", L"Jul", L"Aug", L"Sep", L"Sept", L"Oct", L"Nov",
                                        L"Dec", L"a.m", L"p.m", L"CORP"}) {
        const std::wstring ends = std::wstring(L"See ") + abbreviation + L". Smith now.";
        CHECK_MESSAGE(pieces_of(ends).size() == 2, to_utf8(ends));             // before a capital: a sentence end
        const std::wstring goes_on = std::wstring(L"See ") + abbreviation + L". smith, 5 now.";
        CHECK_MESSAGE(pieces_of(goes_on).size() == 1, to_utf8(goes_on));       // before a lower-case word: none
    }
}

TEST_CASE("line breaks, ellipses, quotes and CJK terminators") {
    CHECK(pieces_of(L"Line one\nLine two\r\n\r\nLine three") == std::vector<std::wstring>{L"Line one", L"Line two", L"Line three"});
    CHECK(pieces_of(L"Wait\u2026 what? \"Really?\" Yes.") == std::vector<std::wstring>{L"Wait\u2026", L"what?", L"\"Really?\"", L"Yes."});
    CHECK(pieces_of(L"\u3053\u3093\u306b\u3061\u306f\u3002\u5143\u6c17\uff1f \u306f\u3044\u3002").size() == 3);
    CHECK(pieces_of(L"Wow!!! Really?!").size() == 2);
    // The Devanagari danda (and double danda) ends a Hindi sentence, when whitespace or the end follows.
    CHECK(pieces_of(L"\u0928\u092e\u0938\u094d\u0924\u0947\u0964 \u0906\u092a \u0915\u0948\u0938\u0947 \u0939\u0948\u0902?\u0965 \u0920\u0940\u0915\u0964") ==
          std::vector<std::wstring>{L"\u0928\u092e\u0938\u094d\u0924\u0947\u0964", L"\u0906\u092a \u0915\u0948\u0938\u0947 \u0939\u0948\u0902?\u0965", L"\u0920\u0940\u0915\u0964"});
    CHECK(pieces_of(L"\u0915\u0964\u0916").size() == 1);   // none without the whitespace
    CHECK(pieces_of(L"one  \ntwo  ") == std::vector<std::wstring>{L"one", L"two"});    // trailing whitespace trimmed
    CHECK(pieces_of(L"one\vtwo\fthree\u2028four\u2029five\x85six").size() == 6);       // the other line breaks
    CHECK(pieces_of(L"\u5143\u6c17\uff1f\uff01\u3088\u3057\uff01\u884c\u304f\u3002") ==
          std::vector<std::wstring>{L"\u5143\u6c17\uff1f\uff01", L"\u3088\u3057\uff01", L"\u884c\u304f\u3002"});
    CHECK(pieces_of(L"\u300e\u306f\u3044\u3002\u300f\u3068\u8a00\u3063\u305f\u3002") ==
          std::vector<std::wstring>{L"\u300e\u306f\u3044\u3002\u300f", L"\u3068\u8a00\u3063\u305f\u3002"});
    for (const wchar_t closer : {L'\u300d', L'\u300f', L'\u3011', L'\uff09', L'\u3009', L'\u300b', L'\uff63'}) {
        const auto parts = pieces_of(std::wstring(L"\u306f\u3044\u3002") + closer + L"\u3068\u3002");
        REQUIRE(parts.size() == 2);
        CHECK(parts[0].back() == closer);   // each CJK closing bracket stays with its sentence
    }
}

TEST_CASE("European closing quotes stay with their sentence") {
    using Pieces = std::vector<std::wstring>;
    CHECK(pieces_of(L"„Ja.“ Er ging.") == Pieces{L"„Ja.“", L"Er ging."});        // German
    CHECK(pieces_of(L"‚Ja.‘ Er ging.") == Pieces{L"‚Ja.‘", L"Er ging."});
    CHECK(pieces_of(L"»Ja.« Er ging.") == Pieces{L"»Ja.«", L"Er ging."});        // guillemets either way
    CHECK(pieces_of(L"«Oui.» Il partit.") == Pieces{L"«Oui.»", L"Il partit."});
}

TEST_CASE("no text, only whitespace, no terminator") {
    CHECK(pieces_of(L"").empty());
    CHECK(pieces_of(L"   \n ").empty());
    CHECK(pieces_of(L"no terminator at all") == std::vector<std::wstring>{L"no terminator at all"});
}

TEST_CASE("weights") {
    CHECK(char_weight(L'a') == 1); CHECK(char_weight(L' ') == 1); CHECK(char_weight(L'.') == 1); CHECK(char_weight(L'!') == 1);
    CHECK(char_weight(L'#') == 4); CHECK(char_weight(L'$') == 4); CHECK(char_weight(L'5') == 6);
    CHECK(char_weight(0x2192) == 8);            // arrow
    CHECK(char_weight(0xD83D, 0xDE00) == 8);    // emoji high surrogate
    CHECK(char_weight(0xDE00) == 0);            // its low surrogate
    CHECK(char_weight(0x00E9) == 1);            // e-acute
    CHECK(char_weight(0x201C) == 1);            // curly quote: prose punctuation
    CHECK(text_weight(L"12345") == 30);
    CHECK(text_weight(L"ab 12") == 15);
    CHECK(char_weight(0x0001) == 1);            // control character
    CHECK(char_weight(0x0301) == 1);            // combining acute accent: a nonspacing mark
    CHECK(char_weight(0x093F) == 1);            // Devanagari vowel sign i: a spacing mark
}

TEST_CASE("long sentences are cut at clause punctuation, then spaces, within the weight budget") {
    std::wstring longer;
    for (int i = 0; i < 12; ++i) longer += L"this clause has some words in it, ";
    longer += L"and it ends here.";
    const auto spans = split_sentences(longer, 100);
    REQUIRE(spans.size() >= 4);
    size_t covered = 0;
    for (size_t i = 0; i < spans.size(); ++i) {
        const std::wstring_view p = std::wstring_view(longer).substr(spans[i].offset, spans[i].length);
        CHECK(text_weight(p) <= 100);
        if (i + 1 < spans.size()) CHECK(p.back() == L',');          // cut right after the comma
        if (i > 0) CHECK(spans[i].offset >= spans[i - 1].offset + spans[i - 1].length);
        covered += spans[i].length;
    }
    CHECK(covered >= longer.size() - 2 * spans.size());             // only the separating spaces are dropped
    const std::wstring words = L"word word word word word word word word word word word word word word word word word word word word";
    for (const TextSpan& s : split_sentences(words, 40)) CHECK(text_weight(std::wstring_view(words).substr(s.offset, s.length)) <= 40);
    const std::wstring glued(300, L'x');
    const auto hard = split_sentences(glued, 100);
    CHECK(hard.size() == 3);
    CHECK(split_sentences(glued, 0).size() == 1);
    CHECK(pieces_of(L"aaaa bbbb cccc", 9) == std::vector<std::wstring>{L"aaaa bbbb", L"cccc"});   // cut at the space the budget ran out on
    CHECK(pieces_of(L"aa bb; cc dd: ee ff - gg hh \u2013 ii jj \u2014 kk ll", 10) ==
          std::vector<std::wstring>{L"aa bb;", L"cc dd:", L"ee ff -", L"gg hh \u2013", L"ii jj \u2014", L"kk ll"});
    std::wstring numbers;
    for (int i = 0; i < 8; ++i) numbers += L"1,000 and 2,000 and ";
    numbers += L"so on.";
    const auto number_spans = split_sentences(numbers, 100);
    REQUIRE(number_spans.size() > 1);
    for (const TextSpan& s : number_spans)                          // a comma inside a number is no clause end
        CHECK((s.offset + s.length == numbers.size() || numbers[s.offset + s.length] == L' '));
    std::wstring dashed = L"-";
    for (int i = 0; i < 12; ++i) dashed += L" word";
    const auto dashed_parts = pieces_of(dashed, 40);
    REQUIRE(dashed_parts.size() > 1);
    for (const std::wstring& p : dashed_parts) CHECK(p != L"-");    // a leading "- " is no clause cut
    const auto emoji = split_sentences(L"\U0001F600\U0001F600", 5);  // each emoji alone is over the budget
    REQUIRE(emoji.size() == 2);
    CHECK(emoji[0].length == 2); CHECK(emoji[1].offset == 2); CHECK(emoji[1].length == 2);
}

TEST_CASE("words and proportional offsets") {
    const auto w = split_words(L"  a  bb\tccc ");
    REQUIRE(w.size() == 3);
    CHECK(w[0].offset == 2); CHECK(w[0].length == 1);
    CHECK(w[1].offset == 5); CHECK(w[1].length == 2);
    CHECK(w[2].offset == 8); CHECK(w[2].length == 3);
    const std::wstring_view eq = L"aa bb cc";
    CHECK(place_word_offsets(eq, split_words(eq), 600) == std::vector<uint64_t>{0, 200, 400});
    const std::wstring_view uneven = L"a bbb";
    CHECK(place_word_offsets(uneven, split_words(uneven), 1001) == std::vector<uint64_t>{0, 250});   // 1001*1/4 = 250.25 -> 250
    const auto odd = place_word_offsets(L"a b c", split_words(L"a b c"), 10);
    for (uint64_t o : odd) CHECK(o % 2 == 0);
    CHECK(place_word_offsets(L"", {}, 100).empty());
    CHECK(split_words(L"a\u00a0b\u3000c\u2002d").size() == 4);       // no-break, ideographic and en spaces separate words
    const std::wstring_view weightless = L"\xDC00 \xDC00";           // lone low surrogates weigh nothing
    CHECK(place_word_offsets(weightless, split_words(weightless), 100) == std::vector<uint64_t>{0, 0});
}

TEST_CASE("a bookmark goes with the word that follows it") {
    // One two three four, <bookmark mark="1"/>five six seven eight.   ->  the bookmark at char 20, right before "five"
    const std::wstring_view piece = L"One two three four, five six seven eight.";
    const auto words = split_words(piece);
    REQUIRE(words.size() == 8);
    REQUIRE(words[4].offset == 20);
    const uint64_t total = 100001;                                    // odd: the end is rounded down to 100000
    const auto offsets = place_word_offsets(piece, words, total);
    REQUIRE(offsets.size() == 8);
    CHECK(place_bookmark_offset(piece, words, offsets, 20, total) == offsets[4]);   // before word 5 of 8: word 5's offset
    CHECK(place_bookmark_offset(piece, words, offsets, 19, total) == offsets[4]);   // in the space before it: the same
    CHECK(place_bookmark_offset(piece, words, offsets, 15, total) == offsets[4]);   // inside word 4: the next word, 5
    CHECK(place_bookmark_offset(piece, words, offsets, 0, total) == 0);             // at the start
    CHECK(place_bookmark_offset(piece, words, offsets, piece.size(), total) == 100000);   // at the end: total, even
    CHECK(place_bookmark_offset(piece, words, offsets, 37, total) == 100000);       // inside the last word: no word follows
    CHECK(place_bookmark_offset(L"   ", {}, {}, 0, 1001) == 0);                     // no words: 0 ...
    CHECK(place_bookmark_offset(L"   ", {}, {}, 3, 1001) == 1000);                  // ... or the end, at the end of the text
}

TEST_CASE("is_text_space is the whitespace split_words cuts at") {
    for (const wchar_t c : {L' ', L'\t', L'\n', L' ', L'　', L' ', L' ', L' '}) CHECK(is_text_space(c));
    for (const wchar_t c : {L'a', L'.', L',', L'、', L'0'}) CHECK_FALSE(is_text_space(c));
}

TEST_CASE("sentence_end: only the parts cut from a long piece are not sentence ends") {
    std::wstring longer;
    for (int i = 0; i < 12; ++i) longer += L"this clause has some words in it, ";
    longer += L"and it ends here.";
    const auto spans = split_sentences(longer, 100);
    REQUIRE(spans.size() >= 4);
    for (size_t i = 0; i + 1 < spans.size(); ++i) CHECK_FALSE(spans[i].sentence_end);
    CHECK(spans.back().sentence_end);
    const auto followed = split_sentences(longer + L" Short one.", 100);   // the long sentence's last part ends it
    REQUIRE(followed.size() == spans.size() + 1);
    CHECK(followed[followed.size() - 2].sentence_end);
    CHECK(followed.back().sentence_end);
    const auto hard = split_sentences(std::wstring(300, L'x'), 100);       // hard cuts too
    REQUIRE(hard.size() == 3);
    CHECK_FALSE(hard[0].sentence_end); CHECK_FALSE(hard[1].sentence_end); CHECK(hard[2].sentence_end);
    for (const TextSpan& s : split_sentences(L"Hello world. How are you? Fine!\nNext line")) CHECK(s.sentence_end);
    const auto none = split_sentences(L"no terminator at all");
    REQUIRE(none.size() == 1);
    CHECK(none[0].sentence_end);
    const TextSpan two_values{3, 4};                                        // aggregate init with two values
    CHECK(two_values.sentence_end);
}

TEST_CASE("join: a cut away from a clause mark goes on mid-phrase, one after a clause mark does not") {
    const auto joins = [](std::wstring_view text, size_t max_weight) {
        std::vector<int> out;
        for (const TextSpan& s : split_sentences(text, max_weight)) out.push_back(s.join);
        return out;
    };
    using Joins = std::vector<int>;
    CHECK(joins(L"aaaa bbbb cccc dddd eeee", 9) == Joins{1, 3, 2});          // at spaces: 1 before the cut, 2 after it
    CHECK(joins(L"aaaa, bbbb cccc, dddd", 12) == Joins{0, 0, 0});            // after commas
    CHECK(joins(L"aaaa bbbb cccc, dddd", 9) == Joins{1, 2, 0});              // one of each
    CHECK(joins(std::wstring(25, L'x'), 10) == Joins{1, 3, 2});              // hard cuts
    CHECK(joins(L"aaaa bbbb cccc. dddd eeee.", 9) == Joins{1, 2, 1, 2});     // a sentence end is no join
    CHECK(joins(L"aaaa bbbb\ncccc", 9) == Joins{0, 0});
    CHECK(joins(L"aaaa bbbb cccc", 0) == Joins{0});
}

TEST_CASE("early_cut: after the first clause of a long first piece") {
    const std::wstring s = L"When the download has finished, open the folder and run the installer.";
    REQUIRE(text_weight(s) == 70);
    CHECK(early_cut(s, 60, 20) == 31);                      // right after "finished,"
    CHECK(s.substr(0, early_cut(s, 60, 20)) == L"When the download has finished,");
    CHECK(early_cut(s, 70, 20) == 0);                       // not heavier than `over`
    CHECK(early_cut(s, 69, 20) == 31);
    CHECK(early_cut(s, 60, 31) == 31);                      // the first part weighs exactly 31
    CHECK(early_cut(s, 60, 32) == 0);
    const std::wstring t = L"When the download has finished, open the folder now.";   // 52: 31, a space, 20
    REQUIRE(text_weight(t) == 52);
    CHECK(early_cut(t, 50, 20) == 31);                      // the rest weighs exactly 20
    CHECK(early_cut(t, 50, 21) == 0);
}

TEST_CASE("early_cut: a digit (6) and a surrogate pair (8) count their weight at min_side") {
    const std::wstring digit_left = L"Room 12 is ready, and the rest of this sentence goes on.";   // "Room 12 is ready," weighs 27
    CHECK(early_cut(digit_left, 60, 27) == 17);
    CHECK(early_cut(digit_left, 60, 28) == 0);
    const std::wstring digit_right = L"The first part of this sentence is long, room 12 is ready.";   // the rest weighs 27
    CHECK(early_cut(digit_right, 60, 27) == 40);
    CHECK(early_cut(digit_right, 60, 28) == 0);
    std::wstring emoji = L"x";                       // U+1F600 as its surrogate pair, built so the source stays ASCII
    emoji[0] = static_cast<wchar_t>(0xD83D); emoji += static_cast<wchar_t>(0xDE00);
    const std::wstring pair_left = L"I am happy " + emoji + L", and the rest of this sentence goes on for a while.";
    CHECK(early_cut(pair_left, 60, 20) == 14);      // "I am happy " 11, the pair 8 (its low half 0), the comma 1
    CHECK(early_cut(pair_left, 60, 21) == 0);
    const std::wstring pair_right = L"The first part of this sentence is long, I am happy " + emoji + L".";   // the rest: 20
    CHECK(text_weight(pair_right) == 61);
    CHECK(early_cut(pair_right, 60, 20) == 40);
    CHECK(early_cut(pair_right, 60, 21) == 0);
}

TEST_CASE("early_cut: which marks count") {
    // The first comma comes too early, the second one is the cut.
    const std::wstring two = L"Well, when the download has finished, open the folder and run the installer now.";
    CHECK(two.substr(0, early_cut(two, 60, 20)) == L"Well, when the download has finished,");
    // A mark near the end leaves too little after it, and no earlier mark exists: no cut.
    CHECK(early_cut(L"Open the folder and run the installer when the download has finished, then stop.", 60, 20) == 0);
    // No clause mark at all.
    CHECK(early_cut(L"This sentence has no clause mark anywhere in it although it is certainly long enough.", 60, 20) == 0);
    // Marks inside a number or a time are not followed by whitespace.
    const std::wstring date = L"On 2026-11-08, the installer test passed with all of its checks.";
    CHECK(date.substr(0, early_cut(date, 60, 20)) == L"On 2026-11-08,");
    CHECK(early_cut(L"The meeting at 10:30 was moved to the afternoon without anybody being told about it.", 60, 20) == 0);
    // A leading dash is no cut; a later semicolon is.
    const std::wstring dash = L"- the first item of the list is long; the second one follows it without any pause.";
    CHECK(dash.substr(0, early_cut(dash, 60, 20)) == L"- the first item of the list is long;");
    // An em dash (U+2014) with whitespace after it.
    const std::wstring em_dash(1, static_cast<wchar_t>(0x2014));
    const std::wstring em = L"The installer finished its work " + em_dash + L" and then the voice said that everything was ready.";
    CHECK(em.substr(0, early_cut(em, 60, 20)) == L"The installer finished its work " + em_dash);
    // A mark at the very end has nothing after it.
    CHECK(early_cut(L"This sentence is long enough to be cut but its only clause mark is the last character,", 60, 20) == 0);
    CHECK(early_cut(L"", 60, 20) == 0);
}

// The ASCII answers without a call, and no combining mark below U+0300: every UTF-16 unit gets what the calls alone give
// (is_text_space: iswspace and the typographic spaces; is_combining_mark: the two GetStringTypeW classes; char_weight:
// the classes in their order), as the code had it before those shortcuts.
TEST_CASE("is_text_space, is_combining_mark and char_weight agree with the Windows calls for every unit") {
    int wrong_space = 0, wrong_mark = 0, wrong_weight = 0;
    for (unsigned u = 0; u <= 0xFFFF; ++u) {
        const auto c = static_cast<wchar_t>(u);
        const bool space = std::iswspace(c) || c == 0x00A0 || c == 0x3000 || (c >= 0x2000 && c <= 0x200A);
        WORD t1 = 0, t3 = 0;
        const bool mark = GetStringTypeW(CT_CTYPE1, &c, 1, &t1) && (t1 & (C1_ALPHA | C1_DIGIT | C1_SPACE)) == 0 &&
                          GetStringTypeW(CT_CTYPE3, &c, 1, &t3) && (t3 & (C3_NONSPACING | C3_VOWELMARK)) != 0;
        int weight = 8;
        if (c >= 0xDC00 && c <= 0xDFFF) {
            weight = 0;
        } else if (c < 0xD800 || c > 0xDBFF) {
            WORD type = 0;
            GetStringTypeW(CT_CTYPE1, &c, 1, &type);
            if (type & C1_DIGIT) weight = 6;
            else if (type & (C1_ALPHA | C1_SPACE | C1_CNTRL | C1_BLANK)) weight = 1;
            else if (c < 0x80) weight = std::wcschr(L".,;:'\"-()?!", c) ? 1 : 4;
            else if ((type & C1_PUNCT) || mark) weight = 1;
        }
        if (is_text_space(c) != space) ++wrong_space;
        if (is_combining_mark(c) != mark) ++wrong_mark;
        if (char_weight(c, 0) != weight) ++wrong_weight;
    }
    CHECK(wrong_space == 0);
    CHECK(wrong_mark == 0);
    CHECK(wrong_weight == 0);
}

TEST_CASE("a hard cut falls between characters: not inside a flag or an emoji ZWJ sequence, nor before a mark, a skin tone or a selector") {
    const std::wstring flag = L"\U0001F1FA\U0001F1F8";                     // two regional indicators, 8 each
    CHECK(pieces_of(flag + flag + flag, 30) == std::vector<std::wstring>{flag, flag, flag});   // not 3 + 3 indicators
    std::wstring flags;
    for (int i = 0; i < 20; ++i) flags += flag;
    for (const std::wstring& p : pieces_of(L"Go " + flags + L" team")) {
        size_t indicators = 0;
        for (wchar_t c : p) indicators += c == 0xD83C ? 1 : 0;
        CHECK(indicators % 2 == 0);                                      // whole flags only
    }
    // U+1F468 ZWJ U+1F469 ZWJ U+1F467 ZWJ U+1F466: one family, weight 35; the cut comes after a whole one.
    const std::wstring family = L"\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466";
    std::wstring families;
    for (int i = 0; i < 10; ++i) families += family;
    std::wstring five;
    for (int i = 0; i < 5; ++i) five += family;
    CHECK(pieces_of(families) == std::vector<std::wstring>{five, five});
    const std::wstring accented = L"e\u0301";                             // a letter and its mark, 1 each
    CHECK(pieces_of(accented + accented + accented + accented + accented, 9) ==
          std::vector<std::wstring>{accented + accented + accented + accented, accented});
    const std::wstring thumb = L"\U0001F44D\U0001F3FD";                   // a skin tone
    CHECK(pieces_of(thumb + thumb + thumb, 40) == std::vector<std::wstring>{thumb + thumb, thumb});
    const std::wstring han = L"\u845B\U000E0100";                          // an ideographic variation selector
    CHECK(pieces_of(han + han + han, 10) == std::vector<std::wstring>{han, han, han});
    const std::wstring heart = L"\u2764\uFE0F";                            // VS16, 8 + 1
    CHECK(pieces_of(heart + heart + heart, 17) == std::vector<std::wstring>{heart, heart, heart});
    // A character heavier than the budget: cut where the budget ran out, as before.
    CHECK(pieces_of(L"e\u0301\u0301\u0301\u0301\u0301\u0301", 3) ==
          std::vector<std::wstring>{L"e\u0301\u0301", L"\u0301\u0301\u0301", L"\u0301"});
}

TEST_CASE("quick_cut: at a clause mark first, then before a function word, then at a word boundary") {
    const std::wstring_view a = L"When the download has finished, open the folder and run the installer.";
    CHECK(a.substr(0, quick_cut(a, 26, 4, "en-US")) == L"When the download has finished,");
    const std::wstring_view b = L"The old lighthouse keeper climbed the narrow spiral staircase every evening at dusk";
    const size_t cb = quick_cut(b, 26, 4, "en-US");
    REQUIRE(cb > 0);
    CHECK(b.substr(0, cb) == L"The old lighthouse keeper");   // a plain boundary: no mark, no function word near 26
    const std::wstring_view c = L"El viejo guardián del faro subía cada tarde la estrecha escalera de caracol para encender la lámpara";
    const size_t cc = quick_cut(c, 40, 4, "es-ES");
    REQUIRE(cc > 0);
    CHECK(c.substr(cc + 1).starts_with(L"de "));   // before a Spanish preposition
    CHECK(quick_cut(L"Too short to cut at all.", 10, 4, "en-US") == 0);   // fewer than 4 words on a side
    CHECK(quick_cut(L"anything", 0, 4, "en-US") == 0);                    // no target
}

TEST_CASE("quick_cut: never after a determiner, an abbreviation or inside quotes, never between digits, never before a Hindi postposition") {
    for (size_t target = 8; target <= 60; target += 4) {
        const std::wstring_view a = L"We saw the big red barn and the old mill beside the river near the bridge today";
        const size_t ca = quick_cut(a, target, 4, "en-US");
        if (ca) {
            CHECK_FALSE(a.substr(0, ca).ends_with(L" the"));
            CHECK_FALSE(a.substr(ca + 1).starts_with(L"that"));
        }
        const std::wstring_view b = L"Yesterday Dr. Smith and Prof. Jones counted 1 000 000 birds over the wide green fields";
        const size_t cb = quick_cut(b, target, 4, "en-US");
        if (cb) {
            CHECK(b[cb - 1] != L'.');
            CHECK_FALSE((std::iswdigit(b[cb - 1]) && std::iswdigit(b[cb + 1])));
        }
        const std::wstring_view c = L"He said \"this is a rather long quoted phrase here\" and then left the room very quietly";
        const size_t cq = quick_cut(c, target, 4, "en-US");
        if (cq) {
            const size_t open = c.find(L'"'), close = c.rfind(L'"');
            CHECK_FALSE((cq > open && cq < close));
        }
        // raam ne kitaab mez par rakhi aur phir ghar ke andar chala gaya
        const std::wstring_view d = L"\u0930\u093e\u092e \u0928\u0947 \u0915\u093f\u0924\u093e\u092c \u092e\u0947\u091c \u092a\u0930 \u0930\u0916\u0940 "
                                    L"\u0914\u0930 \u092b\u093f\u0930 \u0918\u0930 \u0915\u0947 \u0905\u0902\u0926\u0930 \u091a\u0932\u093e \u0917\u092f\u093e";
        const size_t cd = quick_cut(d, target, 3, "hi-IN");
        if (cd) {
            const std::wstring_view next = d.substr(cd + 1);
            for (const std::wstring_view post : {L"\u0928\u0947 ", L"\u092a\u0930 ", L"\u0915\u0947 "}) CHECK_FALSE(next.starts_with(post));
        }
    }
}

TEST_CASE("quick_start_cut: off, balanced, fastest") {
    CHECK(quick_start_cut(0, "en-US").first_over == 0);
    const QuickStartCut balanced = quick_start_cut(1, "es-ES"), fastest = quick_start_cut(2, "es-ES");
    CHECK(balanced.first_over > 0);
    CHECK(fastest.first_target < balanced.first_target);
    CHECK(balanced.language == "es-ES");
    CHECK(quick_start_cut(9, "en-US").first_target == balanced.first_target);   // anything else: balanced
}

TEST_CASE("quick_cut: an auxiliary stays with its verb") {
    const std::wstring_view a = L"La r\u00e9union a \u00e9t\u00e9 d\u00e9plac\u00e9e \u00e0 jeudi apr\u00e8s-midi \u00e0 quinze heures.";
    const size_t ca = quick_cut(a, 16, 4, "fr-FR");
    REQUIRE(ca > 0);
    CHECK_FALSE(a.substr(0, ca).ends_with(L"\u00e9t\u00e9"));
    const std::wstring_view b = L"The meeting has been moved to Thursday afternoon at three o'clock.";
    const size_t cb = quick_cut(b, 16, 4, "en-US");
    REQUIRE(cb > 0);
    CHECK_FALSE(b.substr(0, cb).ends_with(L"been"));
}

TEST_CASE("a run of lone low surrogates is cut like any other symbols") {
    const std::wstring text(1000, wchar_t(0xDC00));
    size_t total = 0;
    for (const TextSpan& s : split_sentences(text, 200)) {
        CHECK(s.length <= 25);   // 8 each
        total += s.length;
    }
    CHECK(total == text.size());
}

TEST_CASE("quick_cut: an apostrophe U+2019 closes no bracket or quote") {
    const std::wstring tail = L" know where the second one of them went to) he said and left the room";
    const std::wstring straight = L"(I really don't" + tail, curly = L"(I really don\u2019t" + tail;
    CHECK(quick_cut(curly, 26, 4, "en-US") == quick_cut(straight, 26, 4, "en-US"));
    const std::wstring dogs = L"(all of the dogs\u2019 food that was left in the kitchen) he said and left the room";
    const size_t cut = quick_cut(dogs, 26, 4, "en-US");
    CHECK((cut == 0 || cut > dogs.find(L')')));
}
