#include <doctest.h>
#include <windows.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include <json.hpp>
#include "bias.h"
#include "paths.h"
#include "speak_plan.h"
#include "text_rules.h"
#include "utf.h"

using namespace kokoro_sapi;

namespace {
BiasDictionary parsed(const char* json) {
    BiasDictionary d;
    std::string err;
    REQUIRE_MESSAGE(parse_bias(json, d, &err), err);
    return d;
}

void write_all(const std::filesystem::path& path, const std::string& text) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

// A JSON escape for code point `cp` (six characters, backslash first), built at run time.
std::string json_escape(unsigned cp) {
    char text[8] = {};
    std::snprintf(text, sizeof text, "%cu%04X", '\\', cp);
    return text;
}
} // namespace

TEST_CASE("bias file parses: terms sorted longest first, case flag, units, patterns") {
    BiasDictionary d; std::string err;
    REQUIRE(parse_bias(R"({"name":"t","title":"T","version":1,"terms":[{"from":"IT","to":"I T"},{"from":"btw","to":"by the way"},{"from":"e.g.","to":"for example"}],"units":{"mg":["milligram","milligrams"]},"patterns":["military_time"]})", d, &err));
    REQUIRE(d.terms.size() == 3);
    CHECK(d.terms[0].from == L"e.g."); CHECK(d.terms[0].exact_case == false);
    CHECK(d.terms[1].from == L"btw"); CHECK(d.terms[2].from == L"IT"); CHECK(d.terms[2].exact_case);
    CHECK(d.units.at(L"mg").plural == L"milligrams"); REQUIRE(d.patterns.size() == 1); CHECK(d.patterns[0] == BiasPattern::MilitaryTime);
    CHECK(d.name == L"t"); CHECK(d.title == L"T"); CHECK(d.units.at(L"mg").singular == L"milligram");
    CHECK_FALSE(parse_bias("{", d, &err)); CHECK_FALSE(err.empty());
    CHECK_FALSE(parse_bias(R"({"name":"t","title":"T","version":1,"terms":[{"from":"x","to":""}],"units":{},"patterns":[]})", d, &err));
}

// What a malformed file is (bias.h), what is ignored, and which of two equal terms stays.
TEST_CASE("bias file: malformed entries are errors that name them; unknown fields are ignored; the first of two equal terms stays") {
    const std::string head = R"({"name":"t","title":"T","version":1,)";
    const std::pair<std::string, const char*> bad[] = {
        {"[1, 2]", "object"},
        {R"({"name":1,"title":"T","version":1,"terms":[],"units":{},"patterns":[]})", "name"},
        {R"({"name":"t","version":1,"terms":[],"units":{},"patterns":[]})", "title"},
        {R"({"name":"t","title":"T","version":2,"terms":[],"units":{},"patterns":[]})", "version"},
        {head + R"("terms":{},"units":{},"patterns":[]})", "terms"},
        {head + R"("terms":[{"from":"ab","to":"a b"},{"to":"no from"}],"units":{},"patterns":[]})", "terms[1]"},
        {head + R"("terms":[{"from":"","to":"x"}],"units":{},"patterns":[]})", "terms[0]"},
        {head + R"("terms":[7],"units":{},"patterns":[]})", "terms[0]"},
        {head + R"("terms":[],"units":{"mg":["milligram"]},"patterns":[]})", "mg"},
        {head + R"("terms":[],"units":{"mg":["milligram",""]},"patterns":[]})", "mg"},
        {head + R"("terms":[],"units":[],"patterns":[]})", "units"},
        {head + R"("terms":[],"units":{},"patterns":["military"]})", "military"},
        {head + R"("terms":[],"units":{},"patterns":"military_time"})", "patterns"},
    };
    for (const auto& [json, names] : bad) {
        BiasDictionary d = parsed(R"({"name":"x","title":"X","version":1,"terms":[{"from":"ab","to":"a b"}],"units":{},"patterns":[]})");
        std::string err;
        CHECK_MESSAGE(!parse_bias(json, d, &err), json);
        CHECK_MESSAGE(err.find(names) != std::string::npos, (json + " -> " + err));
        CHECK(d.empty());   // nothing of a malformed file is kept
        CHECK(d.name.empty());
    }
    BiasDictionary scratch;
    CHECK_FALSE(parse_bias("{", scratch, nullptr));   // no error text asked for
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"future":true,"terms":[{"from":"BP","to":"blood pressure","note":"why"},
        {"from":"bp","to":"any case"},{"from":"BP","to":"bee pee"}],"units":{"mg":["milligram","milligrams"]},"patterns":["money_magnitudes","military_time"]})");
    REQUIRE(d.terms.size() == 2);
    CHECK(d.terms[0].from == L"BP"); CHECK(d.terms[0].to == L"blood pressure");   // the first of the two "BP" entries
    CHECK(d.terms[1].from == L"bp"); CHECK_FALSE(d.terms[1].exact_case);          // another casing is another term, after the exact one
    REQUIRE(d.patterns.size() == 2);
    CHECK(d.patterns[0] == BiasPattern::MoneyMagnitudes); CHECK(d.patterns[1] == BiasPattern::MilitaryTime);   // the file's order
    CHECK_FALSE(d.empty());
    CHECK(BiasDictionary{}.empty());
}

// A malformed file fails with a short message and never crashes the program that speaks: an error text names a value's
// type, or quotes at most 40 characters of a text, never the whole value (json.hpp's dump() recurses: review I1).
TEST_CASE("bias file: a deeply nested or huge value fails cleanly with a short message") {
    const std::string deep = std::string(100000, '[') + std::string(100000, ']');
    const std::string head = R"({"name":"t","title":"T","version":1,)";
    const std::string inputs[] = {
        head + R"("terms":[],"units":{},"patterns":[)" + deep + "]}",
        head + R"("terms":[)" + deep + R"(],"units":{},"patterns":[]})",
        head + R"("terms":[],"units":{"mg":)" + deep + R"(},"patterns":[]})",
        head + R"("terms":[],"units":{},"patterns":[")" + std::string(5000, 'p') + R"("]})",
        head + R"("terms":[{"from":"ab","to":"a b"}],"units":{")" + std::string(5000, 'k') + R"(":["a"]},"patterns":[]})",
    };
    for (const std::string& json : inputs) {
        BiasDictionary d;
        std::string err;
        CHECK_FALSE(parse_bias(json, d, &err));
        CHECK_MESSAGE(err.size() < 120, err.substr(0, 200));
        CHECK(d.empty());
    }
    std::string err;
    BiasDictionary d;
    CHECK_FALSE(parse_bias(head + R"("terms":[],"units":{},"patterns":[)" + deep + "]}", d, &err));
    CHECK(err == "patterns: unknown pattern (an array)");
    CHECK_FALSE(parse_bias(head + R"("terms":[],"units":{},"patterns":[")" + std::string(50, 'p') + R"("]})", d, &err));
    CHECK(err == "patterns: unknown pattern \"" + std::string(40, 'p') + "...\"");
}

// What the loader refuses besides the shape (review m2, m3), as tools/check_bias.py does: a file over 1 MB; a `from`
// with a control character, of more than 40 characters, without a letter or digit, or with whitespace at an end; a
// control character (NUL included) in a `to`, a unit key or a unit's words. The first bad entry is named, and nothing
// of the file is kept.
TEST_CASE("bias file: the loader refuses what the format forbids") {
    const std::string head = R"({"name":"t","title":"T","version":1,"patterns":[],)";
    const std::string terms = head + R"("units":{},"terms":[{"from":"ok","to":"fine"},)";
    const std::pair<std::string, const char*> bad[] = {
        {terms + R"({"from":"a)" + json_escape(1) + R"(b","to":"x"}]})", "terms[1]"},
        {terms + R"({"from":"abcdefghijklmnopqrstuvwxyzabcdefghijklmno","to":"x"}]})", "terms[1]"},   // 41
        {terms + R"({"from":"...","to":"x"}]})", "terms[1]"},
        {terms + R"({"from":" ab","to":"x"}]})", "terms[1]"},
        {terms + R"({"from":"ab ","to":"x"}]})", "terms[1]"},
        {terms + R"({"from":"ab","to":"x)" + json_escape(0) + R"(y"}]})", "terms[1]"},
        {terms + R"({"from":"cd","to":"tab)" + json_escape(9) + R"(here"}]})", "terms[1]"},
        {terms + R"({"from":"ef","to":"del)" + json_escape(0x7F) + R"("}]})", "terms[1]"},
        {head + R"("terms":[],"units":{"mg":["milli)" + json_escape(0) + R"(gram","milligrams"]}})", "mg"},
        {head + R"("terms":[],"units":{"mg":["milligram","milli)" + json_escape(0x85) + R"(grams"]}})", "mg"},
        {head + R"("terms":[],"units":{"m)" + json_escape(7) + R"(g":["a","b"]}})", "units"},
    };
    for (const auto& [json, names] : bad) {
        BiasDictionary d;
        std::string err;
        CHECK_MESSAGE(!parse_bias(json, d, &err), json);
        CHECK_MESSAGE(err.find(names) != std::string::npos, (json + " -> " + err));
        CHECK(d.empty());
    }
    BiasDictionary d;
    std::string err;
    CHECK_MESSAGE(parse_bias(terms + R"({"from":"abcdefghijklmnopqrstuvwxyzabcdefghijklmn","to":"x"},{"from":"C++","to":"C plus plus"},)"
                             R"({"from":"caf)" + json_escape(0xE9) + R"(","to":"coffee"}]})", d, &err), err);   // 40, a letter among signs, a letter beyond ASCII
    CHECK(d.terms.size() == 4);
    // The file: at most 1 MB (the shipped ones are some 20 KB).
    const auto dir = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests";
    std::filesystem::create_directories(dir);
    const auto big = dir / L"bias_big.json";
    const std::string valid = head + R"("units":{},"terms":[{"from":"ok","to":"fine"}]})";
    write_all(big, valid + std::string(1024 * 1024 - valid.size(), ' '));   // exactly 1 MB: fine
    CHECK_MESSAGE(load_bias_file(big.wstring(), d, &err), err);
    write_all(big, valid + std::string(1024 * 1024 - valid.size() + 1, ' '));   // one byte more: refused
    CHECK_FALSE(load_bias_file(big.wstring(), d, &err));
    CHECK(err.find("1 MB") != std::string::npos);
    CHECK(d.empty());
    std::filesystem::remove(big);
}

TEST_CASE("bias terms: whole word, case rule, longest first, each span once") {
    BiasDictionary d; std::string err;
    REQUIRE(parse_bias(R"({"name":"t","title":"T","version":1,"terms":[{"from":"IT","to":"I T"},{"from":"btw","to":"by the way"},{"from":"e.g.","to":"for example"},{"from":"w/o","to":"without"},{"from":"SQL","to":"sequel"},{"from":"SQL Server","to":"sequel server"}],"units":{},"patterns":[]})", d, &err));
    CHECK(apply_bias_terms(L"IT is it", d) == L"I T is it");
    CHECK(apply_bias_terms(L"BTW btw Btw", d) == L"by the way by the way by the way");
    CHECK(apply_bias_terms(L"see e.g. this w/o that", d) == L"see for example this without that");
    CHECK(apply_bias_terms(L"SQL Server and SQL", d) == L"sequel server and sequel");
    CHECK(apply_bias_terms(L"ITEM bits SQLite", d) == L"ITEM bits SQLite");          // whole words only
}

TEST_CASE("bias terms: neighbours in the original text, punctuation, the output is not searched again") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BP","to":"blood pressure"},{"from":"HR","to":"heart rate"},
        {"from":"ab","to":"cd"},{"from":"cd","to":"x"},{"from":".NET","to":"dot net"},{"from":"caf\u00e9","to":"coffee"}],"units":{},"patterns":[]})");
    CHECK(apply_bias_terms(L"BP/HR, (BP) BP.", d) == L"blood pressure/heart rate, (blood pressure) blood pressure.");
    CHECK(apply_bias_terms(L"BP2 2BP xBP BP_x", d) == L"BP2 2BP xBP blood pressure_x");   // a digit or letter touching it: no word
    CHECK(apply_bias_terms(L"ab cd", d) == L"cd x");                                     // "cd" from "ab" is not looked at again
    CHECK(apply_bias_terms(L"ASP.NET and .NET", d) == L"ASP.NET and dot net");            // a letter before the dot
    CHECK(apply_bias_terms(L"CAF\u00C9 caf\u00E9s", d) == L"coffee caf\u00E9s");   // CharUpperBuffW beyond ASCII
    CHECK(apply_bias_terms(L"", d).empty());
    CHECK(apply_bias_terms(L"BP", BiasDictionary{}) == L"BP");
}

// At one position and one length an exact-case term wins over one that matches any casing (controller's amendment 5,
// from the medical research): "PT" is physical therapy, "pt" any other way a patient.
TEST_CASE("bias terms: at the same length an exact-case term comes before an any-case one") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"pt","to":"patient"},{"from":"PT","to":"physical therapy"},
        {"from":"Pt","to":"platinum"},{"from":"zz","to":"any"},{"from":"ZY","to":"exact"},{"from":"ab","to":"a b"},{"from":"pH","to":"p H"}],"units":{},"patterns":[]})");
    REQUIRE(d.terms.size() == 7);
    const wchar_t* const order[] = {L"PT", L"Pt", L"ZY", L"pH", L"ab", L"pt", L"zz"};   // exact ones first ("pH" before "ab"), each kind in ordinal order
    for (size_t i = 0; i < 7; ++i) CHECK(d.terms[i].from == order[i]);
    CHECK(apply_bias_terms(L"PT 12", d) == L"physical therapy 12");
    CHECK(apply_bias_terms(L"pt is stable", d) == L"patient is stable");
    CHECK(apply_bias_terms(L"Pt wire, pT and PT.", d) == L"platinum wire, patient and physical therapy.");
}

// An abbreviation's full stop that ends the text is the sentence's full stop too: it stays after what is said.
TEST_CASE("bias terms: a full stop of the term that ends the sentence stays") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"etc.","to":"et cetera"},{"from":"e.g.","to":"for example"},
        {"from":"U.S.","to":"U.S."},{"from":"BP","to":"blood pressure"}],"units":{},"patterns":[]})");
    CHECK(apply_bias_terms(L"apples, pears, etc.", d) == L"apples, pears, et cetera.");
    CHECK(apply_bias_terms(L"apples, etc. \r\n", d) == L"apples, et cetera. \r\n");
    CHECK(apply_bias_terms(L"etc. and e.g. this", d) == L"et cetera and for example this");   // inside a sentence: said as written
    CHECK(apply_bias_terms(L"(etc.)", d) == L"(et cetera.)");                                  // closing brackets and quotes may follow
    CHECK(apply_bias_terms(L"He said \"etc.\" ", d) == L"He said \"et cetera.\" ");
    CHECK(apply_bias_terms(L"(etc.)) and more, etc.\u201D", d) == L"(et cetera)) and more, et cetera.\u201D");   // more text after: no stop
    CHECK(apply_bias_terms(L"in the U.S.", d) == L"in the U.S.");                              // a `to` that ends in one keeps just that
    CHECK(apply_bias_terms(L"high BP.", d) == L"high blood pressure.");                       // the text's own full stop
}

TEST_CASE("bias units after numbers") {
    BiasDictionary d; std::string err;
    REQUIRE(parse_bias(R"({"name":"t","title":"T","version":1,"terms":[],"units":{"mg":["milligram","milligrams"],"mL":["millilitre","millilitres"],"GB":["gigabyte","gigabytes"]},"patterns":[]})", d, &err));
    CHECK(apply_bias_units(L"take 5mg now", d) == L"take 5 milligrams now");
    CHECK(apply_bias_units(L"1 mg", d) == L"1 milligram");
    CHECK(apply_bias_units(L"0.5mL and 16GB", d) == L"0.5 millilitres and 16 gigabytes");
    CHECK(apply_bias_units(L"5mgx mg 5 ML", d) == L"5mgx mg 5 ML");
}

TEST_CASE("bias units: what a number is, the space, the longest key, singular only for exactly 1") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[],"units":{"km":["kilometre","kilometres"],
        "km/h":["kilometre per hour","kilometres per hour"],"mg":["milligram","milligrams"],"%":["percent","percent"]},"patterns":[]})");
    CHECK(apply_bias_units(L"1mg, 1.0mg, 1.5 mg, 10 mg, 21 mg", d) == L"1 milligram, 1.0 milligrams, 1.5 milligrams, 10 milligrams, 21 milligrams");
    CHECK(apply_bias_units(L"at 60km/h for 2km.", d) == L"at 60 kilometres per hour for 2 kilometres.");   // the longest key first
    CHECK(apply_bias_units(L"x5mg B12mg 5  mg 5mg2", d) == L"x5mg B12mg 5  mg 5mg2");   // glued to a letter, two spaces, a digit after
    CHECK(apply_bias_units(L"2,1mg and 1,000mg", d) == L"2,1 milligrams and 1,000 milligrams");   // the end of a larger number is no 1
    CHECK(apply_bias_units(L"5\u00A0mg 5\u202Fmg 5\u2009mg", d) == L"5 milligrams 5 milligrams 5 milligrams");   // typographic spaces
    CHECK(apply_bias_units(L"(5mg) 5mg/day 50%", d) == L"(5 milligrams) 5 milligrams/day 50 percent");
    CHECK(apply_bias_units(L"5.mg 5.5.5mg", d) == L"5.mg 5.5.5 milligrams");
    CHECK(apply_bias_units(L"", d).empty());
}

// A key that is one ASCII letter (review I3) is a unit only glued to its number: after a space it is a label or a
// direction ("Highway 5 N", "Route 66 W", "Grade 1 A"). A label glued to its number is read ("Table 3W"): accepted.
// Other one-character keys (the ohm sign) may follow a space, as SI writes "10 \u03A9".
TEST_CASE("bias units: a key of one letter only glued to its number") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[],"patterns":[],"units":{"V":["volt","volts"],"W":["watt","watts"],
        "N":["newton","newtons"],"J":["joule","joules"],"x":["time","times"],"y":["year","years"]}})");
    CHECK(apply_bias_units(L"65W, 230V, 15x, 10y, 5N and 1J", d) == L"65 watts, 230 volts, 15 times, 10 years, 5 newtons and 1 joule");
    CHECK(apply_bias_units(L"see Figure 5A", d) == L"see Figure 5A");
    CHECK(apply_bias_units(L"Table 3W", d) == L"Table 3 watts");
    CHECK(apply_bias_units(L"Grade 1 A, Highway 5 N, Route 66 W, the 5 W's, 3 x 4, 2 y", d) == L"Grade 1 A, Highway 5 N, Route 66 W, the 5 W's, 3 x 4, 2 y");
    const BiasDictionary amps = parsed(R"({"name":"t","title":"T","version":1,"terms":[],"patterns":[],"units":{"A":["amp","amps"],")"
                                       "\u03A9" R"(":["ohm","ohms"]}})");
    CHECK(apply_bias_units(L"Grade 1 A, a 5A fuse, 10 \u03A9 and 1\u03A9", amps) == L"Grade 1 A, a 5 amps fuse, 10 ohms and 1 ohm");
}

// What follows a unit key (review m8): an abbreviation's full stop before a word in lower case goes ("5 min. later":
// no sentence ends there); an apostrophe after the key leaves the token as it is ("5 mg's", "the 5 W's").
TEST_CASE("bias units: an abbreviation's full stop before a lowercase word goes, an apostrophe keeps the token") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[],"patterns":[],"units":{"min":["minute","minutes"],
        "mg":["milligram","milligrams"],"W":["watt","watts"]}})");
    CHECK(apply_bias_units(L"5 min. later, 2 min.  then", d) == L"5 minutes later, 2 minutes  then");
    CHECK(apply_bias_units(L"wait 5 min. Then go. 5 min.", d) == L"wait 5 minutes. Then go. 5 minutes.");   // a sentence end stays
    CHECK(apply_bias_units(L"5 min.later 5 min.5", d) == L"5 minutes.later 5 minutes.5");                 // no space: the stop stays
    CHECK(apply_bias_units(L"5 mg's, 5mg\u2019s, 5W's and 5mg' too", d) == L"5 mg's, 5mg\u2019s, 5W's and 5mg' too");
}

TEST_CASE("military time") {
    CHECK(rewrite_military_time(L"meet at 0600") == L"meet at zero six hundred");
    CHECK(rewrite_military_time(L"at 1430") == L"at fourteen thirty");
    CHECK(rewrite_military_time(L"0605") == L"zero six zero five");
    CHECK(rewrite_military_time(L"0015") == L"zero zero fifteen");
    CHECK(rewrite_military_time(L"by 2359") == L"by twenty three fifty nine");
    CHECK(rewrite_military_time(L"0600Z") == L"zero six hundred zulu");
    CHECK(rewrite_military_time(L"0600 hrs") == L"zero six hundred hours");
    CHECK(rewrite_military_time(L"0600hrs, 0700 hours, 0800h") == L"zero six hundred hours, zero seven hundred hours, zero eight hundred hours");
    CHECK(rewrite_military_time(L"2400 1260 600 12345 06:00 1,430 3.1415") == L"2400 1260 600 12345 06:00 1,430 3.1415");
    CHECK(rewrite_military_time(L"in 2026") == L"in 2026");   // no cue: the number rule reads it
    CHECK(rewrite_military_time(L"by 2026") == L"by twenty twenty six");
}

// When a four-digit run is a time (the controller's cue rule, after the review): 0000-0959 always; 1000-2359 only with
// a suffix or a cue one space before it (at, by, until, till, from, to, NLT, NET, before, after, between, around,
// approx, approximately, @); a range when its first number has a leading zero, a cue or a suffix, and both are times.
TEST_CASE("military time: a leading zero, a suffix or a cue makes a time") {
    CHECK(rewrite_military_time(L"2000 troops") == L"2000 troops");
    CHECK(rewrite_military_time(L"at 2000") == L"at twenty hundred");
    CHECK(rewrite_military_time(L"1500 rounds") == L"1500 rounds");
    CHECK(rewrite_military_time(L"by 1430") == L"by fourteen thirty");
    CHECK(rewrite_military_time(L"0600 brief") == L"zero six hundred brief");
    CHECK(rewrite_military_time(L"1430hrs") == L"fourteen thirty hours");
    CHECK(rewrite_military_time(L"0600-0800") == L"zero six hundred-zero eight hundred");
    CHECK(rewrite_military_time(L"1800-2000") == L"1800-2000");
    CHECK(rewrite_military_time(L"from 1800-2000") == L"from eighteen hundred-twenty hundred");
    CHECK(rewrite_military_time(L"1800-2000 hrs") == L"eighteen hundred-twenty hundred hours");
    CHECK(rewrite_military_time(L"in 2026") == L"in 2026");
    CHECK(rewrite_military_time(L"by 2026") == L"by twenty twenty six");
    CHECK(rewrite_military_time(L"At 1200, until 1300, till 1400, from 1500 to 1600, NLT 1700, NET 1800, before 1900, after 2000") ==
          L"At twelve hundred, until thirteen hundred, till fourteen hundred, from fifteen hundred to sixteen hundred, NLT seventeen hundred, "
          L"NET eighteen hundred, before nineteen hundred, after twenty hundred");
    CHECK(rewrite_military_time(L"between 2100, around 2200, approx 2300, approx. 1000, approximately 1100, @ 1200, @1300") ==
          L"between twenty one hundred, around twenty two hundred, approx twenty three hundred, approx. ten hundred, approximately eleven hundred, "
          L"@ twelve hundred, @thirteen hundred");
    // Military's NLT term has said "no later than" by the time the patterns run.
    CHECK(rewrite_military_time(L"no later than 1400, not earlier than 1500, more than 1600") ==
          L"no later than fourteen hundred, not earlier than fifteen hundred, more than 1600");
    CHECK(rewrite_military_time(L"net 1500, NLTX 1500, cat 1500, at  1500, at\n1500, in 1500, (at)1500") == L"net 1500, NLTX 1500, cat 1500, at  1500, at\n1500, in 1500, (at)1500");
}

// Where the brief left the edges open (bias.h): a sentence's full stop or comma may follow, a number glued to a sign,
// a decimal, a time or a date may not; chains read only as ranges; no suffix runs into an abbreviation and no UTC offset
// is a time (review m4, m5).
TEST_CASE("military time: what may touch it, ranges, suffixes in any case") {
    CHECK(rewrite_military_time(L"RTB at 0600. Then at 1200, by 1300; (at 1400) until 1500: done") ==
          L"RTB at zero six hundred. Then at twelve hundred, by thirteen hundred; (at fourteen hundred) until fifteen hundred: done");
    CHECK(rewrite_military_time(L"0000 at 1000 0001") == L"zero zero hundred at ten hundred zero zero zero one");
    CHECK(rewrite_military_time(L"$0600 #0600 No.0600 v:0600 1/0600 at $2000") == L"$0600 #0600 No.0600 v:0600 1/0600 at $2000");
    CHECK(rewrite_military_time(L"0630.5 0630,5 0630:00 0630/31 0630% 0630s A0630") == L"0630.5 0630,5 0630:00 0630/31 0630% 0630s A0630");
    CHECK(rewrite_military_time(L"0600-0800 and 0600-0800Z") == L"zero six hundred-zero eight hundred and zero six hundred-zero eight hundred zulu");
    CHECK(rewrite_military_time(L"call 555-1234 or 1-800-555-1234 on 2026-10-31 or 0600-2400") ==
          L"call 555-1234 or 1-800-555-1234 on 2026-10-31 or 0600-2400");
    CHECK(rewrite_military_time(L"0600HRS 0600 Hours 0600z 0600 Z") == L"zero six hundred hours zero six hundred hours zero six hundred zulu zero six hundred zulu");
    CHECK(rewrite_military_time(L"0600 history 0600Zulu 0600  hrs") == L"zero six hundred history 0600Zulu zero six hundred  hrs");
    CHECK(rewrite_military_time(L"0600hrs.") == L"zero six hundred hours.");
    CHECK(rewrite_military_time(L"0600 H.Q. and 0700h.q. at 1400Z.") == L"zero six hundred H.Q. and 0700h.q. at fourteen hundred zulu.");
    CHECK(rewrite_military_time(L"UTC-0600, GMT+0530, T-0100 and -0600") == L"UTC-0600, GMT+0530, T-0100 and -zero six hundred");
    CHECK(rewrite_military_time(L"").empty());
}

TEST_CASE("money magnitudes") {
    CHECK(rewrite_money_magnitudes(L"raised 250K") == L"raised two hundred fifty thousand");
    CHECK(rewrite_money_magnitudes(L"1.5M users") == L"one point five million users");
    CHECK(rewrite_money_magnitudes(L"$1.5M") == L"one point five million dollars");
    CHECK(rewrite_money_magnitudes(L"\u00A310k") == L"ten thousand pounds");
    CHECK(rewrite_money_magnitudes(L"$3bn and \u20AC2M and \u00A5500m") == L"three billion dollars and two million euros and five hundred million yen");
    CHECK(rewrite_money_magnitudes(L"$1M $1K $1T") == L"one million dollars one thousand dollars one trillion dollars");
    CHECK(rewrite_money_magnitudes(L"$2.50 1,250K M&A 5MB 10km") == L"$2.50 1,250K M&A 5MB 10km");
}

TEST_CASE("money magnitudes: every magnitude, decimals, what may touch the token") {
    CHECK(rewrite_money_magnitudes(L"5k 5K 5m 5M 5mm 5MM 5b 5B 5bn 5T") ==
          L"five thousand five thousand five million five million five million five million five billion five billion five billion five trillion");
    CHECK(rewrite_money_magnitudes(L"$105K, $0.5M; 1.25B. 999k") ==
          L"one hundred five thousand dollars, zero point five million dollars; one point two five billion. nine hundred ninety nine thousand");
    CHECK(rewrite_money_magnitudes(L"5t 5Bn 5BN 5kg 5M2 x5M US$5M 1250K 1.2.3M 2,5M 5.M") == L"5t 5Bn 5BN 5kg 5M2 x5M US$5M 1250K 1.2.3M 2,5M 5.M");
    CHECK(rewrite_money_magnitudes(L"(4K) -$2M 4K TV") == L"(four thousand) -two million dollars four thousand TV");
    CHECK(rewrite_money_magnitudes(L"$ 5M 5M$") == L"$ five million five million$");   // the sign glued to the number only
    CHECK(rewrite_money_magnitudes(L"").empty());
    // The lowercase and British forms (controller's amendment 4), as written.
    CHECK(rewrite_money_magnitudes(L"\u00A32bln, 3mn and 1.2tn") == L"two billion pounds, three million and one point two trillion");
    CHECK(rewrite_money_magnitudes(L"2Bln 3MN 1.2TN 5bl 5bln5") == L"2Bln 3MN 1.2TN 5bl 5bln5");
}

// Units first, so a number keeps the unit its abbreviation is after it ("5 yr" -> "5 years") before a term with the same
// letters takes the abbreviation alone ("yr" -> "year"); terms before the patterns, so a term such as "401k" keeps the
// money pattern off it (controller's amendment 3).
TEST_CASE("apply_bias: units, then terms, then the patterns the dictionary names") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BP","to":"blood pressure"}],
        "units":{"mg":["milligram","milligrams"]},"patterns":["military_time","money_magnitudes"]})");
    CHECK(apply_bias(L"BP at 1430, 5mg, $1.5M", d) == L"blood pressure at fourteen thirty, 5 milligrams, one point five million dollars");
    const BiasDictionary terms_only = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BP","to":"blood pressure"}],"units":{},"patterns":[]})");
    CHECK(apply_bias(L"BP at 1430, 5mg, $1.5M", terms_only) == L"blood pressure at 1430, 5mg, $1.5M");
    CHECK(apply_bias(L"BP at 1430", BiasDictionary{}) == L"BP at 1430");
    const BiasDictionary yr = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"401k","to":"four oh one K"},{"from":"yr","to":"year"}],
        "units":{"yr":["year","years"],"mg":["milligram","milligrams"],"mg/dL":["milligram per decilitre","milligrams per decilitre"]},"patterns":["money_magnitudes"]})");
    CHECK(apply_bias(L"5 yr, 1 yr, per yr", yr) == L"5 years, 1 year, per year");
    CHECK(apply_bias(L"my 401k, 401K and 250k", yr) == L"my four oh one K, four oh one K and two hundred fifty thousand");
    CHECK(apply_bias(L"90 mg/dL and 5mg", yr) == L"90 milligrams per decilitre and 5 milligrams");   // the longest key at a position
    // A number glued to a currency sign is an amount, never a measurement: Common's "mm" (millimetres) under Financial
    // leaves "$5mm" to the money pattern.
    const BiasDictionary money = merge_bias(parsed(R"({"name":"common","title":"Common","version":1,"terms":[],"units":{"mm":["millimetre","millimetres"],
        "GB":["gigabyte","gigabytes"]},"patterns":[]})"), parsed(R"({"name":"financial","title":"Financial","version":1,"terms":[],"units":{},"patterns":["money_magnitudes"]})"));
    CHECK(apply_bias(L"$5mm, \u20AC2mm and 5mm", money) == L"five million dollars, two million euros and 5 millimetres");
    CHECK(apply_bias_units(L"$16GB #5mm", money) == L"$16GB #5 millimetres");
}

// Common is the base of every other bias (controller's amendment 1): the field's entries over Common's.
TEST_CASE("merge_bias: the field's terms and units win, Common's others still apply, the patterns are the field's") {
    const BiasDictionary common = parsed(R"({"name":"common","title":"Common","version":1,"terms":[{"from":"AC","to":"air conditioning"},
        {"from":"SQL Server","to":"S Q L server"},{"from":"btw","to":"by the way"}],"units":{"km":["kilometre","kilometres"],"m":["metre","metres"]},
        "patterns":["money_magnitudes"]})");
    const BiasDictionary field = parsed(R"({"name":"engineering","title":"Engineering","version":1,"terms":[{"from":"AC","to":"alternating current"},
        {"from":"DC","to":"direct current"},{"from":"SQL","to":"sequel"}],"units":{"m":["meter","meters"],"Hz":["hertz","hertz"]},"patterns":["military_time"]})");
    const BiasDictionary merged = merge_bias(common, field);
    CHECK(merged.name == L"engineering");
    CHECK(merged.title == L"Engineering");
    REQUIRE(merged.terms.size() == 5);   // AC once
    CHECK(merged.terms[0].from == L"SQL Server");   // still longest first
    CHECK(apply_bias(L"AC and DC, btw: SQL Server or SQL", merged) == L"alternating current and direct current, by the way: S Q L server or sequel");
    REQUIRE(merged.units.size() == 3);
    CHECK(merged.units.at(L"m").plural == L"meters");
    CHECK(merged.units.at(L"km").plural == L"kilometres");
    CHECK(merged.units.at(L"Hz").singular == L"hertz");
    REQUIRE(merged.patterns.size() == 1);
    CHECK(merged.patterns[0] == BiasPattern::MilitaryTime);
    CHECK(apply_bias(L"5m, 2km at 1430 for $1M", merged) == L"5 meters, 2 kilometres at fourteen thirty for $1M");
    const BiasDictionary over_nothing = merge_bias(BiasDictionary{}, field);
    CHECK(over_nothing.terms.size() == 3);
    CHECK(merge_bias(common, BiasDictionary{}).patterns.empty());
}

// espeak-ng reads a standalone capital "A" as the article: "A P R" would be said "uh P R" (controller's amendment 2).
TEST_CASE("bias file: a capital A on its own in what is said becomes eh, which the voices read as the letter") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"APR","to":"A P R"},{"from":"pps","to":"a share"},
        {"from":"EH","to":"eh"},{"from":"AA","to":"A A"},{"from":"AWS","to":"AWS"},{"from":"A-1","to":"A-one"},{"from":"PA","to":"P A"}],
        "units":{"q":["A q","A qs"]},"patterns":[]})");
    const auto to_of = [&d](const wchar_t* from) {
        for (const BiasTerm& t : d.terms)
            if (t.from == from) return t.to;
        return std::wstring(L"(none)");
    };
    CHECK(to_of(L"APR") == L"eh P R");
    CHECK(to_of(L"pps") == L"a share");     // the small a is the article
    CHECK(to_of(L"EH") == L"eh");
    CHECK(to_of(L"AA") == L"eh eh");
    CHECK(to_of(L"AWS") == L"AWS");         // a letter inside a word is no letter alone
    CHECK(to_of(L"A-1") == L"A-one");       // only spaces and the ends bound it
    CHECK(to_of(L"PA") == L"P eh");
    CHECK(d.units.at(L"q").singular == L"eh q");
    CHECK(d.units.at(L"q").plural == L"eh qs");
    CHECK(apply_bias(L"APR 5q", d) == L"eh P R 5 eh qs");
}

TEST_CASE("the seven biases, their titles and names read leniently") {
    REQUIRE(bias_names().size() == 7);
    REQUIRE(bias_titles().size() == 7);
    const wchar_t* const names[] = {L"none", L"common", L"computers", L"medical", L"engineering", L"financial", L"military"};
    const wchar_t* const titles[] = {L"None", L"Common", L"Computers", L"Medical", L"Engineering", L"Financial", L"Military"};
    for (size_t i = 0; i < 7; ++i) {
        CHECK(bias_names()[i] == names[i]);
        CHECK(bias_titles()[i] == titles[i]);
        CHECK(normalize_bias_name(names[i]) == names[i]);
        CHECK(normalize_bias_name(titles[i]) == names[i]);
    }
    CHECK(normalize_bias_name(L"MILITARY") == L"military");
    CHECK(normalize_bias_name(L"nonsense") == L"common");
    CHECK(normalize_bias_name(L"") == L"common");
    CHECK(normalize_bias_name(L" medical") == L"common");
    CHECK(bias_file(L"C:\\Program Files\\Kokoro TTS", L"medical") == L"C:\\Program Files\\Kokoro TTS\\bias\\medical.json");
}

TEST_CASE("spoken_texts hands the dictionary to every piece") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BP","to":"blood pressure"}],"units":{},"patterns":[]})");
    PlanItem item;
    item.text = L"BP 120. BP 90.";
    item.src_length = static_cast<ULONG>(item.text.size());
    const auto steps = build_steps({item}, 200);
    REQUIRE(steps.size() == 2);
    const auto said = spoken_texts(steps, TextRules{}, true, &d);
    CHECK(said[0] == L"blood pressure 120.");   // the English G2P reads the number (NumberStyle::g2p)
    CHECK(said[1] == L"blood pressure 90.");
    CHECK(spoken_texts(steps, TextRules{}, true)[0] == L"BP 120.");
}

// What the engine keeps (controller's amendment 1): for a field bias, Common's dictionary with the field's over it, made
// again when either file changes. A missing file adds nothing; a file that is there but cannot be read keeps its last
// good dictionary, if it had one (review m9). Each problem is said once for each state a file is found in.
// A sentence that ends in a dotted term keeps its end with the bias on (confirmation review I-1): the splitter ends the
// piece at "Corp." before a capital, and the term's full stop stays at the end of the piece.
TEST_CASE("spoken_texts: a sentence that ends in a dotted term keeps its full stop") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"Corp.","to":"corporation"},{"from":"a.m.","to":"A M"},
        {"from":"etc.","to":"et cetera"}],"units":{},"patterns":[]})");
    const auto said_of = [&d](const wchar_t* text) {
        PlanItem item;
        item.text = text;
        item.src_length = static_cast<ULONG>(item.text.size());
        return spoken_texts(build_steps({item}, 200), TextRules{}, true, &d);
    };
    CHECK(said_of(L"He works for Acme Corp. Then he left.") == std::vector<std::wstring>{L"He works for Acme corporation.", L"Then he left."});
    CHECK(said_of(L"Meet at 9 a.m. Then we go.") == std::vector<std::wstring>{L"Meet at 9 eh M.", L"Then we go."});
    CHECK(said_of(L"pens, paper, etc. We start at 9.") == std::vector<std::wstring>{L"pens, paper, et cetera.", L"We start at 9."});
    CHECK(said_of(L"Acme Corp. is big, see you at 9 a.m. tomorrow.") == std::vector<std::wstring>{L"Acme corporation is big, see you at 9 eh M tomorrow."});
}

TEST_CASE("BiasCache: Common under the field, both files followed, each problem said once") {
    const auto install = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests" / L"bias_cache";
    std::filesystem::remove_all(install);
    std::filesystem::create_directories(install / L"bias");
    const auto common = install / L"bias" / L"common.json";
    const auto medical = install / L"bias" / L"medical.json";
    const std::string head = R"({"title":"T","version":1,"units":{},"patterns":[],)";
    const std::string common_1 = head + R"("name":"common","terms":[{"from":"BP","to":"bee pee"},{"from":"btw","to":"by the way"}]})";
    const std::string common_2 = head + R"("name":"common","terms":[{"from":"BP","to":"bee pee"},{"from":"btw","to":"by-the-way"}]})";
    const std::string medical_1 = head + R"("name":"medical","terms":[{"from":"BP","to":"blood pressure"}]})";
    const std::wstring dir = install.wstring();
    BiasCache cache;
    std::string problem = "stale";
    CHECK(cache.current(dir, L"none", problem) == nullptr);
    CHECK(problem.empty());
    CHECK(cache.current(dir, L"medical", problem) == nullptr);   // neither file
    CHECK(problem.find("common.json") != std::string::npos);
    CHECK(problem.find("medical.json") != std::string::npos);
    CHECK(cache.current(dir, L"medical", problem) == nullptr);
    CHECK(problem.empty());                                       // said once
    write_all(common, common_1);
    const BiasDictionary* d = cache.current(dir, L"medical", problem);
    REQUIRE(d != nullptr);                                        // Common alone while the field's file is missing
    CHECK(problem.empty());                                       // medical.json is still missing: said before
    CHECK(apply_bias(L"BP btw", *d) == L"bee pee by the way");
    write_all(medical, medical_1);
    d = cache.current(dir, L"Medical", problem);
    REQUIRE(d != nullptr);
    CHECK(problem.empty());
    CHECK(d->name == L"medical");
    CHECK(apply_bias(L"BP btw", *d) == L"blood pressure by the way");   // the field's BP wins, Common's btw stays
    const BiasDictionary* c = cache.current(dir, L"common", problem);
    REQUIRE(c != nullptr);
    CHECK(apply_bias(L"BP btw", *c) == L"bee pee by the way");          // Common alone
    d = cache.current(dir, L"medical", problem);                        // each bias kept apart
    REQUIRE(d != nullptr);
    CHECK(apply_bias(L"BP btw", *d) == L"blood pressure by the way");
    Sleep(20);   // so the last-write time differs
    write_all(common, common_2);
    d = cache.current(dir, L"medical", problem);
    REQUIRE(d != nullptr);
    CHECK(apply_bias(L"BP btw", *d) == L"blood pressure by-the-way");   // Common changed: merged again
    Sleep(20);
    write_all(medical, "{");
    d = cache.current(dir, L"medical", problem);
    REQUIRE(d != nullptr);
    CHECK(problem.find("medical.json") != std::string::npos);           // malformed: said
    CHECK(apply_bias(L"BP btw", *d) == L"blood pressure by-the-way");   // and its last good dictionary stays
    CHECK(cache.current(dir, L"medical", problem) != nullptr);
    CHECK(problem.empty());
    CHECK(cache.current(dir, L"military", problem) != nullptr);         // another field, its file missing: Common
    CHECK(problem.find("military.json") != std::string::npos);
    CHECK(problem.find("common.json") == std::string::npos);
    write_all(install / L"bias" / L"engineering.json", "{");
    d = cache.current(dir, L"engineering", problem);                    // malformed from the start: nothing to keep
    REQUIRE(d != nullptr);
    CHECK(problem.find("engineering.json") != std::string::npos);
    CHECK(apply_bias(L"BP btw", *d) == L"bee pee by-the-way");
    std::filesystem::remove(common);
    std::filesystem::remove(medical);
    CHECK(cache.current(dir, L"medical", problem) == nullptr);          // both gone: no bias, nothing kept
    CHECK(problem.find("common.json") != std::string::npos);
    CHECK(problem.find("medical.json") != std::string::npos);           // missing now, malformed before: a new state
    std::filesystem::remove_all(install);
}

// Another install folder (review m10): nothing kept for the first is taken for the second, even when its files carry the
// same last-write times (the stage and the installer copy the dictionaries with their times).
TEST_CASE("BiasCache: another install folder starts afresh") {
    const auto root = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests" / L"bias_cache_folders";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / L"one" / L"bias");
    std::filesystem::create_directories(root / L"two" / L"bias");
    const std::string head = R"({"name":"common","title":"Common","version":1,"units":{},"patterns":[],"terms":)";
    write_all(root / L"one" / L"bias" / L"common.json", head + R"([{"from":"BP","to":"bee pee"}]})");
    write_all(root / L"two" / L"bias" / L"common.json", head + R"([{"from":"BP","to":"blood pressure"}]})");
    std::filesystem::last_write_time(root / L"two" / L"bias" / L"common.json", std::filesystem::last_write_time(root / L"one" / L"bias" / L"common.json"));
    BiasCache cache;
    std::string problem;
    const BiasDictionary* d = cache.current((root / L"one").wstring(), L"common", problem);
    REQUIRE(d != nullptr);
    CHECK(apply_bias(L"BP", *d) == L"bee pee");
    d = cache.current((root / L"two").wstring(), L"common", problem);
    REQUIRE(d != nullptr);
    CHECK(apply_bias(L"BP", *d) == L"blood pressure");
    std::filesystem::remove_all(root);
}

// The dictionaries shipped in data/bias (Task 15 research), as the engine loads them from {app}\bias: each parses, is the
// bias its file is named after, has terms, and no two of its terms share a `from` (the parser would keep only the first:
// the file's list and the parsed one have the same length); only Military and Financial switch a pattern on, theirs.
TEST_CASE("every shipped dictionary loads and is sane") {
    const std::filesystem::path dir = std::filesystem::path(TEST_REPO_ROOT) / L"data" / L"bias";
    for (size_t k = 0; k < bias_names().size(); ++k) {
        const std::wstring& name = bias_names()[k];
        if (name == L"none") continue;
        const std::filesystem::path file = dir / (name + L".json");
        BiasDictionary d; std::string err;
        REQUIRE_MESSAGE(load_bias_file(file.wstring(), d, &err), err);
        CHECK(d.name == name); CHECK_FALSE(d.terms.empty());
        CHECK(d.title == bias_titles()[k]);
        std::ifstream in(file, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        const nlohmann::json raw = nlohmann::json::parse(bytes, nullptr, false);
        REQUIRE(raw.is_object());
        CHECK_MESSAGE(raw.at("terms").size() == d.terms.size(), (to_utf8(name) + ": a `from` appears twice"));   // every `to` is non-empty: load refuses an empty one
        std::vector<BiasPattern> patterns;
        if (name == L"military") patterns = {BiasPattern::MilitaryTime};
        if (name == L"financial") patterns = {BiasPattern::MoneyMagnitudes};
        CHECK(d.patterns == patterns);
    }
}

// The term index (BiasTermIndex) only narrows which terms are tried at a position: with it, apply_bias_terms says what a
// search of every term in turn says (a dictionary without an index, its count unlike its terms'), for every shipped
// dictionary merged over Common as the engine has them, on every term's `from` in other casings and surroundings.
TEST_CASE("the term index finds what a search of every term finds") {
    const std::filesystem::path dir = std::filesystem::path(TEST_REPO_ROOT) / L"data" / L"bias";
    BiasDictionary common; std::string err;
    REQUIRE_MESSAGE(load_bias_file((dir / L"common.json").wstring(), common, &err), err);
    for (const std::wstring& name : bias_names()) {
        if (name == L"none") continue;
        BiasDictionary field;
        REQUIRE_MESSAGE(load_bias_file((dir / (name + L".json")).wstring(), field, &err), err);
        const BiasDictionary indexed = name == L"common" ? common : merge_bias(common, field);
        REQUIRE(indexed.term_index.count == indexed.terms.size());   // the index is the one used
        BiasDictionary searched = indexed;
        searched.term_index = BiasTermIndex{};                       // count 0: every term in turn
        std::wstring all;
        size_t checked = 0;
        for (const BiasTerm& t : indexed.terms) {
            std::wstring lower = t.from, upper = t.from;
            for (wchar_t& c : lower) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
            for (wchar_t& c : upper) if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
            for (const std::wstring& w : {t.from, lower, upper}) {
                for (const std::wstring& text : {w, L"see " + w + L" now", L"(" + w + L").", L"x" + w, w + L"x", w + L"\u0301 ok", w + w}) {
                    CHECK_MESSAGE(apply_bias_terms(text, indexed) == apply_bias_terms(text, searched), to_utf8(name + L": " + text));
                    ++checked;
                }
            }
            all += t.from + L", ";
        }
        CHECK(apply_bias_terms(all, indexed) == apply_bias_terms(all, searched));
        CHECK(checked > 1000);
    }
    // Terms changed afterwards: searched one by one until indexed again, then found through the index.
    BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":"BP","to":"blood pressure"}],"units":{},"patterns":[]})");
    d.terms.push_back({L"hr", L"heart rate", false, L"HR"});
    CHECK(apply_bias_terms(L"BP and hr", d) == L"blood pressure and heart rate");
    index_bias_terms(d);
    CHECK(d.term_index.count == 2);
    CHECK(apply_bias_terms(L"BP and HR", d) == L"blood pressure and heart rate");
}

TEST_CASE("money magnitudes: a decimal point with no digit before it") {
    CHECK(rewrite_money_magnitudes(L"a .5M grant") == L"a point five million grant");
    CHECK(rewrite_money_magnitudes(L"raised $.5M today") == L"raised point five million dollars today");
    CHECK(rewrite_money_magnitudes(L".25bn (\u20AC.5k)") == L"point two five billion (point five thousand euros)");
    CHECK(rewrite_money_magnitudes(L"1.2.5M 2,.5M $.50 .5MB") == L"1.2.5M 2,.5M $.50 .5MB");   // part of a larger number; no magnitude
}

TEST_CASE("bias units: a fraction after a point with no digit before it is no 1") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[],"units":{"mg":["milligram","milligrams"]},"patterns":[]})");
    CHECK(apply_bias_units(L"Take .1 mg daily", d) == L"Take .1 milligrams daily");
    CHECK(apply_bias_units(L".1mg (.1mg)", d) == L".1 milligrams (.1 milligrams)");
    CHECK(apply_bias_units(L"1 mg, 3.1 mg", d) == L"1 milligram, 3.1 milligrams");
    CHECK(apply_bias_units(L"5 mg,1 mg", d) == L"5 milligrams,1 milligram");   // a comma after a word: a list, not a decimal
}

TEST_CASE("bias terms: a term that starts with a full stop does not match after an amount sign") {
    const BiasDictionary d = parsed(R"({"name":"t","title":"T","version":1,"terms":[{"from":".50","to":"fifty"},{"from":".45","to":"forty five"}],"units":{},"patterns":[]})");
    CHECK(apply_bias_terms(L"It cost $.50 each", d) == L"It cost $.50 each");
    CHECK(apply_bias_terms(L"\u00A3.50 \u20AC.45 \u00A5.50 #.50", d) == L"\u00A3.50 \u20AC.45 \u00A5.50 #.50");
    CHECK(apply_bias_terms(L"a .50 cal and a .45, ($.45)", d) == L"a fifty cal and a forty five, ($.45)");
}

TEST_CASE("no bias term starts after a mark on a letter") {
    BiasDictionary d;
    REQUIRE(parse_bias(R"({"name":"x","title":"X","version":1,"terms":[{"from":"hd","to":"H D"}],"units":{},"patterns":[]})", d, nullptr));
    CHECK(apply_bias_terms(L"Mu\u0308hd hd", d) == L"Mu\u0308hd H D");
}

TEST_CASE("BiasCache: a file another program holds is tried again though it does not change") {
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring root = std::wstring(temp) + L"kokoro_bias_held_" + std::to_wstring(GetCurrentProcessId()), dir = root + L"\\bias";
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring path = dir + L"\\common.json";
    const char text[] = R"({"name":"common","title":"Common","version":1,"terms":[{"from":"hd","to":"H D"}],"units":{},"patterns":[]})";
    const HANDLE held = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    WriteFile(held, text, sizeof text - 1, &written, nullptr);
    const FILETIME time{0x10000000, 0x01D90000};   // closing the file does not change it
    SetFileTime(held, nullptr, nullptr, &time);
    BiasCache cache;
    std::string problem;
    CHECK(cache.current(root, L"common", problem) == nullptr);
    CHECK_FALSE(problem.empty());
    CHECK(cache.current(root, L"common", problem) == nullptr);
    CHECK(problem.empty());   // said once
    CloseHandle(held);
    const BiasDictionary* d = cache.current(root, L"common", problem);
    REQUIRE(d != nullptr);
    CHECK(d->terms.size() == 1);
    CHECK(problem.empty());
    CHECK(cache.current(root, L"common", problem) == d);
    DeleteFileW(path.c_str());
    RemoveDirectoryW(dir.c_str());
    RemoveDirectoryW(root.c_str());
}
