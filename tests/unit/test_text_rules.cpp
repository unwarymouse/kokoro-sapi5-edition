#include <doctest.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "bias.h"
#include "text_rules.h"
using namespace kokoro_sapi;

TEST_CASE("number words 0..99 and negatives") {
    CHECK(number_to_words(0) == L"zero"); CHECK(number_to_words(7) == L"seven"); CHECK(number_to_words(13) == L"thirteen");
    CHECK(number_to_words(20) == L"twenty"); CHECK(number_to_words(99) == L"ninety nine"); CHECK(number_to_words(-5) == L"minus five");
    CHECK(number_to_words(-99) == L"minus ninety nine");
}
TEST_CASE("digits and three-digit splits") {
    CHECK(speak_digits(L"4435") == L"four four three five"); CHECK(speak_digits(L"0") == L"zero");
    CHECK(three_digit_words(L"934") == L"nine thirty four"); CHECK(three_digit_words(L"105") == L"one oh five");
    CHECK(three_digit_words(L"900") == L"nine hundred"); CHECK(three_digit_words(L"110") == L"one ten");
}
TEST_CASE("rewrite_numbers follows the spec") {
    CHECK(rewrite_numbers(L"I have 99 problems") == L"I have ninety nine problems");
    CHECK(rewrite_numbers(L"Room 934 please") == L"Room nine thirty four please");
    CHECK(rewrite_numbers(L"Code 4435.") == L"Code four four three five.");
    CHECK(rewrite_numbers(L"Only 1,000 left") == L"Only one zero zero zero left");
    CHECK(rewrite_numbers(L"Pi is 3.14") == L"Pi is three point one four");
    CHECK(rewrite_numbers(L"It was -5 degrees") == L"It was minus five degrees");
    CHECK(rewrite_numbers(L"well-known x86 MP3 at 10:30 on 1st") == L"well-known x86 MP3 at 10:30 on 1st");   // untouched
    CHECK(rewrite_numbers(L"Call 555-1234") == L"Call five five five-one two three four");
    CHECK(rewrite_numbers(L"a .5 mm gap, -.5 and (.25)") == L"a .5 mm gap, -.5 and (.25)");   // a leading point: the voice reads "point five"
    CHECK(rewrite_numbers(L"Section 2.5 or v1.5") == L"Section two point five or v1.5");
    CHECK(rewrite_numbers(L"").empty());
}
TEST_CASE("links") {
    CHECK(rewrite_links(L"See https://github.com/hexgrad/kokoro now", LinkMode::Site) == L"See link to github dot com now");
    CHECK(rewrite_links(L"go to www.example.co.uk/x?y=1", LinkMode::Site) == L"go to link to example dot co dot uk");
    CHECK(rewrite_links(L"mail me at bob@example.org today", LinkMode::Site) == L"mail me at link to example dot org today");
    CHECK(rewrite_links(L"See https://a.b/c", LinkMode::Link) == L"See link");
    CHECK(rewrite_links(L"See https://a.b/c now", LinkMode::Skip) == L"See now");
    CHECK(rewrite_links(L"See https://a.b/c", LinkMode::Full) == L"See https://a.b/c");
    CHECK(rewrite_links(L"The end.", LinkMode::Site) == L"The end.");          // a sentence-final dot is not a domain
    CHECK(rewrite_links(L"version 1.2 ok", LinkMode::Site) == L"version 1.2 ok");
    CHECK(rewrite_links(L"(see example.com).", LinkMode::Site) == L"(see link to example dot com).");
}
TEST_CASE("replacements: whole word, case-insensitive, phrases, longest first") {
    std::vector<Replacement> r = {{L"NVDA", L"N V D A", true}, {L"gif", L"jif", true}, {L"sapi 5", L"sappy five", true}, {L"tts", L"text to speech", false}};
    CHECK(apply_replacements(L"nvda reads a GIF with SAPI 5 TTS.", r) == L"N V D A reads a jif with sappy five text to speech.");
    CHECK(apply_replacements(L"gifts", r) == L"gifts");                              // whole word
    CHECK(apply_replacements(L"gif\u0301 ok", r) == L"gif\u0301 ok");                // a combining mark is part of the word
    CHECK(apply_replacements(L"ttsx", r) == L"text to speechx");                     // substring rule
    CHECK(apply_replacements(L"plain", {}) == L"plain");
}
TEST_CASE("censor") {
    CHECK(apply_censor(L"What the Fuck, really?", {L"fuck"}, L"bleep") == L"What the bleep, really?");
    CHECK(apply_censor(L"Fucking hell", {L"fuck"}, L"bleep") == L"Fucking hell");    // whole word only; "fucking" is its own entry in the default list
    CHECK(apply_censor(L"shitake mushrooms", {L"shit"}, L"bleep") == L"shitake mushrooms");
    CHECK_FALSE(default_censor_words().empty());
    CHECK(apply_censor(L"oh shit", default_censor_words(), L"bleep") == L"oh bleep");
}
TEST_CASE("apply_text_rules order and the English gate") {
    TextRules rules; rules.replacements = {{L"minus", L"less", true}};
    CHECK(apply_text_rules(L"Visit https://x.y and count -99", rules, true) == L"Visit link to x dot y and count minus 99");   // numbers run after replacements
    CHECK(apply_text_rules(L"count -99 007", rules, false) == L"count -99 007");                                                 // non-English voice: numbers untouched
    rules.numbers = false; CHECK(apply_text_rules(L"count 555-4435", rules, true) == L"count 555-4435");
    rules.censor_enabled = false; CHECK(apply_text_rules(L"oh shit", rules, true) == L"oh shit");
}
// Spec 3.4a normalization bias (1.3, Task 16): its place in the order. The user's replacements come first, so their own
// rules win; the swear filter, the long-word rule and the number rule see what the bias says.
TEST_CASE("apply_text_rules: the bias runs after the user's replacements and before the swear filter") {
    BiasDictionary d; std::string err;
    REQUIRE(parse_bias(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BP","to":"blood pressure"},{"from":"NVDA","to":"N V D A"}],"units":{"mg":["milligram","milligrams"]},"patterns":[]})", d, &err));
    TextRules rules; rules.replacements = {{L"NVDA", L"en vee dee ay", true}};
    CHECK(apply_text_rules(L"BP 120 and NVDA and 5mg", rules, true, nullptr, &d) == L"blood pressure 120 and en vee dee ay and 5 milligrams");
    CHECK(apply_text_rules(L"BP 120", rules, true, nullptr, nullptr) == L"BP 120");
}
// The dictionaries are English (review I2): like the number rule, the bias is for English voices only, so a French or
// German voice keeps reading "5 km" and "btw" its own way.
TEST_CASE("apply_text_rules: a voice that is not English gets no bias") {
    BiasDictionary d; std::string err;
    REQUIRE(parse_bias(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BP","to":"blood pressure"},{"from":"btw","to":"by the way"}],"units":{"km":["kilometre","kilometres"]},"patterns":[]})", d, &err));
    TextRules rules;
    CHECK(apply_text_rules(L"BP 120, btw 5 km", rules, false, nullptr, &d) == L"BP 120, btw 5 km");
    CHECK(apply_text_rules(L"BP 120, btw 5 km", rules, true, nullptr, &d) == L"blood pressure 120, by the way 5 kilometres");
}
TEST_CASE("apply_text_rules: what the bias says goes through the swear filter, the long-word rule and the number rule") {
    BiasDictionary d; std::string err;
    REQUIRE_MESSAGE(parse_bias(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BS","to":"bullshit"},{"from":"XYZ","to":"abcdefghijklmnopqrstuvwxyz"},
        {"from":"zzz","to":"snoring"},{"from":"HRS","to":"hours"}],"units":{"mg":["milligram","milligrams"]},"patterns":["military_time"]})", d, &err), err);
    TextRules rules;
    CHECK(apply_text_rules(L"BS and XYZ!", rules, true, nullptr, &d) == L"bleep and !");      // filtered, then skipped
    CHECK(apply_text_rules(L"go zzzzzz now", rules, true, nullptr, &d) == L"go snoring now");  // the letter rule ran first: "zzz"
    CHECK(apply_text_rules(L"0600 HRS, 1 mg, 555-0123", rules, true, nullptr, &d) == L"zero six hundred hours, 1 milligram, five five five-zero one two three");
    CHECK(apply_text_rules(L"0600, 5mg", rules, false, nullptr, &d) == L"0600, 5mg");   // a voice that is not English: no bias, as no number rule
    rules.censor_enabled = false;
    rules.long_words = false;
    CHECK(apply_text_rules(L"BS and XYZ!", rules, true, nullptr, &d) == L"bullshit and abcdefghijklmnopqrstuvwxyz!");
    const BiasDictionary empty;
    CHECK(apply_text_rules(L"BS 5mg 0600", rules, true, nullptr, &empty) == L"BS 5mg zero six zero zero");
    rules.bias = L"none";   // the name is the engine's business: the dictionary given is what applies
    CHECK(apply_text_rules(L"BS", rules, true, nullptr, &d) == L"bullshit");
}

TEST_CASE("symbol runs longer than three are cut to their first three") {
    CHECK(trim_symbol_runs(L"!@$@$!@!@%$") == L"!@$");
    CHECK(trim_symbol_runs(L"Wow!!!!!! Really???") == L"Wow!!! Really???");
    CHECK(trim_symbol_runs(L"........") == L"...");
    CHECK(trim_symbol_runs(L"<<<<>>>>") == L"<<<");
    CHECK(trim_symbol_runs(L"a - b, c... d!!!") == L"a - b, c... d!!!");          // nothing longer than three
    CHECK(trim_symbol_runs(L"!! !! !!") == L"!! !! !!");                         // whitespace ends a run
    CHECK(trim_symbol_runs(L"\U0001F600\U0001F600\U0001F600\U0001F600\U0001F600") == L"\U0001F600\U0001F600\U0001F600");   // pairs count once
    CHECK(trim_symbol_runs(L"x86 #1 $5") == L"x86 #1 $5");
    CHECK(trim_symbol_runs(L"").empty());
}
TEST_CASE("apply_text_rules applies the symbol rule after links and before replacements, and the flag turns it off") {
    CHECK(TextRules{}.symbols);                                                                   // on by default
    CHECK(apply_text_rules(L"Wow!!!!!! Really???", TextRules{}, true) == L"Wow!!! Really???");
    TextRules rules; rules.replacements = {{L"!!!", L"bang", false}};   // a substring rule: a whole-word one never fires after "Go"
    CHECK(apply_text_rules(L"Go!!!!!! now", rules, true) == L"Gobang now");                     // the replacement sees the cut run
    rules.links = LinkMode::Skip;
    CHECK(apply_text_rules(L"See ??https://a.b/c?? now", rules, true) == L"See ??? now");       // the runs a skipped link joins are cut
    rules.symbols = false;
    CHECK(apply_text_rules(L"Go!!!!!! now", rules, true) == L"Gobangbang now");                 // off: the replacement sees the whole run
    CHECK(apply_text_rules(L"See ??https://a.b/c?? now", rules, true) == L"See ???? now");
    TextRules plain; plain.symbols = false;
    CHECK(apply_text_rules(L"Go!!!!!! now", plain, true) == L"Go!!!!!! now");
}

// The cases below pin the decisions taken where the brief left the rule open (Task 11 answers).

TEST_CASE("hyphen chains read digit by digit only when one group has four or more digits") {
    CHECK(rewrite_numbers(L"pages 10-20") == L"pages ten-twenty");
    CHECK(rewrite_numbers(L"pages 100-200") == L"pages one hundred-two hundred");
    CHECK(rewrite_numbers(L"Call 1-800-555-1234") == L"Call one-eight zero zero-five five five-one two three four");
    CHECK(rewrite_numbers(L"On 2026-10-25") == L"On two zero two six-one zero-two five");
    CHECK(rewrite_numbers(L"ages 18-25.") == L"ages eighteen-twenty five.");
    CHECK(rewrite_numbers(L"COVID-19 and x-5") == L"COVID-nineteen and x-five");   // a '-' after a letter is a hyphen
    CHECK(rewrite_numbers(L"(-5) and -12") == L"(minus five) and minus twelve");
}
TEST_CASE("a currency sign or '#' right before a number leaves it to the voice") {
    CHECK(rewrite_numbers(L"It costs $5 now") == L"It costs $5 now");
    CHECK(rewrite_numbers(L"pay $934 or #12") == L"pay $934 or #12");
    CHECK(rewrite_numbers(L"£20, €100 and ¥500") == L"£20, €100 and ¥500");
    CHECK(rewrite_numbers(L"$3.50 or -$5") == L"$3.50 or -$5");
    CHECK(rewrite_numbers(L"5 $ and # 12") == L"five $ and # twelve");   // only right before the number
    CHECK(rewrite_numbers(L"5$ left") == L"five$ left");                 // after it, as before
}

TEST_CASE("three-digit runs with a leading zero read digit by digit; numbers outside the word range too") {
    CHECK(three_digit_words(L"034") == L"zero three four");
    CHECK(three_digit_words(L"007") == L"zero zero seven");
    CHECK(three_digit_words(L"000") == L"zero zero zero");
    CHECK(rewrite_numbers(L"Agent 007 here") == L"Agent zero zero seven here");
    CHECK(number_to_words(100) == L"one zero zero");
    CHECK(number_to_words(-120) == L"minus one two zero");
}
TEST_CASE("digit runs glued by dots or commas that are neither decimals nor thousands are left to espeak-ng") {
    CHECK(rewrite_numbers(L"version 1.2.3 at 192.168.1.1") == L"version 1.2.3 at 192.168.1.1");
    CHECK(rewrite_numbers(L"pi 3,14 or 1,2345 or 1,2,3") == L"pi 3,14 or 1,2345 or 1,2,3");
    CHECK(rewrite_numbers(L"total 12,345.67 and -0.5") == L"total one two three four five point six seven and minus zero point five");
    CHECK(rewrite_numbers(L"see 1/2 or 10/25/2026") == L"see 1/2 or 10/25/2026");
}
TEST_CASE("a scheme-less domain is a link only at the start of a word, never with a mixed-case last label") {
    CHECK(rewrite_links(L"It ends.Then more", LinkMode::Site) == L"It ends.Then more");
    CHECK(rewrite_links(L"Hello Mr.Smith", LinkMode::Site) == L"Hello Mr.Smith");
    CHECK(rewrite_links(L"open C:\\dir\\file.txt now", LinkMode::Site) == L"open C:\\dir\\file.txt now");
    CHECK(rewrite_links(L"open readme.txt now", LinkMode::Site) == L"open readme.txt now");   // a file name, not a site
    CHECK(rewrite_links(L"It ends.In time", LinkMode::Site) == L"It ends.In time");           // a known ending, mixed case
    CHECK(rewrite_links(L"Shop at AMAZON.COM today", LinkMode::Site) == L"Shop at link to amazon dot com today");
    CHECK(rewrite_links(L"Read (news.bbc.co.uk/sport).", LinkMode::Site) == L"Read (link to bbc dot co dot uk).");
    CHECK(rewrite_links(L"e.g. U.S.A. and a.m.", LinkMode::Site) == L"e.g. U.S.A. and a.m.");
}
TEST_CASE("a scheme-less name needs a known top-level domain: file names and words joined by a dot stay text") {
    CHECK(rewrite_links(L"report.pdf", LinkMode::Site) == L"report.pdf");
    CHECK(rewrite_links(L"setup.exe", LinkMode::Site) == L"setup.exe");
    CHECK(rewrite_links(L"index.html", LinkMode::Site) == L"index.html");
    CHECK(rewrite_links(L"Node.js", LinkMode::Site) == L"Node.js");
    CHECK(rewrite_links(L"home.then slept", LinkMode::Site) == L"home.then slept");
    CHECK(rewrite_links(L"Hello.world", LinkMode::Site) == L"Hello.world");
    CHECK(rewrite_links(L"ok.thanks", LinkMode::Site) == L"ok.thanks");
    CHECK(rewrite_links(L"Look here.https://x.y", LinkMode::Site) == L"Look here.link to x dot y");   // the address starts after the dot
    CHECK(rewrite_links(L"Open my.app://settings", LinkMode::Site) == L"Open my.app://settings");     // a known ending glued to "://"
    CHECK(rewrite_links(L"example.com", LinkMode::Site) == L"link to example dot com");
    CHECK(rewrite_links(L"github.io", LinkMode::Site) == L"link to github dot io");
    CHECK(rewrite_links(L"bbc.co.uk", LinkMode::Site) == L"link to bbc dot co dot uk");
    CHECK(rewrite_links(L"https://example.zip/x", LinkMode::Site) == L"link to example dot zip");     // a scheme: any ending
    CHECK(rewrite_links(L"www.example.md", LinkMode::Site) == L"link to example dot md");             // www.: any ending
}
TEST_CASE("links: modes at the edges, hosts with a user or a port, any case") {
    CHECK(rewrite_links(L"https://a.b/c now", LinkMode::Skip) == L"now");
    CHECK(rewrite_links(L"https://a.b/c", LinkMode::Skip).empty());
    CHECK(rewrite_links(L"See https://a.b/c.", LinkMode::Skip) == L"See.");
    CHECK(rewrite_links(L"write to bob@example.org.", LinkMode::Link) == L"write to link.");
    CHECK(rewrite_links(L"at http://user@host.example.com:8080/x?y", LinkMode::Site) == L"at link to example dot com");
    CHECK(rewrite_links(L"HTTPS://GitHub.COM/x", LinkMode::Site) == L"link to github dot com");
    CHECK(rewrite_links(L"xhttps://a.b/c", LinkMode::Site) == L"xhttps://a.b/c");   // glued to a word: not a link
}
TEST_CASE("replacements: empty from ignored, each source span once, longest first") {
    CHECK(apply_replacements(L"abc", {{L"", L"x", false}}) == L"abc");
    CHECK(apply_replacements(L"aaa", {{L"a", L"aa", false}}) == L"aaaaaa");
    CHECK(apply_replacements(L"New York, new york", {{L"york", L"Y", true}, {L"new york", L"N Y", true}}) == L"N Y, N Y");
}
// NumberStyle::g2p, the rule for Kokoro's English (misaki reads the rest itself, better: see text_rules.h).
TEST_CASE("rewrite_numbers for the English G2P writes out only what the G2P misreads") {
    const auto g2p = [](const wchar_t* t) { return rewrite_numbers(t, NumberStyle::g2p); };
    // left to the G2P: amounts, years, thousands, decimals, ordinals, ranges, times
    for (const wchar_t* t : {L"It costs $5.20.", L"born in 1999", L"8,000,000 people", L"pi is 3.14159", L"the 3rd time",
                             L"pages 10-20", L"at 10:30", L"Room 101", L"call 12345", L"0.5 cups", L"on 2026-10-31", L"x86",
                             L"1.2.3", L"3,14"})
        CHECK(g2p(t) == t);
    // phone numbers: a chain with a group of 4 or more digits, digit by digit
    CHECK(g2p(L"Call 555-1234.") == L"Call five five five-one two three four.");
    CHECK(g2p(L"1-800-555-0199") == L"one-eight zero zero-five five five-zero one nine nine");
    // a leading zero, digit by digit; not a decimal or a thousands form
    CHECK(g2p(L"Agent 007") == L"Agent zero zero seven");
    CHECK(g2p(L"track 01 of 12") == L"track zero one of 12");
    CHECK(g2p(L"0,500") == L"0,500");
    // the minus sign the rule reads, the number as written
    CHECK(g2p(L"It was -5 degrees") == L"It was minus 5 degrees");
    CHECK(g2p(L"(-3.5)") == L"(minus 3.5)");
    CHECK(g2p(L"-007") == L"minus zero zero seven");
    CHECK(g2p(L"5-3") == L"5-3");
    CHECK(g2p(L"a-5") == L"a-5");
    // the default style is the full one
    CHECK(rewrite_numbers(L"born in 1999") == L"born in one nine nine nine");
}

// The default list is English: a voice of another language filters only a list of the user's own.
TEST_CASE("text rules: the default swear list only for English voices, a custom one for every voice") {
    TextRules rules;
    CHECK(apply_text_rules(L"oh shit", rules, true) == L"oh bleep");
    CHECK(apply_text_rules(L"oh shit", rules, false) == L"oh shit");
    rules.censor_words = {L"mierda"};
    rules.censor_replacement = L"pip";
    CHECK(apply_text_rules(L"oh mierda", rules, false, nullptr, nullptr, "es-ES") == L"oh pip");
    CHECK(apply_text_rules(L"oh mierda", rules, true) == L"oh pip");
}

// A voice of another language says links in its own words.
TEST_CASE("text rules: links in the voice's language") {
    TextRules rules;
    CHECK(apply_text_rules(L"Mira example.com hoy", rules, false, nullptr, nullptr, "es-ES") == L"Mira enlace a example punto com hoy");
    CHECK(apply_text_rules(L"Voir https://www.bbc.co.uk/x", rules, false, nullptr, nullptr, "fr-FR") == L"Voir lien vers bbc point co point uk");
    CHECK(apply_text_rules(L"Vedi example.com", rules, false, nullptr, nullptr, "it-IT") == L"Vedi link a example punto com");
    CHECK(apply_text_rules(L"Veja example.com", rules, false, nullptr, nullptr, "pt-BR") == L"Veja link para example ponto com");
    CHECK(apply_text_rules(L"example.com", rules, false, nullptr, nullptr, "hi-IN") == L"\u0932\u093F\u0902\u0915 example \u0921\u0949\u091F com");
    CHECK(apply_text_rules(L"Visit example.com", rules, true, nullptr, nullptr, "en-GB") == L"Visit link to example dot com");
    CHECK(apply_text_rules(L"Visit example.com", rules, false) == L"Visit link to example dot com");   // no language: English
    rules.links = LinkMode::Link;
    CHECK(apply_text_rules(L"Mira https://x.y", rules, false, nullptr, nullptr, "ES") == L"Mira enlace");
    CHECK(&link_words("es-ES") == &link_words("es"));
    CHECK(link_words("de-DE").link == L"link");
}

TEST_CASE("text rules: the default censor list, a custom list and the bleep fallback") {
    for (const std::wstring& w : default_censor_words())
        CHECK(std::none_of(w.begin(), w.end(), [](wchar_t c) { return c >= L'A' && c <= L'Z'; }));
    TextRules rules;
    rules.censor_replacement.clear();
    CHECK(apply_text_rules(L"oh shit", rules, true) == L"oh bleep");   // an empty replacement word says "bleep"
    rules.censor_words = {L"darn"};
    rules.censor_replacement = L"beep";
    CHECK(apply_text_rules(L"darn this shit", rules, true) == L"beep this shit");   // a custom list replaces the default one
}
TEST_CASE("the default censor list leaves ordinary words alone and holds the usual forms") {
    const std::vector<std::wstring>& list = default_censor_words();
    CHECK(apply_censor(L"a pin prick", list, L"bleep") == L"a pin prick");
    CHECK(apply_censor(L"a chink in the armour", list, L"bleep") == L"a chink in the armour");
    CHECK(apply_censor(L"spic and span", list, L"bleep") == L"spic and span");
    CHECK(apply_censor(L"the pussy cat", list, L"bleep") == L"the pussy cat");
    CHECK(apply_censor(L"whores and sluts", list, L"bleep") == L"bleep and bleep");   // each whole word, one replacement word
    CHECK(apply_censor(L"motherfuckers, fuckers, fuckin cocksuckers, dickheads, twats, wankers, cunts, retards", list, L"bleep")
          == L"bleep, bleep, bleep bleep, bleep, bleep, bleep, bleep, bleep");
    CHECK(apply_censor(L"shit's", list, L"bleep") == L"bleep's");                     // a possessive keeps its 's
    CHECK(apply_text_rules(L"whores and sluts", TextRules{}, true) == L"bleep and bleep");
}
TEST_CASE("whole words and case beyond ASCII") {
    const std::vector<Replacement> cafe = {{L"caf\u00e9", L"coffee", true}};
    CHECK(apply_replacements(L"CAF\u00c9 au lait", cafe) == L"coffee au lait");   // CharUpperBuffW: E acute matches its capital
    CHECK(apply_replacements(L"caf\u00e9s", cafe) == L"caf\u00e9s");               // "s" after it: not the whole word
}

// What one character of a symbol run is (Task 13). GetStringTypeW classes UTF-16 units: it gives every surrogate and
// every combining mark neither C1_ALPHA nor C1_DIGIT, so by itself it would cut single emoji, stacked diacritics and
// words written beyond U+FFFF.
TEST_CASE("a symbol run counts characters: an emoji sequence is one, marks go with their letter, letters beyond U+FFFF are no symbols") {
    const std::wstring heart = L"\u2764\ufe0f";                                                    // red heart: VS16
    CHECK(trim_symbol_runs(heart + heart + heart + heart + heart) == heart + heart + heart);
    const std::wstring thumbs = L"\U0001F44D\U0001F3FD";                                           // thumbs up: a skin tone
    CHECK(trim_symbol_runs(thumbs + thumbs + thumbs + thumbs) == thumbs + thumbs + thumbs);
    const std::wstring family = L"\U0001F468\u200d\U0001F469\u200d\U0001F467\u200d\U0001F466";   // one emoji, seven code points
    CHECK(trim_symbol_runs(family) == family);
    CHECK(trim_symbol_runs(L"Hi " + family + family + family + family + L"!") == L"Hi " + family + family + family);
    const std::wstring shrug = L"\U0001F937\U0001F3FD\u200d\u2640\ufe0f";                         // woman shrugging: medium skin tone
    const std::wstring rainbow = L"\U0001F3F3\ufe0f\u200d\U0001F308";                              // rainbow flag
    CHECK(trim_symbol_runs(shrug + L" " + rainbow) == shrug + L" " + rainbow);
    const std::wstring flags = L"\U0001F1EC\U0001F1E7\U0001F1FA\U0001F1F8\U0001F1EB\U0001F1F7\U0001F1E9\U0001F1EA";   // GB US FR DE
    CHECK(trim_symbol_runs(flags) == flags.substr(0, 12));                                         // three flags, none split
    const std::wstring scotland = L"\U0001F3F4\U000E0067\U000E0062\U000E0073\U000E0063\U000E0074\U000E007F";   // a tag sequence
    CHECK(trim_symbol_runs(scotland) == scotland);
    const std::wstring keycap = L"#\ufe0f\u20e3";
    CHECK(trim_symbol_runs(keycap + keycap + keycap + keycap) == keycap + keycap + keycap);
    CHECK(trim_symbol_runs(L"Ha!!!\U0001F602\U0001F602") == L"Ha!!!");                              // emoji glued to punctuation: one run
    // Combining marks belong to the letter before them: stacked diacritics (Hebrew points and accents, Devanagari signs) are no run.
    CHECK(trim_symbol_runs(L"a\u0301\u0302\u0303\u0304b") == L"a\u0301\u0302\u0303\u0304b");
    CHECK(trim_symbol_runs(L"\u05e9\u05bc\u05c1\u05b8\u0591") == L"\u05e9\u05bc\u05c1\u05b8\u0591");
    CHECK(trim_symbol_runs(L"\u0915\u093e\u0901\u0951\u0952") == L"\u0915\u093e\u0901\u0951\u0952");
    // Letters and digits of other scripts, also beyond U+FFFF (mathematical bold "Hello", CJK Extension B).
    CHECK(trim_symbol_runs(L"\u4e2d\u6587\u6587\u672c\u3002\u3002\u3002\u3002") == L"\u4e2d\u6587\u6587\u672c\u3002\u3002\u3002");
    CHECK(trim_symbol_runs(L"\u0661\u0662\u0663\u0664\u0665") == L"\u0661\u0662\u0663\u0664\u0665");
    CHECK(trim_symbol_runs(L"\U0001D407\U0001D41E\U0001D425\U0001D425\U0001D428") == L"\U0001D407\U0001D41E\U0001D425\U0001D425\U0001D428");
    CHECK(trim_symbol_runs(L"\U00020000\U00020001\U00020002\U00020003") == L"\U00020000\U00020001\U00020002\U00020003");
    // Whitespace beyond ASCII ends a run; a lone surrogate is a character of its own; `keep` sets the length.
    CHECK(trim_symbol_runs(L"!!\u00a0!!\u3000!!") == L"!!\u00a0!!\u3000!!");
    CHECK(trim_symbol_runs(std::wstring(L"!!") + L'\xD83D' + L"!!") == std::wstring(L"!!") + L'\xD83D');
    CHECK(trim_symbol_runs(std::wstring(L"ok") + L'\xD83D') == std::wstring(L"ok") + L'\xD83D');
    CHECK(trim_symbol_runs(L"a!!!!b", 1) == L"a!b");
}

// Windows' character table (GetStringTypeW, CT_CTYPE1) is older than current Unicode: it gives about 1,300 letters of the
// BMP no class at all. Outside the punctuation and symbol blocks U+2000-U+2BFF and U+2E00-U+2E7F, where the newer emoji
// live, such a code point is a letter (review fix, Task 13 I1).
TEST_CASE("letters newer than Windows' character table are no symbols; the newer emoji still are") {
    const std::wstring mtavruli = L"\u1CA1\u1C90\u1CA5\u1C90\u1CA0\u1C97\u1C95\u1C94\u1C9A\u1C9D";   // SAKARTVELO, Georgian capitals
    CHECK(trim_symbol_runs(mtavruli) == mtavruli);
    const std::wstring javanese = L"\uA9B2\uA9A4\uA995\uA9AB\uA98F";
    CHECK(trim_symbol_runs(javanese) == javanese);
    CHECK(trim_symbol_runs(L"\u9FD0\u9FD1\u9FD2\u9FD3") == L"\u9FD0\u9FD1\u9FD2\u9FD3");   // Han ideographs added after the table
    CHECK(trim_symbol_runs(L"\u2705\u2705\u2705\u2705\u2705") == L"\u2705\u2705\u2705");   // check marks: unknown to the table too
    CHECK(trim_symbol_runs(L"\u274C\u274C\u274C\u274C") == L"\u274C\u274C\u274C");         // crosses
}

// The engine applies the rules piece by piece; a run longer than a piece is cut hard into several (spec 3.4a): the
// run's length so far goes into the next piece's call and comes out of each (review fix, Task 13 I2).
TEST_CASE("a symbol run goes on in the next text: its length goes in and comes out") {
    RunState run;
    run.symbols = 3;
    CHECK(trim_symbol_runs(L"==== ok", 3, &run) == L" ok");   // the run had its three: all four go
    CHECK(run.symbols == 0);                                 // the text ends in a letter
    run.symbols = 1;
    CHECK(trim_symbol_runs(L"=====", 3, &run) == L"==");
    CHECK(run.symbols == 6);
    run.symbols = 0;
    CHECK(trim_symbol_runs(L"ab ", 3, &run) == L"ab ");
    CHECK(run.symbols == 0);
    CHECK(trim_symbol_runs(L"=====", 3, nullptr) == L"===");   // no run before it
    TextRules rules;
    run.symbols = 3;
    CHECK(apply_text_rules(L"!!!! go", rules, true, &run) == L" go");   // apply_text_rules passes it through
    CHECK(run.symbols == 0);
    CHECK(apply_text_rules(L"go !!!!", rules, true, &run) == L"go !!!");   // "====" would be one "=" since 1.6 (3.4d)
    CHECK(run.symbols == 4);
    rules.symbols = false;
    CHECK(apply_text_rules(L"!!!!", rules, true, &run) == L"!!!!");    // the rule off: no run is counted
    CHECK(run.symbols == 0);
}

// A sign or currency glued to a digit ends a run before it and is kept, so a price after a dot leader keeps its sign
// (review fix, Task 13 M1).
TEST_CASE("a sign or currency glued to a digit ends a symbol run and is never dropped") {
    CHECK(trim_symbol_runs(L"Coffee.........$2.50") == L"Coffee...$2.50");
    CHECK(trim_symbol_runs(L"(((-5)") == L"(((-5)");
    CHECK(trim_symbol_runs(L"Go!!!!#1") == L"Go!!!#1");
    CHECK(trim_symbol_runs(L"Tea.......\u00A33 or \u20AC4 or \u00A55 or +6") == L"Tea...\u00A33 or \u20AC4 or \u00A55 or +6");
    CHECK(trim_symbol_runs(L"$$$$$5") == L"$$$$5");         // the run before it is cut; the sign itself stays
    CHECK(trim_symbol_runs(L"!!!!$ and ----x") == L"!!! and ---x");   // no digit after it: a symbol like any other
    // The number rule leaves "$2.50" to the voice, which reads it as a price, as without the symbol rule.
    CHECK(apply_text_rules(L"Coffee.........$2.50", TextRules{}, true) == L"Coffee...$2.50");
    CHECK(apply_text_rules(L"(((-5)", TextRules{}, true) == L"(((minus 5)");
    CHECK(apply_text_rules(L"Go!!!!#1", TextRules{}, true) == L"Go!!!#1");
}

// What the rule does at its edges, pinned (review, Task 13 M10); the spec records the Full links and the replacements.
TEST_CASE("symbol runs at the edges: surrogates, keep 0, marks, joiners, flags, line breaks, links, the later rules") {
    CHECK(trim_symbol_runs(std::wstring(L"!!!") + L'\xDE00') == L"!!!");       // a lone low surrogate: a symbol of its own, the fourth
    CHECK(trim_symbol_runs(L"a!b!!c\U0001F600d", 0) == L"abcd");               // keep 0: every symbol goes
    CHECK(trim_symbol_runs(L"\u0301!!!!") == L"\u0301!!");                     // a mark at the start is a symbol of its own
    CHECK(trim_symbol_runs(L"\u0301\u0301\u0301\u0301") == L"\u0301\u0301\u0301\u0301");   // the others join it: one character
    CHECK(trim_symbol_runs(L"!!! \u0301!!!!") == L"!!! \u0301!!!");            // after a space it joins the space, which ends the run
    CHECK(trim_symbol_runs(L"!!!\u200D") == L"!!!\u200D");                     // ZWJ at the end stays with the symbol before it
    CHECK(trim_symbol_runs(L"!!!!\u200D") == L"!!!");
    CHECK(trim_symbol_runs(L"\U0001F1EC") == L"\U0001F1EC");                   // one regional indicator: one character
    const std::wstring flag_and_one = L"\U0001F1EC\U0001F1E7\U0001F1FA";       // a flag (GB) and a lone indicator: two characters
    CHECK(trim_symbol_runs(flag_and_one) == flag_and_one);
    CHECK(trim_symbol_runs(L"a\uFE0F!!!!") == L"a\uFE0F!!!");                  // VS16 after a letter goes with the letter
    CHECK(trim_symbol_runs(L"!!!\r\n!!!\t!!!") == L"!!!\r\n!!!\t!!!");         // CR, LF and TAB end a run
    CHECK(trim_symbol_runs(L"!!\r!!!!\n") == L"!!\r!!!\n");
    TextRules full;
    full.links = LinkMode::Full;
    CHECK(apply_text_rules(L"https://a.b/////", full, true) == L"https:/a.b/");      // a link read in full is shortened like any text
    full.symbol_repeats = false;
    CHECK(apply_text_rules(L"https://a.b/////", full, true) == L"https://a.b///");   // by the symbol-run rule alone without 3.4d
    CHECK(apply_text_rules(L"shit!!!!!!", TextRules{}, true) == L"bleep!!!");         // the swear filter runs after the rule
    CHECK(apply_text_rules(L"!!!!!!shit", TextRules{}, true) == L"!!!bleep");
    TextRules wow;
    wow.replacements = {{L"!!!!", L"wow", false}};
    CHECK(apply_text_rules(L"Go!!!! now", wow, true) == L"Go!!! now");   // four symbols in a row: never there while the rule is on
    wow.symbols = false;
    CHECK(apply_text_rules(L"Go!!!! now", wow, true) == L"Gowow now");
}

// Spec 3.4a repeated letters and long words (1.2, Task 14).
TEST_CASE("runs of the same letter longer than three are cut to three") {
    CHECK(trim_letter_runs(L"wwww") == L"www");
    CHECK(trim_letter_runs(L"aaaaaaaaaaaaaaaaaaaaaaaaa") == L"aaa");
    CHECK(trim_letter_runs(L"soooooo good") == L"sooo good");
    CHECK(trim_letter_runs(L"Hellooooo!!!!!") == L"Hellooo!!!!!");      // symbols are the other rule's
    CHECK(trim_letter_runs(L"AAAAAaaaa") == L"AAA");                     // case-insensitive, first three kept as written
    CHECK(trim_letter_runs(L"Schifffahrt") == L"Schifffahrt");          // three is fine
    CHECK(trim_letter_runs(L"1111111") == L"1111111");                  // digits keep their place value
    CHECK(trim_letter_runs(L"\u00e9\u00e9\u00e9\u00e9\u00e9") == L"\u00e9\u00e9\u00e9");   // precomposed
    CHECK(trim_letter_runs(L"e\u0301e\u0301e\u0301e\u0301e\u0301") == L"e\u0301e\u0301e\u0301");   // a letter with its mark is one character
    CHECK(trim_letter_runs(L"aaaa bbbb") == L"aaa bbb");
    CHECK(trim_letter_runs(L"").empty());
    RunState run; run.letter = U'a'; run.letters = 3;
    CHECK(trim_letter_runs(L"aab", 3, &run) == L"b");                   // continues the run: both a's are the 4th and 5th
    CHECK(run.letter == U'b'); CHECK(run.letters == 1);
    RunState end; CHECK(trim_letter_runs(L"xyzzzz", 3, &end) == L"xyzzz"); CHECK(end.letter == U'z'); CHECK(end.letters == 4);
}
TEST_CASE("words longer than the limit are skipped; the whitespace around them stays") {
    CHECK(skip_long_words(L"my key is laksjdhasd090a980sadasda ok", 20) == L"my key is  ok");   // two spaces: nothing to the voice
    CHECK(skip_long_words(L"laksjdhasd090a980sadasda", 20).empty());
    CHECK(skip_long_words(L"see laksjdhasd090a980sadasda.", 20) == L"see .");
    CHECK(skip_long_words(L"antidisestablishmentarianism is long", 20) == L" is long");
    CHECK(skip_long_words(L"antidisestablishmentarianism is long", 30) == L"antidisestablishmentarianism is long");
    CHECK(skip_long_words(L"abcdefghijklmnopqrst", 20) == L"abcdefghijklmnopqrst");       // exactly the limit stays
    CHECK(skip_long_words(L"abcdefghijklmnopqrstu", 20).empty());                          // one more goes
    CHECK(skip_long_words(L"a-b-c-d-e-f-g-h-i-j-k-l-m-n-o-p-q-r-s-t-u-v", 20) == L"a-b-c-d-e-f-g-h-i-j-k-l-m-n-o-p-q-r-s-t-u-v");   // hyphens split words
    CHECK(skip_long_words(L"1234567890123456789012345", 20).empty());                      // digits count
    const std::wstring ten(L"e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301");   // ten characters of two code units each
    CHECK(skip_long_words(ten, 10) == ten);                                                   // extenders count once: ten stays
    CHECK(skip_long_words(ten + L"e\u0301", 10).empty());                                // eleven goes
    RunState run; run.word = 200;
    CHECK(skip_long_words(L"abc def", 20, &run) == L" def"); CHECK(run.word == 3);
}
TEST_CASE("apply_text_rules: the 1.2 rules in order, their flags and defaults") {
    TextRules rules;                                                       // defaults: both on, limit 20
    CHECK(rules.repeated_letters); CHECK(rules.long_words); CHECK(rules.long_word_limit == 20);
    CHECK(apply_text_rules(L"Hellooooo!!!!!! my key is laksjdhasd090a980sadasda ok", rules, true) == L"Hellooo!!! my key is  ok");
    rules.replacements = {{L"antidisestablishmentarianism", L"the long word", true}};
    CHECK(apply_text_rules(L"antidisestablishmentarianism", rules, true) == L"the long word");   // replacements run first
    rules.repeated_letters = false; rules.long_words = false;
    CHECK(apply_text_rules(L"wwww laksjdhasd090a980sadasda", rules, true) == L"wwww laksjdhasd090a980sadasda");
    rules.long_words = true; rules.long_word_limit = 10;
    CHECK(apply_text_rules(L"extraordinary things", rules, true) == L" things");
}

// The decisions taken where the brief left the 1.2 rules open (Task 14): which characters are letters, how case and
// marks compare, what ends a word, which space goes with it, and what each rule leaves in the carried state.
TEST_CASE("repeated letters: other scripts, case, what ends a run, the edges and the carried run") {
    CHECK(trim_letter_runs(L"\u54c8\u54c8\u54c8\u54c8\u54c8") == L"\u54c8\u54c8\u54c8");   // Chinese laughter: one ideograph five times
    CHECK(trim_letter_runs(L"\u314b\u314b\u314b\u314b") == L"\u314b\u314b\u314b");   // Korean: the jamo khieukh
    CHECK(trim_letter_runs(L"\u0e21\u0e32\u0e01\u0e01\u0e01\u0e01\u0e01") ==
          L"\u0e21\u0e32\u0e01\u0e01\u0e01");                                  // Thai "maak" drawn out
    CHECK(trim_letter_runs(L"\u039a\u03ba\u03ba\u03ba") == L"\u039a\u03ba\u03ba");   // Greek capital and small kappa: one letter
    CHECK(trim_letter_runs(L"\U0001D428\U0001D428\U0001D428\U0001D428") == L"\U0001D428\U0001D428\U0001D428");   // mathematical bold o: letters beyond U+FFFF
    CHECK(trim_letter_runs(L"\U0001D7CF\U0001D7CE\U0001D7CE\U0001D7CE\U0001D7CE") ==
          L"\U0001D7CF\U0001D7CE\U0001D7CE\U0001D7CE\U0001D7CE");                                  // mathematical bold 10000: digits keep their zeros
    CHECK(trim_letter_runs(L"\u0661\u0661\u0661\u0661") == L"\u0661\u0661\u0661\u0661");   // Arabic-Indic digits
    CHECK(trim_letter_runs(L"Brrrrr!!! Zzzzz zzz") == L"Brrr!!! Zzz zzz");
    CHECK(trim_letter_runs(L"aaa-aaaa aaa\u00a0aaaa zzz2zzzz") == L"aaa-aaa aaa\u00a0aaa zzz2zzzz");   // a symbol or whitespace ends a run; a word with a digit is left whole
    CHECK(trim_letter_runs(L"aa\U0001F600aa") == L"aa\U0001F600aa");                          // so does an emoji
    CHECK(trim_letter_runs(L"Mississippi bookkeeper") == L"Mississippi bookkeeper");
    CHECK(trim_letter_runs(L"e\u0301eeee") == L"e\u0301ee");                            // first code points compared: e with a mark is an e
    CHECK(trim_letter_runs(L"aaaa", 1) == L"a");
    CHECK(trim_letter_runs(L"aaaa", 0).empty());
    RunState run;
    run.letter = U'a'; run.letters = 2; run.symbols = 7; run.word = 9;
    CHECK(trim_letter_runs(L"AAA", 3, &run) == L"A");                                          // case-insensitive across texts too
    CHECK(run.letter == U'a'); CHECK(run.letters == 5);
    CHECK(run.symbols == 7); CHECK(run.word == 9);                                              // the other rules' parts are left alone
    CHECK(trim_letter_runs(L"xy1", 3, &run) == L"xy1");
    CHECK(run.letter == 0); CHECK(run.letters == 0);                                            // it ends in a digit: no run
    run.letter = U'q'; run.letters = 3;
    CHECK(trim_letter_runs(L"", 3, &run).empty());
    CHECK(run.letter == U'q'); CHECK(run.letters == 3);                                         // an empty text goes on with the run
}
TEST_CASE("long words: what ends a word, the whitespace stays, letters beyond U+FFFF and the carried length") {
    CHECK(skip_long_words(L"state-of-the-art, don't, snake_case_and_more", 10) == L"state-of-the-art, don't, snake_case_and_more");   // hyphens, apostrophes, underscores
    CHECK(skip_long_words(L"a\tbbbbbbbbbbbbbbbbbbbbbbbbb\nc", 20) == L"a\t\nc");                // any whitespace stays
    CHECK(skip_long_words(L"x aaaaaaaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbbbbbbb y", 20) == L"x   y");
    CHECK(skip_long_words(L"aaaaaaaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbbbbbbb", 20) == L" ");
    CHECK(skip_long_words(L"key: aaaaaaaaaaaaaaaaaaaaaaaaa, ok (bbbbbbbbbbbbbbbbbbbbbbbbb)", 20) == L"key: , ok ()");   // punctuation around it stays
    CHECK(skip_long_words(L"a\U0001F600bbbbbbbbbbbbbbbbbbbbbbbbb\U0001F600c", 20) == L"a\U0001F600\U0001F600c");     // symbols end a word too
    CHECK(skip_long_words(L"\U0001D400\U0001D401\U0001D402\U0001D403\U0001D404\U0001D405\U0001D406\U0001D407\U0001D408\U0001D409\U0001D40A ok", 10) ==
          L" ok");                                                                                // eleven letters beyond U+FFFF, each a surrogate pair
    CHECK(skip_long_words(L"", 20).empty());
    RunState run;
    run.word = 15; run.symbols = 2; run.letter = U'x'; run.letters = 1;
    CHECK(skip_long_words(L"abcdef ghi", 20, &run) == L" ghi");                                 // 15 before it and 6 here: 21
    CHECK(run.word == 3);
    CHECK(run.symbols == 2); CHECK(run.letter == U'x'); CHECK(run.letters == 1);                // the other rules' parts are left alone
    run.word = 15;
    CHECK(skip_long_words(L"abcde ghi", 20, &run) == L"abcde ghi");                             // 20 in all: exactly the limit stays
    run.word = 30;
    CHECK(skip_long_words(L" ok", 20, &run) == L" ok");                                         // the word ended where the text starts
    CHECK(run.word == 2);
    CHECK(skip_long_words(L"", 20, &run).empty());
    CHECK(run.word == 2);                                                                       // an empty text goes on with the word
    run.word = 18;
    CHECK(skip_long_words(L"abc", 20, &run).empty());                                           // past the limit within this text
    CHECK(run.word == 21);                                                                      // and its length goes on
    CHECK(skip_long_words(L"ab, cd", 20, &run) == L", cd");
    CHECK(run.word == 2);
}
TEST_CASE("apply_text_rules: the 1.2 parts of the carried state, a rule that is off, and long digit runs") {
    TextRules rules;
    RunState run;
    run.letter = U'a'; run.letters = 3; run.word = 18;
    CHECK(apply_text_rules(L"aaabc ok", rules, true, &run) == L"bc ok");   // the a's go on with the run and go; the word is 18 + "bc"
    CHECK(run.letter == U'k'); CHECK(run.letters == 1); CHECK(run.word == 2); CHECK(run.symbols == 0);
    {   // a word the rules wrote at a hard cut is no word cut in two: kana named "Japanese letters", then more kana
        TextRules strict;
        strict.long_word_limit = 12;
        RunState cut;
        CHECK(apply_text_rules(L"\u30F4\u30A1\u30EA\u30B9", strict, true, &cut) == L"Japanese letters");
        CHECK(cut.word == 0);                                              // the source ends in kana, not in a word
        CHECK(apply_text_rules(L"\u30B0\u30E9\u30E1\u30B9", strict, true, &cut) == L"Japanese letters");   // not " letters"
        cut.word = 9;
        CHECK(apply_text_rules(L"", strict, true, &cut).empty());
        CHECK(cut.word == 9);                                              // an empty text goes on with the word
    }
    rules.repeated_letters = false;
    rules.long_words = false;
    run.letter = U'z'; run.letters = 9; run.word = 99; run.symbols = 9;
    CHECK(apply_text_rules(L"zzzz", rules, true, &run) == L"zzzz");        // both off: nothing is cut and their parts are cleared
    CHECK(run.letter == 0); CHECK(run.letters == 0); CHECK(run.word == 0); CHECK(run.symbols == 0);
    CHECK(apply_text_rules(L"call 1234567890123456789012 now", TextRules{}, true) == L"call  now");   // skipped, not read digit by digit
    CHECK(apply_text_rules(L"call 12345-678 now", TextRules{}, true) == L"call one two three four five-six seven eight now");
    // No neighbours run together: the whitespace around a skipped word stays, also after a sign or in a link read in full.
    CHECK(apply_text_rules(L"call +1234567890123456789012345 now", TextRules{}, true) == L"call + now");
    TextRules full;
    full.links = LinkMode::Full;
    CHECK(apply_text_rules(L"https://example.com/abcdefghijklmnopqrstuvwxyz ok", full, true) == L"https:/example.com/ ok");   // "//" said once (3.4d)
}

// Scripts that write no spaces between words (spec 3.4a, decided after Task 14): each of their letters is a word of its
// own for the long-word rule, so a clause is never skipped, while a long Latin token glued to it still is. The letter rule
// is not affected: a run of one ideograph is cut to three as before.
TEST_CASE("long words: Chinese, Japanese and Thai text stays whole; the letter rule still cuts their runs") {
    const std::wstring chinese = L"\u6211\u4eca\u5929\u53bb\u5546\u5e97\u4e70\u4e86\u5f88\u591a\u4e1c"
                                 L"\u897f\u56e0\u4e3a\u660e\u5929\u662f\u6211\u5988\u5988\u7684\u751f";
    REQUIRE(chinese.size() == 22);   // one clause of 22 ideographs, no punctuation
    CHECK(skip_long_words(chinese, 20) == chinese);
    CHECK(apply_text_rules(chinese, TextRules{}, false) == chinese);
    const std::wstring thai = L"\u0e1c\u0e21\u0e0a\u0e2d\u0e1a\u0e01\u0e34\u0e19\u0e02\u0e49\u0e32"
                              L"\u0e27\u0e1c\u0e31\u0e14\u0e01\u0e31\u0e1a\u0e44\u0e02\u0e48\u0e14"
                              L"\u0e32\u0e27\u0e17\u0e38\u0e01\u0e27\u0e31\u0e19";   // "I like fried rice with a fried egg every day"
    CHECK(skip_long_words(thai, 20) == thai);
    CHECK(apply_text_rules(thai, TextRules{}, false) == thai);
    const std::wstring japanese = L"\u4eca\u65e5\u306f\u3068\u3066\u3082\u826f\u3044\u5929\u6c17\u3067"
                                  L"\u3059\u3057\u30b3\u30fc\u30d2\u30fc\u30b7\u30e7\u30c3\u30d7\u3078";
    CHECK(skip_long_words(japanese, 20) == japanese);   // kanji, hiragana and katakana
    CHECK(skip_long_words(L"abcdefghijklmnopqrstuvwxy" + chinese, 20) == chinese);           // a 25-letter Latin token glued to it still goes
    CHECK(skip_long_words(L"\u6211\u7528laksjdhasd090a980sadasda\u6211", 20) == L"\u6211\u7528\u6211");
    const std::wstring hangul(21, L'\uac00');                                               // Korean writes spaces: a normal letter script
    CHECK(skip_long_words(hangul + L" ok", 20) == L" ok");
    CHECK(skip_long_words(L"\u0e51\u0e52\u0e53\u0e54\u0e55\u0e51\u0e52\u0e53\u0e54\u0e55"
                          L"\u0e51\u0e52\u0e53\u0e54\u0e55\u0e51\u0e52\u0e53\u0e54\u0e55\u0e51", 20).empty());   // Thai digits stay digits
    CHECK(trim_letter_runs(L"\u54c8\u54c8\u54c8\u54c8\u54c8") == L"\u54c8\u54c8\u54c8");   // one ideograph five times: three
    CHECK(trim_letter_runs(L"\u3059\u3054\u30fc\u30fc\u30fc\u30fc\u3044") == L"\u3059\u3054\u30fc\u30fc\u30fc\u3044");   // a drawn-out kana vowel
    CHECK(trim_letter_runs(L"\u0e51\u0e51\u0e51\u0e51") == L"\u0e51\u0e51\u0e51\u0e51");   // Thai digits keep their place value
    RunState run;
    run.word = 18;
    CHECK(skip_long_words(L"abc\u6211", 20, &run) == L"\u6211");                     // the carried word ends at the ideograph: 21, skipped
    CHECK(run.word == 0);                                                                      // and the text ends in no word
    // The rarer blocks of the same scripts (review fix, Task 14 m3): Bopomofo Extended, the Kana Supplement and CJK
    // Extension H, which the range up to U+3FFFF covers.
    std::wstring bopomofo_extended, kana_supplement, extension_h;
    for (int i = 0; i < 21; ++i) {
        bopomofo_extended += L'\u31A0';
        kana_supplement += L"\U0001B001";
        extension_h += L"\U00031350";
    }
    CHECK(skip_long_words(bopomofo_extended, 20) == bopomofo_extended);
    CHECK(skip_long_words(kana_supplement, 20) == kana_supplement);
    CHECK(skip_long_words(extension_h, 20) == extension_h);
}

// A word that holds a digit is a number or a code: the letter rule leaves it whole (review fix, Task 14 m2), so hex
// numbers keep their value, while a word of letters alone is cut as before.
TEST_CASE("repeated letters: a word that holds a digit is left whole") {
    CHECK(trim_letter_runs(L"0xFFFFFFFF") == L"0xFFFFFFFF");
    CHECK(trim_letter_runs(L"code FFFF0000 here") == L"code FFFF0000 here");
    CHECK(trim_letter_runs(L"AAAA batteries") == L"AAA batteries");
    CHECK(trim_letter_runs(L"woooow1") == L"woooow1");
    CHECK(trim_letter_runs(L"1AAAA XXXXL #FFFF00 -5AAAA") == L"1AAAA XXXL #FFFF00 -5AAAA");   // the word after a sign holds its digit
    CHECK(trim_letter_runs(L"woooow1 woooow") == L"woooow1 wooow");                           // the next word is a word of its own
    CHECK(trim_letter_runs(L"AAAA-1 AAAA_1") == L"AAA-1 AAA_1");                               // hyphens and underscores end words
    CHECK(trim_letter_runs(L"\u54c8\u54c8\u54c8\u54c8" L"1") == L"\u54c8\u54c8\u54c8" L"1");   // an ideograph is a word of its own
    RunState run;
    run.letter = U'a'; run.letters = 3;
    CHECK(trim_letter_runs(L"aa1 bbbb", 3, &run) == L"aa1 bbb");   // a word with a digit stays whole though a run goes on into it
    run.letter = U'a'; run.letters = 3;
    CHECK(trim_letter_runs(L"aab1", 3, &run) == L"aab1");
    CHECK(run.letter == 0); CHECK(run.letters == 0);               // and no run comes out of it
    CHECK(trim_letter_runs(L"AAAAA", 3, &run) == L"AAA");          // only what the text shows counts: a digit after a cut is not seen
    CHECK(trim_letter_runs(L"AA1", 3, &run) == L"AA1");            // the part with the digit stays whole
}

// A site name that the long-word rule would cut is said as "link" (review fix, Task 14 m1): never "link to  dot com".
TEST_CASE("links: Site mode says link for a site name with a word longer than the limit") {
    const std::wstring see = L"see royalcaribbeaninternational.com now";
    CHECK(rewrite_links(see, LinkMode::Site) == L"see link to royalcaribbeaninternational dot com now");   // no limit
    CHECK(rewrite_links(see, LinkMode::Site, 20) == L"see link now");
    CHECK(rewrite_links(see, LinkMode::Site, 27) == L"see link to royalcaribbeaninternational dot com now");   // exactly the limit stays
    CHECK(rewrite_links(see, LinkMode::Link, 20) == L"see link now");
    CHECK(rewrite_links(see, LinkMode::Skip, 20) == L"see now");
    CHECK(rewrite_links(see, LinkMode::Full, 20) == see);
    CHECK(apply_text_rules(see, TextRules{}, true) == L"see link now");
    CHECK(apply_text_rules(L"https://www.bundesfinanzministerium.de/a ok", TextRules{}, true) == L"link ok");
    CHECK(apply_text_rules(L"mail me@royalcaribbeaninternational.com", TextRules{}, true) == L"mail link");
    CHECK(apply_text_rules(L"see royal-caribbean-international.com now", TextRules{}, true) ==
          L"see link to royal-caribbean-international dot com now");   // hyphens split words: the long-word rule would cut nothing
    TextRules off;
    off.long_words = false;
    CHECK(apply_text_rules(see, off, true) == L"see link to royalcaribbeaninternational dot com now");
    off.long_words = true;
    off.long_word_limit = 30;
    CHECK(apply_text_rules(see, off, true) == L"see link to royalcaribbeaninternational dot com now");
}

// Spec 3.4d (1.6, Task 26): a run of two or more of the same symbol character is said once, "**" as one asterisk.
namespace {
struct RepeatCase { std::wstring in; std::wstring out; };   // out empty: the text stays as written

void check_repeats(const std::vector<RepeatCase>& cases) {
    for (const RepeatCase& c : cases) {
        const std::wstring want = c.out.empty() ? c.in : c.out;
        const std::wstring got = collapse_symbol_repeats(c.in);
        CHECK_MESSAGE(got == want, "row " << (&c - cases.data()));
    }
}
} // namespace

TEST_CASE("symbol repeats: a run of the same symbol is said once") {
    const std::wstring grin = L"\U0001F600", joy = L"\U0001F602";
    const std::wstring family = L"\U0001F468\u200d\U0001F469\u200d\U0001F467\u200d\U0001F466";   // one emoji, seven code points
    const std::wstring keycap = L"#\ufe0f\u20e3";
    check_repeats({
        {L"this is **bold** text", L"this is *bold* text"},
        {L"***", L"*"},
        {L"**", L"*"},
        {L"a == b", L"a = b"},
        {L"a === b", L"a = b"},
        {L"x==y", L"x=y"},
        {L"### Title", L"# Title"},
        {L"##", L"#"},
        {L"a && b || c", L"a & b | c"},
        {L"// x", L"/ x"},
        {L"100%% sure", L"100% sure"},
        {L"~~gone~~", L"~gone~"},
        {L"__init__", L"_init_"},
        {L"```code```", L"`code`"},
        {L"@@user", L"@user"},
        {L"a >> b", L"a > b"},
        {L"2 ** 10", L"2 * 10"},                                 // code is not told from prose (spec: not in it)
        {grin + grin + grin, grin},                             // three of the same emoji: one
        {grin + joy, L""},                                      // two different emoji stay
        {family + family, family},                              // an emoji sequence is compared whole
        {L"\U0001F44D\U0001F3FD\U0001F44D\U0001F3FF", L""},     // thumbs up with two skin tones: two characters
        {keycap + keycap, keycap},
        {L"*\u0301*\u0301", L"*\u0301"},                        // every code point the same
        {L"*\u0301*", L""},                                     // one with a mark, one without: not the same
        {L"*\u0301**", L"*\u0301*"},
        {L"C++ and i++", L""},                                  // a + run after a letter or digit is said whole
        {L"Notepad++", L""},
        {L"A++ grade", L""},
        {L"x1++", L""},
        {L"\u4e2d++", L""},                                     // a letter of any script
        {L"\u00e9++", L""},
        {L"a+++b", L""},
        {L"++i", L"+i"},                                        // after nothing, or after a space: collapsed
        {L"a ++ b", L"a + b"},
        {L"(++i)", L"(+i)"},
        {L"arr[i]++", L""},                                     // after a closing bracket it is said whole too (1.6d)
        {L"(*p)++", L""},
        {L"x)++", L""},
        {L"x ++", L"x +"},
        {L"a}++", L"a}+"},                                      // a curly bracket closes a block, not an operand
        {L"Wait... what?!", L""},                              // the marks that shape a sentence are never collapsed
        {L"well--maybe", L""},
        {L"really??", L""},
        {L"\"\"", L""},
        {L"''", L""},
        {L"((x))", L""},
        {L"[[x]] {{y}}", L""},
        {L"!!!!!!", L""},                                       // the symbol-run rule cuts it to three
        {L",, ;; ::", L""},
        {L"\u2026\u2026 \u2013\u2013 \u2014\u2014", L""},       // ellipsis, en and em dashes
        {L"\u2018\u2018\u2019\u2019 \u201c\u201c\u201d\u201d \u00ab\u00ab\u00bb\u00bb", L""},
        // The fullwidth and ideographic marks and the inverted ones (1.6d).
        {L"\uff01\uff01 \uff1f\uff1f \u3002\u3002 \uff0c\uff0c \u3001\u3001 \uff1b\uff1b \uff1a\uff1a", L""},
        {L"\u00a1\u00a1Hola!! \u00bf\u00bfqu\u00e9??", L""},
        // Where the count is the information (1.6d): rating stars and currency signs stay.
        {L"Rated \u2605\u2605\u2605\u2605\u2606", L""},
        {L"\u2606\u2606 \u2b50\u2b50\u2b50 \U0001F31F\U0001F31F \u2729\u2729 \u2730\u2730", L""},
        {L"\u2728\u2728 \u2731\u2731", L"\u2728 \u2731"},     // the dingbats on either side of the stars collapse
        {L"$$$ and $$$$", L""},
        {L"\u20ac\u20ac\u20ac \u00a3\u00a3 \u00a5\u00a5 \u00a2\u00a2", L""},
        {L"\u00a4\u00a4 \u20a0\u20a0 \u20b9\u20b9 \u20bf\u20bf", L""},
        {L"\u00a7\u00a7 2", L"\u00a7 2"},                           // the section sign is no currency sign: said once
        {L"a * b", L""},
        {L"* * *", L""},                                        // spaces between them: no run (spec: not in it)
        {L"*=*", L""},
        {L"**==**", L"*=*"},
        {L"$$5", L""},                                          // a sign glued to a number is no symbol: it stays
        {L"##1", L""},
        {L"$$$5", L""},                                         // a currency sign is never said once (1.6d)
        {L"###5", L"##5"},                                      // the run before the sign is said once, the sign stays
        {L"+++5", L"++5"},
        {L"price ## 5", L"price # 5"},                          // no digit right after: a symbol like any other
        {L"", L""},
    });
    CHECK(collapse_symbol_repeats(std::wstring(100000, L'*')) == L"*");   // linear: a long run is one pass
    std::wstring pairs;
    for (int k = 0; k < 50000; ++k) pairs += L"*a";
    CHECK(collapse_symbol_repeats(pairs) == pairs);
}

// The run state carries the symbol character a text ends in to the next piece cut hard from the same text.
TEST_CASE("symbol repeats: a run cut by the splitter is said once; the other rules' parts are left alone") {
    RunState run;
    run.symbols = 7; run.letter = U'q'; run.letters = 2; run.word = 9;
    CHECK(collapse_symbol_repeats(L"ab**", &run) == L"ab*");
    CHECK(collapse_symbol_repeats(L"**cd", &run) == L"cd");       // goes on with the asterisk: said once in all
    CHECK(run.symbol[0] == 0);                                      // it ends in a letter: nothing carried
    CHECK(run.symbols == 7); CHECK(run.letter == U'q'); CHECK(run.letters == 2); CHECK(run.word == 9);
    CHECK(collapse_symbol_repeats(L"x==", &run) == L"x=");
    CHECK(collapse_symbol_repeats(L"", &run).empty());              // an empty text goes on with the run
    CHECK(collapse_symbol_repeats(L"=", &run).empty());
    CHECK(collapse_symbol_repeats(L"=y", &run) == L"y");
    CHECK(collapse_symbol_repeats(L"a*", &run) == L"a*");
    CHECK(collapse_symbol_repeats(L"=b", &run) == L"=b");          // another symbol: no run
    CHECK(collapse_symbol_repeats(L"x\U0001F600", &run) == L"x\U0001F600");
    CHECK(collapse_symbol_repeats(L"\U0001F600\U0001F600y", &run) == L"y");   // a character of two units, carried whole
    CHECK(collapse_symbol_repeats(L"C+", &run) == L"C+");          // a + run after a letter carries nothing: C++ stays whole
    CHECK(collapse_symbol_repeats(L"+ is", &run) == L"+ is");
    CHECK(collapse_symbol_repeats(L"go +", &run) == L"go +");      // after a space it is a run like any other
    CHECK(collapse_symbol_repeats(L"+i", &run) == L"i");
    CHECK(collapse_symbol_repeats(L"wow!!", &run) == L"wow!!");    // a mark that is never collapsed is never carried
    CHECK(collapse_symbol_repeats(L"!x", &run) == L"!x");
    CHECK(collapse_symbol_repeats(L"x##", &run) == L"x#");
    CHECK(collapse_symbol_repeats(L"#5", &run) == L"#5");          // a sign glued to a number goes on with no run
    CHECK(collapse_symbol_repeats(L"x$$", &run) == L"x$$");        // a currency sign is never carried (1.6d)
    CHECK(collapse_symbol_repeats(L"$y", &run) == L"$y");
    CHECK(collapse_symbol_repeats(L"x)+", &run) == L"x)+");        // a + run after a bracket carries nothing (1.6d)
    CHECK(collapse_symbol_repeats(L"+ is", &run) == L"+ is");
    const std::wstring heavy = L"*" + std::wstring(20, L'\u0301');  // one character longer than the state holds
    CHECK(collapse_symbol_repeats(heavy + heavy, &run) == heavy);
    CHECK(collapse_symbol_repeats(heavy, &run) == heavy);           // not carried: said again after the cut
}

TEST_CASE("symbol repeats through apply_text_rules: the order, every voice, the switch") {
    TextRules rules;
    CHECK(rules.symbol_repeats);   // on by default
    CHECK(apply_text_rules(L"see https://example.com/a//b **now**", rules, true) == L"see link to example dot com *now*");   // the link first
    CHECK(apply_text_rules(L"this is **bold** text", rules, false) == L"this is *bold* text");   // a voice that is not English
    CHECK(apply_text_rules(L"a == b", rules, false) == L"a = b");
    CHECK(apply_text_rules(L"!!!!!!", rules, true) == L"!!!");          // the symbol-run rule after it
    CHECK(apply_text_rules(L"******", rules, true) == L"*");            // before the symbol-run rule: one, not three
    CHECK(apply_text_rules(L"Wow!!!!!! ***", rules, true) == L"Wow!!! *");
    CHECK(apply_text_rules(L"C++ and i++", rules, true) == L"C++ and i++");
    CHECK(apply_text_rules(L"###5", rules, true) == L"##5");
    CHECK(apply_text_rules(L"$$$ and ★★★★☆", rules, true) == L"$$$ and ★★★");   // the runs rule as before (1.6d)
    CHECK(apply_text_rules(L"すごい！！", rules, false) == L"すごい！！");
    CHECK(apply_text_rules(L"arr[i]++ and x ++", rules, true) == L"arr[i]++ and x +");
    rules.numbers = false;
    CHECK(apply_text_rules(L"**Chapter IV**", rules, true) == L"*Chapter 4*");   // the Roman numeral rule sees through the mark
    rules.numbers = true;
    CHECK(apply_text_rules(L"**Chapter IV**", rules, true) == L"*Chapter 4*");
    RunState run;
    CHECK(apply_text_rules(L"ab**", rules, true, &run) == L"ab*");
    CHECK(apply_text_rules(L"**cd", rules, true, &run) == L"cd");
    CHECK(apply_text_rules(L"go ==", rules, true, &run) == L"go =");
    rules.symbol_repeats = false;
    CHECK(apply_text_rules(L"this is **bold** text", rules, true, &run) == L"this is **bold** text");   // the switch off
    CHECK(run.symbol[0] == 0);                                          // and its part of the state cleared
    CHECK(apply_text_rules(L"go ==", rules, true, &run) == L"go ==");
    CHECK(run.symbol[0] == 0);
    CHECK(apply_text_rules(L"******", rules, true) == L"***");          // the symbol-run rule alone
}

// The pattern sets of the replacements and the swear words are kept from call to call (the last list of each kind):
// a changed list must be used at once, a list back again too, and a copy of the default list works as the default.
TEST_CASE("replacements and swear words: a changed list is used at the next call") {
    const std::vector<std::wstring> a = {L"darn", L"heck"}, b = {L"gosh"};
    CHECK(apply_censor(L"darn it, gosh", a, L"bleep") == L"bleep it, gosh");
    CHECK(apply_censor(L"darn it, gosh", b, L"bleep") == L"darn it, bleep");
    CHECK(apply_censor(L"darn it, gosh", a, L"beep") == L"beep it, gosh");          // the same list, another word for it
    CHECK(apply_censor(L"darn it, gosh", {}, L"bleep") == L"darn it, gosh");
    const std::vector<std::wstring> copy = default_censor_words();
    CHECK(apply_censor(L"what the fuck, shit!", copy, L"bleep") == apply_censor(L"what the fuck, shit!", default_censor_words(), L"bleep"));
    CHECK(apply_censor(L"what the fuck, shit!", default_censor_words(), L"bleep") == L"what the bleep, bleep!");
    std::vector<Replacement> r = {{L"tts", L"text to speech", true}};
    CHECK(apply_replacements(L"tts is tts", r) == L"text to speech is text to speech");
    r[0].to = L"T T S";                                                               // only what it says changed
    CHECK(apply_replacements(L"tts is tts", r) == L"T T S is T T S");
    r.push_back({L"is", L"was", true});
    CHECK(apply_replacements(L"tts is tts", r) == L"T T S was T T S");
    r[0].whole_word = false;
    CHECK(apply_replacements(L"ttsx", r) == L"T T Sx");
    CHECK(apply_replacements(L"tts", {}) == L"tts");
}

// Engines in one process may speak on several threads, each with its own lists: every call gets its own list's result.
TEST_CASE("replacements and swear words: lists of several threads at once") {
    const std::vector<std::wstring> words_a = {L"alpha", L"beta"}, words_b = {L"gamma"};
    const std::vector<Replacement> rules_a = {{L"one", L"1st", true}}, rules_b = {{L"one", L"first", true}, {L"two", L"second", true}};
    const std::wstring text = L"alpha beta gamma one two";
    const std::wstring censored_a = L"x x gamma one two", censored_b = L"alpha beta x one two";
    const std::wstring replaced_a = L"alpha beta gamma 1st two", replaced_b = L"alpha beta gamma first second";
    std::atomic<int> wrong{0};
    const auto work = [&](bool first) {
        for (int k = 0; k < 3000; ++k) {
            if (apply_censor(text, first ? words_a : words_b, L"x") != (first ? censored_a : censored_b)) ++wrong;
            if (apply_replacements(text, first ? rules_a : rules_b) != (first ? replaced_a : replaced_b)) ++wrong;
        }
    };
    std::thread t1(work, true), t2(work, false);
    t1.join();
    t2.join();
    CHECK(wrong.load() == 0);
}

TEST_CASE("links: an IP address has no site name") {
    CHECK(rewrite_links(L"Open http://192.168.1.1/admin now", LinkMode::Site) == L"Open link now");
    CHECK(rewrite_links(L"http://127.0.0.1:8000", LinkMode::Site) == L"link");
    CHECK(rewrite_links(L"See https://1.example.com/x", LinkMode::Site) == L"See link to example dot com");
}

TEST_CASE("links: the rest of a link cut in two pieces is not read") {
    RunState run;
    CHECK(rewrite_links(L"See https://example.com/1234", LinkMode::Site, 0, &run) == L"See link to example dot com");
    CHECK(run.link);
    CHECK(rewrite_links(L"5678901234", LinkMode::Site, 0, &run).empty());   // no space yet: it goes on
    CHECK(run.link);
    CHECK(rewrite_links(L"5678). Then www.a.org is next", LinkMode::Site, 0, &run) == L"). Then link to a dot org is next");
    CHECK_FALSE(run.link);
    CHECK(rewrite_links(L"5678 more", LinkMode::Site, 0, &run) == L"5678 more");   // nothing carried: plain text
    run.link = true;
    CHECK(rewrite_links(L"tail more", LinkMode::Skip, 0, &run) == L" more");
    run.link = true;
    CHECK(rewrite_links(L"tail more", LinkMode::Full, 0, &run) == L"tail more");   // read in full: all of it
    CHECK_FALSE(run.link);
    CHECK(rewrite_links(L"a link in the middle, https://a.b/c, ends here", LinkMode::Link, 0, &run) == L"a link in the middle, link, ends here");
    CHECK_FALSE(run.link);
}

TEST_CASE("links: a link ends at whitespace or at a character beyond ASCII that is no letter, digit or mark") {
    CHECK(rewrite_links(L"Go to https://example.com\u2014it's free.", LinkMode::Site) == L"Go to link to example dot com\u2014it's free.");
    CHECK(rewrite_links(L"Go to https://example.com\u2014it's free.", LinkMode::Skip) == L"Go to\u2014it's free.");
    CHECK(rewrite_links(L"Try https://example.com\u2026or not.", LinkMode::Site) == L"Try link to example dot com\u2026or not.");
    CHECK(rewrite_links(L"www.example.com\u2014it is free", LinkMode::Site) == L"link to example dot com\u2014it is free");
    CHECK(rewrite_links(L"\u201Chttps://example.com/x\u201D, he said", LinkMode::Site) == L"\u201Clink to example dot com\u201D, he said");
    CHECK(rewrite_links(L"https://x.io\U0001F389 yay", LinkMode::Site) == L"link to x dot io\U0001F389 yay");   // an emoji
    // Chinese and Japanese punctuation: the sentence after the link is read.
    CHECK(rewrite_links(L"\u8BF7\u8BBF\u95EE https://example.com\u3002\u8C22\u8C22\uFF01", LinkMode::Site) ==
          L"\u8BF7\u8BBF\u95EE link to example dot com\u3002\u8C22\u8C22\uFF01");
    CHECK(rewrite_links(L"\u94FE\u63A5\uFF1Ahttps://example.com\uFF0C\u8BF7\u67E5\u770B", LinkMode::Site) ==
          L"\u94FE\u63A5\uFF1Alink to example dot com\uFF0C\u8BF7\u67E5\u770B");
    // Letters and marks beyond ASCII are part of it: an international host, an accented path.
    CHECK(rewrite_links(L"See https://b\u00FCcher.de/stra\u00DFe now", LinkMode::Site) == L"See link to b\u00FCcher dot de now");
    CHECK(rewrite_links(L"See https://example.com/cafe\u0301 now", LinkMode::Site) == L"See link to example dot com now");
    CHECK(rewrite_links(L"See https://example.com/\u65E5\u672C now", LinkMode::Site) == L"See link to example dot com now");
}

TEST_CASE("links: the rest of a cut link ends where a link ends; the text after it is read") {
    RunState run;
    run.link = true;
    CHECK(rewrite_links(L"5678\u3002\u8C22\u8C22\uFF01\u6211\u4EEC\u660E\u5929\u89C1\u3002", LinkMode::Site, 0, &run) ==
          L"\u3002\u8C22\u8C22\uFF01\u6211\u4EEC\u660E\u5929\u89C1\u3002");
    CHECK_FALSE(run.link);
    run.link = true;
    CHECK(rewrite_links(L"/path\u2014and more", LinkMode::Site, 0, &run) == L"\u2014and more");
    CHECK_FALSE(run.link);
    run.link = true;
    CHECK(rewrite_links(L"stra\u00DFe/x\u00E9", LinkMode::Site, 0, &run).empty());   // letters beyond ASCII: it goes on
    CHECK(run.link);
    CHECK(rewrite_links(L"\u3002", LinkMode::Site, 0, &run) == L"\u3002");
    CHECK_FALSE(run.link);
}

TEST_CASE("links: a leading www is no part of the site name") {
    CHECK(rewrite_links(L"https://www.gov.uk/browse", LinkMode::Site) == L"link to gov dot uk");
    CHECK(rewrite_links(L"see www.gov.uk now", LinkMode::Site) == L"see link to gov dot uk now");
    CHECK(rewrite_links(L"www.ox.ac.uk", LinkMode::Site) == L"link to ox dot ac dot uk");
    CHECK(rewrite_links(L"WWW.Amazon.co.uk", LinkMode::Site) == L"link to amazon dot co dot uk");
    CHECK(rewrite_links(L"https://www.example.com", LinkMode::Site) == L"link to example dot com");
    CHECK(rewrite_links(L"https://www.com", LinkMode::Site) == L"link to www dot com");   // two labels: www is the name
}

TEST_CASE("symbol repeats: a + run after an operand the piece before ended in is said whole") {
    RunState run;
    CHECK(collapse_symbol_repeats(L"use C", &run) == L"use C");
    CHECK(run.operand);
    CHECK(collapse_symbol_repeats(L"++ now", &run) == L"++ now");     // "C++" cut after the C
    CHECK(collapse_symbol_repeats(L"arr[i]", &run) == L"arr[i]");
    CHECK(collapse_symbol_repeats(L"++;", &run) == L"++;");
    CHECK_FALSE(run.operand);                                          // it ends in ';'
    CHECK(collapse_symbol_repeats(L"go ", &run) == L"go ");
    CHECK_FALSE(run.operand);
    CHECK(collapse_symbol_repeats(L"++ x", &run) == L"+ x");           // after a space: a run like any other
    CHECK(collapse_symbol_repeats(L"x", &run) == L"x");
    CHECK(collapse_symbol_repeats(L"", &run).empty());                 // an empty text goes on with the operand
    CHECK(run.operand);
    TextRules rules;
    rules.symbol_repeats = false;
    apply_text_rules(L"C", rules, true, &run);
    CHECK_FALSE(run.operand);                                          // the rule off carries nothing
}

TEST_CASE("no whole word starts after a mark on a letter") {
    // Hindi: a vowel sign is a mark, no letter ("shikar" holds "kar"); Latin: the letter and its accent, decomposed.
    CHECK(apply_replacements(L"\u0936\u093F\u0915\u0930 \u0915\u0930", {{L"\u0915\u0930", L"x", true}}) == L"\u0936\u093F\u0915\u0930 x");
    CHECK(apply_replacements(L"nai\u0308ve ve", {{L"ve", L"x", true}}) == L"nai\u0308ve x");
    CHECK(apply_censor(L"Zoe\u0308fag fag", {L"fag"}, L"bleep") == L"Zoe\u0308fag bleep");
    // A mark on a symbol is no word: U+2764 U+FE0F, the red heart.
    CHECK(apply_replacements(L"\u2764\uFE0Fve", {{L"ve", L"x", true}}) == L"\u2764\uFE0Fx");
    CHECK(apply_replacements(L"nai\u0308ve", {{L"ve", L"x", false}}) == L"nai\u0308x");   // not a whole-word rule
}

TEST_CASE("number rule for the English G2P: one decimal of an amount, feet and inches") {
    const auto g2p = [](const wchar_t* t) { return rewrite_numbers(t, NumberStyle::g2p); };
    CHECK(g2p(L"It costs $1.5 today, not $1,234.5.") == L"It costs $1.50 today, not $1,234.50.");
    CHECK(g2p(L"\u00A33.5 or \u20AC0.5 or $.5") == L"\u00A33.50 or \u20AC0.50 or $.50");
    CHECK(g2p(L"$1.50 $1 $1.555 1.5 #1.5 $1.5M \u00A51.5") == L"$1.50 $1 $1.555 1.5 #1.5 $1.5M \u00A51.5");
    CHECK(g2p(L"From 1914-1918, 1914-18, 1,000-2,000 and 900-1,000.") == L"From 1914 - 1918, 1914 - 18, 1,000 - 2,000 and 900 - 1,000.");
    CHECK(g2p(L"(2020-2020) 1-1,500.5-2") == L"(2020 - 2020) 1 - 1,500.5 - 2");
    // Not years: phone numbers, the later one first, a month
    CHECK(g2p(L"1918-1914") == L"one nine one eight-one nine one four");
    CHECK(g2p(L"555-2000") == L"five five five-two zero zero zero");
    CHECK(g2p(L"1234-5678") == L"one two three four-five six seven eight");
    CHECK(g2p(L"2003-04") == L"two zero zero three-zero four");
    CHECK(g2p(L"1999-12-31") == L"1999-12-31");
    CHECK(g2p(L"He is 5'10\" tall, she 5\u20196\u201D; 6'2.") == L"He is 5 10\" tall, she 5 6\u201D; 6 2.");
    CHECK(g2p(L"the 90's '90s 5' 10 5'10th 5'100") == L"the 90's '90s 5' 10 5'10th 5'100");
    CHECK(rewrite_numbers(L"5'x $1.5") == L"five'x $1.5");
}
