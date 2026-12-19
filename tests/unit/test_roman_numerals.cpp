// The speech text rule for Roman numerals (spec 3.4c, layer 2): heading words, rulers, the intravenous IV, titles.
// The table holds every sentence of the research note's "Sentences for testing"
// (docs/research/roman/2026-11-13-roman-numerals.md, numbered R1..R99 below) with the exact text the rule writes, and
// the details of the brief (.superpowers/sdd/task-24-brief.md).
#include <doctest.h>
#include <filesystem>
#include <string>
#include "bias.h"
#include "roman_numerals.h"
#include "text_rules.h"
#include "utf.h"
using namespace kokoro_sapi;

namespace {
struct Case { const wchar_t* in; const wchar_t* out; };   // out == nullptr: the text stays as written

void check_table(const Case* cases, size_t count) {
    for (size_t k = 0; k < count; ++k) {
        const std::wstring want = cases[k].out ? cases[k].out : cases[k].in;
        const std::wstring got = rewrite_roman_numerals(cases[k].in);
        const std::string message = to_utf8(cases[k].in) + "  ->  " + to_utf8(got) + "  (wanted " + to_utf8(want) + ")";
        CHECK_MESSAGE(got == want, message);
    }
}
template <size_t N> void check_table(const Case (&cases)[N]) { check_table(cases, N); }
} // namespace

TEST_CASE("roman numerals: heading words become digits") {
    const Case cases[] = {
        {L"Chapter IV begins on page nine.", L"Chapter 4 begins on page nine."},                       // R1
        {L"World War I ended in 1918.", L"World War 1 ended in 1918."},                                 // R2
        {L"World War II followed.", L"World War 2 followed."},                                          // R3 (the rule, before layer 1)
        {L"Super Bowl LVIII was in Las Vegas.", L"Super Bowl 58 was in Las Vegas."},                    // R4
        {L"Super Bowl X was in 1976.", L"Super Bowl 10 was in 1976."},                                  // R5
        {L"See Part V for details.", L"See Part 5 for details."},                                       // R6
        {L"Title IX protects students.", L"Title 9 protects students."},                                // R7
        {L"Title X funds clinics.", L"Title 10 funds clinics."},                                        // R8
        {L"She read Book I twice.", L"She read Book 1 twice."},                                         // R9
        {L"Act I, Scene V is short.", L"Act 1, Scene 5 is short."},                                     // R10
        {L"Phase I trials began.", L"Phase 1 trials began."},                                           // R11
        {L"Stage IV cancer.", L"Stage 4 cancer."},                                                      // R12
        {L"Level I trauma centre.", L"Level 1 trauma centre."},                                         // R14
        {L"Division I basketball.", L"Division 1 basketball."},                                         // R15
        {L"Amendment X.", L"Amendment 10."},                                                            // R16
        {L"Canto V.", L"Canto 5."},                                                                     // R17
        {L"Schedule I drugs.", L"Schedule 1 drugs."},                                                   // R18
        {L"WrestleMania X was in 1994.", L"WrestleMania 10 was in 1994."},                              // R19
        {L"Episode V is the best.", L"Episode 5 is the best."},                                         // R20
        {L"Mk I Spitfire.", L"Mk 1 Spitfire."},                                                         // R21
        {L"Vol. V of the set.", L"Vol. 5 of the set."},                                                 // R22
        {L"WORLD WAR I", L"WORLD WAR 1"},                          // a capital first letter, in capitals
        {L"Volume V", L"Volume 5"},                                // a single V with the capital, as I and X
        {L"see part VI for details", L"see part 6 for details"},   // two letters need no capital
        {L"Chapter V. The Journey", L"Chapter 5. The Journey"},    // no initial exception for headings
        {L"Chapter XLII", L"Chapter 42"},                          // values up to 89
        {L"Chapter LXXXIX ends", L"Chapter 89 ends"},
        {L"WrestleMania XL", L"WrestleMania 40"},
        {L"Vol IV", L"Vol 4"},
        {L"Mk II tanks", L"Mk 2 tanks"},
        {L"Super Bowl X", L"Super Bowl 10"},             // one space or one no-break space between words
        {L"Part I A New Hope", L"Part 1 A New Hope"},              // a single A or I after is no spelled word
        {L"Chapter V I describe", L"Chapter 5 I describe"},
        {L"Book I, read it twice", L"Book 1, read it twice"},      // a comma: no word after for the pronoun list
        {L"Book I  read it twice", L"Book 1  read it twice"},      // two spaces after: no word after either
        {L"Chapter IV", L"Chapter 4"},                   // a non-breaking space separates words too
        {L"the Super Bowl LVIII's halftime show", L"the Super Bowl 58's halftime show"},   // a possessive stays
        {L"Chapter IV’s end", L"Chapter 4’s end"},
        {L"(Chapter IV)", L"(Chapter 4)"},
        {L"\"Chapter IV\"", L"\"Chapter 4\""},
        {L"'Chapter IV'", L"'Chapter 4'"},                         // an opening quote is no part of the word
        {L"Chapter IV: then Part II! Or Part III? Part IV; Part V]", L"Chapter 4: then Part 2! Or Part 3? Part 4; Part 5]"},
        {L"Chapter IV Part II", L"Chapter 4 Part 2"},              // two numerals in a row: each judged on the text as it came
        {L"Chapter IV” said", L"Chapter 4” said"},       // a closing quote
        {L"Chapter IV' said", L"Chapter 4' said"},
        {L"{Chapter IV}", L"{Chapter 4}"},                         // the closing form of each opening bracket
        {L"<Chapter IV>", L"<Chapter 4>"},
        {L"[Chapter IV]", L"[Chapter 4]"},
        {L"Chapter IV begins", L"Chapter 4 begins"},     // a no-break space after the numeral
        {L"Column  Chapter IV", L"Column  Chapter 4"},             // a phrase may begin after two spaces
        // The pronoun guard only after a one-word heading (1.6c): after a heading phrase of two or more words a
        // single I is the numeral whatever follows.
        {L"World War I took four years.", L"World War 1 took four years."},
        {L"World War I saw the first tanks.", L"World War 1 saw the first tanks."},
        {L"Super Bowl I made history.", L"Super Bowl 1 made history."},
        {L"WORLD WAR I NEVER ENDED", L"WORLD WAR 1 NEVER ENDED"},
        {L"In this Episode I sing.", L"In this Episode 1 sing."},  // an accepted miss: a verb the list does not hold
    };
    check_table(cases);
}

TEST_CASE("roman numerals: what is no heading numeral") {
    const Case cases[] = {
        {L"In part I agree with him.", nullptr},                   // R23: the pronoun after a heading word in lower case
        {L"The chapter I wrote is short.", nullptr},               // R24
        {L"Vitamin C is good for you.", nullptr},                  // R25: a single C, D, L or M is never a numeral
        {L"Schedule C is a tax form.", nullptr},                   // R26
        {L"Part D covers drugs.", nullptr},                        // R27
        {L"Appendix L lists the files.", nullptr},                 // R28
        {L"Exhibit X was a knife.", nullptr},                      // R29
        {L"Generation X grew up in the 1980s.", nullptr},          // R30
        {L"Model X is a car.", nullptr},                           // R31
        {L"I told Mark I was leaving.", nullptr},                  // R32
        {L"Plan X failed.", nullptr},                              // R33
        {L"The book I read was long.", nullptr},                   // R34
        {L"Brand X is cheaper.", nullptr},                         // R35
        {L"Washington DC is the capital.", nullptr},               // R36: DC is 600 in strict form, after no listed word
        {L"Susan V sent the file.", nullptr},                      // R37
        {L"Class X felony.", nullptr},                             // R38
        {L"reach level X to unlock it", nullptr},                  // a single X after a heading word in lower case
        {L"see part V for details", nullptr},                      // a single V too (1.6b)
        {L"an ideal gas with pressure P, volume V and temperature T", nullptr},
        {L"Type I diabetes.", nullptr},                            // R13: "type" is no heading word (1.6b)
        {L"Category V hurricane", nullptr},                        // nor is "category"
        {L"Mk. II tanks", nullptr},                                // nor is "mk." (the splitter ends a piece after it)
        {L"Chapter MCMXCIX", nullptr},                             // 90 and more after a heading word
        {L"Chapter MMMCMXCIX ends", nullptr},
        {L"Chapter XC", nullptr},
        {L"Psalm CXIX", nullptr},
        {L"Book CD", nullptr},
        {L"Section DC", nullptr},
        {L"Super Bowl C", nullptr},
        {L"Level I D", nullptr},                                   // a spelled word: a single capital letter after
        {L"Category I D", nullptr},
        {L"Scene X Y", nullptr},
        {L"Part V X", nullptr},
        {L"Super  Bowl  X", nullptr},                              // exactly one space: two end the context
        {L"Chapter  IV", nullptr},
        {L"Chapter   IV", nullptr},
        {L"Title  I Am Legend", nullptr},                          // NVDA's two spaces between a header and a cell
        {L"World  War II", nullptr},
        // A space plus a no-break space: two gaps, as two spaces are. Pins that the no-break space counts in the
        // "exactly one gap" test too, not only as a gap of its own.
        {L"Chapter \u00A0IV", nullptr},
        {L"Chapter\nIV", nullptr},
        {L"Chapter\r\nIV", nullptr},
        // The pronoun: a listed word after a single I, after a heading phrase of one word (1.6c).
        {L"The Best Book I Read This Year", nullptr},
        {L"In this Part I argue that the rule is wrong.", nullptr},
        {L"In this Chapter I show how it works.", nullptr},        // a base-form verb (the list, 1.6c)
        {L"Book I ordered arrived today.", nullptr},
        {L"Act I think is best.", nullptr},
        {L"THE LEVEL I NEVER BEAT", nullptr},                      // the word after is compared in lower case
        {L"Episode I made me cry.", nullptr},                      // an accepted miss: the numeral is meant here
        {L"Part I also covers the basics.", nullptr},              // the same accepted miss
        {L"Section M", nullptr},
        {L"Chapter IIII", nullptr},                                // not strict modern form
        {L"Chapter VX", nullptr},
        {L"Chapter IC", nullptr},
        {L"Chapter MMMM", nullptr},
        {L"Chapter IV-A", nullptr},                                // a hyphen on either side
        {L"Chapter-IV", nullptr},
        {L"Chapter IVa", nullptr},                                 // a letter or digit on either side
        {L"Chapter IV2", nullptr},
        {L"Chapter 2IV", nullptr},
        {L"Chapter IV's2", nullptr},
        {L"Chapter IV'x", nullptr},
        {L"Chapter iv", nullptr},                                  // lower case is no numeral (layer 1 reads it)
        {L"Chapter Iv", nullptr},
        {L"Chapter. IV", nullptr},                                 // "chapter." is no entry
        {L"Chapter\tIV", nullptr},                                 // only a space separates the words
        {L"Chapter, IV", nullptr},
        {L"Chapter “IV”", nullptr},                      // the quote stands between the word and the numeral
        {L"Chapters IV", nullptr},
        {L"Superbowl X", nullptr},
        {L"Chapter IV—the end", nullptr},                     // an em dash after it is none of the allowed
    };
    check_table(cases);
}

TEST_CASE("roman numerals: rulers become \"the\" and an ordinal") {
    const Case cases[] = {
        {L"Henry VIII had six wives.", L"Henry the eighth had six wives."},                   // R60
        {L"Louis XIV built Versailles.", L"Louis the fourteenth built Versailles."},          // R61
        {L"Elizabeth II died in 2022.", L"Elizabeth the second died in 2022."},               // R62
        {L"John Paul II visited Poland.", L"John Paul the second visited Poland."},           // R63
        {L"Pius X was canonised.", L"Pius the tenth was canonised."},                         // R64
        {L"Frederik X is king of Denmark.", L"Frederik the tenth is king of Denmark."},       // R65
        {L"Rama X is king of Thailand.", L"Rama the tenth is king of Thailand."},             // R66
        {L"Harald V is king of Norway.", L"Harald the fifth is king of Norway."},             // R67
        {L"Charles III was crowned in 2023.", L"Charles the third was crowned in 2023."},     // R68
        {L"Pope Leo XIV spoke today.", L"Pope Leo the fourteenth spoke today."},              // R69
        {L"Queen Elizabeth I ruled in 1600.", L"Queen Elizabeth the first ruled in 1600."},   // R70
        {L"King Charles I was beheaded.", L"King Charles the first was beheaded."},           // R71
        {L"Charles I's head fell.", L"Charles the first's head fell."},                       // R72
        {L"Pope Francis I spoke.", L"Pope Francis the first spoke."},                         // R73 with another verb
        // No pronoun guard for a ruler (1.6c): a royal title before the name, or a possessive after the numeral,
        // makes a single I the ordinal whatever follows.
        {L"Pope Francis I met them.", L"Pope Francis the first met them."},                   // R73
        {L"Queen Elizabeth I never married.", L"Queen Elizabeth the first never married."},
        {L"Pope Leo I met Attila.", L"Pope Leo the first met Attila."},
        {L"King Charles I made peace.", L"King Charles the first made peace."},
        {L"King Charles I think was the best.", L"King Charles the first think was the best."},
        {L"Queen Mary I never met.", L"Queen Mary the first never met."},
        {L"Charles I's took", L"Charles the first's took"},
        {L"Hans-Adam II rules Liechtenstein.", L"Hans-Adam the second rules Liechtenstein."},   // a name with a hyphen
        {L"Prince Hans-Adam II", L"Prince Hans-Adam the second"},
        {L"King Hans-Adam V", L"King Hans-Adam the fifth"},        // the royal title before the hyphenated name
        {L"Hans-adam II", L"Hans-adam the second"},                // the first letter of the whole name counts
        {L"Jean-Paul II", L"Jean-Paul the second"},                // the part after the hyphen, as before
        {L"Henry IV was king.", L"Henry the fourth was king."},                               // R91
        {L"Louis XIV's court", L"Louis the fourteenth's court"},
        {L"Louis XIV’s court", L"Louis the fourteenth’s court"},
        {L"Henry the VIII", L"Henry the eighth"},                  // "the" already there: the ordinal alone
        {L"Henry the VIII's wives", L"Henry the eighth's wives"},
        {L"King Henry the I", L"King Henry the first"},
        {L"Louis XXIII", L"Louis the twenty third"},
        {L"Louis XCIX", L"Louis the ninety ninth"},
        {L"Louis XL", L"Louis the fortieth"},
        {L"Pope John Paul I", L"Pope John Paul the first"},        // the longest name; the title before it
        {L"Emperor Franz Joseph I's empire", L"Emperor Franz Joseph the first's empire"},
        {L"Innocent IV", L"Innocent the fourth"},                  // the name begins with a capital letter
        {L"URBAN II", L"URBAN the second"},
        {L"IVAN IV", L"IVAN the fourth"},                        // "IV" inside a longer word is no numeral
        {L"Ivan IV", L"Ivan the fourth"},
        {L"King Charles I.", L"King Charles the first."},
        {L"Queen Elizabeth II", L"Queen Elizabeth the second"},
        {L"Henry VIII. The king", L"Henry the eighth. The king"},   // more than one letter: no initial
        {L"James V. forrestal", L"James the fifth. forrestal"},    // no capital after the stop: no initial
        {L"Pius X, then", L"Pius the tenth, then"},
    };
    check_table(cases);
}

TEST_CASE("roman numerals: a single V or X after a ruler's name") {
    const Case cases[] = {
        {L"Henry V", L"Henry the fifth"},                          // (a) the ruler is listed with that letter
        {L"Pius X", L"Pius the tenth"},
        {L"Leo X", L"Leo the tenth"},
        {L"Charles V and Charles X", L"Charles the fifth and Charles the tenth"},
        {L"Henry the V", L"Henry the fifth"},
        {L"Henry V's army", L"Henry the fifth's army"},
        {L"Queen Mary V", L"Queen Mary the fifth"},                // (b) a royal title before the name
        {L"King Michael X", L"King Michael the tenth"},
        {L"Pope Leo V", L"Pope Leo the fifth"},                    // listed with X only, but the title counts
        {L"Michael X's speech", L"Michael the tenth's speech"},    // (c) a possessive after the numeral
        {L"Mary V’s reign", L"Mary the fifth’s reign"},
        {L"Michael II", L"Michael the second"},                    // two or more letters: no list needed
        {L"Mary XV", L"Mary the fifteenth"},
    };
    check_table(cases);
}

TEST_CASE("roman numerals: a single V or X after a ruler's name that stays") {
    const Case cases[] = {
        {L"Michael X", nullptr},                                   // not listed, no title, no possessive
        {L"Mary V", nullptr},
        {L"Michael X gave a speech.", nullptr},
        {L"Henry X", nullptr},                                     // listed with the other letter
        {L"Leo V", nullptr},
        {L"Michael the X", nullptr},
        {L"Henry V. Smith", nullptr},                              // the initial guard, listed or not
        {L"Queen Mary V. Smith", nullptr},                         // even after a title
        {L"Henry I", nullptr},                                     // a single I: only a title or a possessive
    };
    check_table(cases);
}

TEST_CASE("roman numerals: what is no ruler numeral") {
    const Case cases[] = {
        {L"I told Charles I was leaving.", nullptr},               // R74: the pronoun: no title before, no possessive
        {L"Susan V sent it.", nullptr},                            // R75
        {L"Victoria II is a strategy game.", nullptr},             // R76 (layer 1 reads it)
        {L"Rambo II.", nullptr},                                   // R77
        {L"Louis I think will win.", nullptr},                     // R78
        {L"Mary I never knew.", nullptr},                          // R79
        {L"Louis I met them.", nullptr},                           // no title, no possessive: no ordinal at all
        {L"King Henry V D", nullptr},                              // a spelled word after
        {L"King  Mary V", nullptr},                                // two spaces: no royal title before the name
        {L"Prince Hans-Adam V", nullptr},                          // "prince" is no royal title
        {L"hans-adam II", nullptr},                                // the name begins with a capital letter
        {L"Hans Adam II", nullptr},                                // the name is written with its hyphen
        {L"Hans-Adam-II", nullptr},
        {L"-Adam II", nullptr},
        {L"John Paul I", nullptr},
        {L"Charles I", nullptr},
        {L"James V. Forrestal", nullptr},                          // a single V or X, a stop and a capital: an initial
        {L"George X. Higgins", nullptr},
        {L"under Henry V. The king then", nullptr},                // the price of the initial rule (research note)
        {L"Louis CXX", nullptr},                                   // above 99 after a name
        {L"Louis C", nullptr},
        {L"Henry viii", nullptr},
        {L"Henry-VIII", nullptr},
        {L"henry VIII", nullptr},                                  // a name in lower case is no name (layer 1)
        {L"innocent IV", nullptr},
        {L"urban II", nullptr},
        {L"henry the VIII", nullptr},
        {L"Pope innocent IV", nullptr},
        {L"HENRY VIII'S", nullptr},                                // an upper-case possessive: no numeral at all
    };
    check_table(cases);
}

TEST_CASE("roman numerals: the intravenous IV") {
    const Case cases[] = {
        {L"She needs an IV drip.", L"She needs an I V drip."},     // R80
        {L"The nurse hung the IV.", L"The nurse hung the I V."},   // R81
        {L"Give it via IV.", L"Give it via I V."},                 // R82
        {L"Her IV fell out.", L"Her I V fell out."},               // R83
        {L"He has a peripheral IV.", L"He has a peripheral I V."}, // R84
        {L"IV fluids were given.", L"I V fluids were given."},     // R85
        {L"Check the IV line.", L"Check the I V line."},           // R86
        {L"Start an IV bag.", L"Start an I V bag."},               // R87
        {L"Medication by IV pump.", L"Medication by I V pump."},   // R88
        {L"iv fluids", L"I V fluids"},                             // the lower-case token
        {L"an iv drip", L"an I V drip"},
        {L"Placed IV line", L"Placed I V line"},                   // (c) a clinical verb before a generic noun
        {L"for IV use", L"for I V use"},
        {L"of IV drug use", L"of I V drug use"},
        {L"needs IV access", L"needs I V access"},
        {L"IV access is needed", L"I V access is needed"},         // (c) no word before
        {L"(IV drip)", L"(I V drip)"},
        {L"the IV's tubing", L"the I V's tubing"},
        {L"the patient got IV antibiotics.", L"the patient got I V antibiotics."},   // (b) a clear noun after any word
        {L"Diablo IV morphine", L"Diablo I V morphine"},           // (b) wins over a capital word before
        {L"the IV drip.", L"the I V drip."},                       // punctuation after the word after
        {L"the IV pole fell", L"the I V pole fell"},               // (a) a word after in lower case
        {L"The IV Drip", L"The I V Drip"},                         // (b) on its own: a capital after does not matter
        {L"the IV.", L"the I V."},                                 // (a) no word after
        {L"the IV, which", L"the I V, which"},
        {L"the IV drip", L"the I V drip"},               // a no-break space before the word after
        {L"IV access obtained", L"I V access obtained"},           // (c) the first word of the text
        {L"(IV line placed)", L"(I V line placed)"},
        {L"  IV line", L"  I V line"},
        {L"\"IV line\"", L"\"I V line\""},
        {L"Diablo III, IV drip", L"Diablo III, I V drip"},         // (b) after a comma
        {L"the  IV drip", L"the  I V drip"},
    };
    check_table(cases);
}

TEST_CASE("roman numerals: what is no intravenous IV") {
    const Case cases[] = {
        {L"The Diablo IV line of products.", nullptr},             // R89: a generic noun after a word not in the weak list
        {L"The Diablo IV patch notes.", nullptr},                  // R90
        {L"I can't wait for IV.", nullptr},                        // R92
        {L"Parts I through IV.", nullptr},                         // R93
        {L"The IV chord resolves to V.", nullptr},                 // R94: the veto list
        {L"Final Fantasy IV Advance.", nullptr},                   // R95
        {L"Diablo IV access", nullptr},
        {L"diablo IV team", nullptr},
        {L"the Diablo IV contrast setting", nullptr},
        {L"Diablo IV fluid combat", nullptr},
        {L"the IV Corps", nullptr},
        {L"a IV symphony", nullptr},
        {L"Iv drip", nullptr},                                     // "Iv" is no token
        {L"an IV-drip", nullptr},
        {L"an IVdrip", nullptr},
        {L"DIVIDE the IV.", L"DIVIDE the I V."},                   // "IV" inside "DIVIDE" is no token
        {L"the iv. Then", L"the I V. Then"},
        {L"the ivy", nullptr},
        {L"xiv drip", nullptr},
        {L"the IV Olympiad", nullptr},                             // (a) a capital after: the number
        {L"a IV Dynasty tomb", nullptr},
        {L"the IV Olympiad", nullptr},
        {L"the IV Line", nullptr},                                 // (c) "the" is not in the weak list
        {L"Diablo III, IV use the same engine", nullptr},          // (c) a comma before is no start of the text
        {L"Diablo III, IV line", nullptr},
        {L"Access: IV line", nullptr},
        {L"Diablo III; IV line", nullptr},
        {L"Diablo III - IV use", nullptr},
        {L"Class IV medications", nullptr},                        // a word before that makes IV a number (1.6b)
        {L"type IV therapy", nullptr},
        {L"NYHA class iv therapy", nullptr},
        {L"the Category IV drip", nullptr},
        {L"Diablo III and IV use the same engine.", nullptr},      // "and", "or", "through" are no weak words
        {L"Parts III or IV start on page 40.", nullptr},
        {L"Is the IV remake worth it?", nullptr},                  // the nouns of games and films veto (a)
        {L"the IV physics were better", nullptr},
        {L"the  IV pole", nullptr},                                // two spaces before: no word before for (a)
        {L"Diablo IV  drip", nullptr},                             // two spaces after: no word after for (b)
        {L"needs IV  access", nullptr},
    };
    check_table(cases);
}

TEST_CASE("roman numerals: a single V or X after a listed title") {
    const Case cases[] = {
        {L"Grand Theft Auto V is a game.", L"Grand Theft Auto 5 is a game."},                  // R39
        {L"gta V mods.", L"gta 5 mods."},                                                      // R40
        {L"Final Fantasy X remaster.", L"Final Fantasy 10 remaster."},                         // R41
        {L"Final Fantasy V is older.", L"Final Fantasy 5 is older."},                          // R42
        {L"Dragon Quest X Online.", L"Dragon Quest 10 Online."},                               // R43
        {L"iPhone X case.", L"iPhone 10 case."},                                               // R44
        {L"Mac OS X Lion.", L"Mac OS 10 Lion."},                                               // R45
        {L"Metal Gear Solid V: The Phantom Pain.", L"Metal Gear Solid 5: The Phantom Pain."},  // R46
        {L"The Elder Scrolls V: Skyrim.", L"The Elder Scrolls 5: Skyrim."},                    // R47
        {L"Saturn V launched Apollo 11.", L"Saturn 5 launched Apollo 11."},                    // R48
        {L"Rocky I like, Rocky V less.", L"Rocky I like, Rocky 5 less."},                      // R59
        {L"grand theft auto V", L"grand theft auto 5"},
        {L"King's Quest V", L"King's Quest 5"},                    // the apostrophe as U+0027
        {L"King’s Quest V", L"King’s Quest 5"},          // and as U+2019
        {L"Civ V's map", L"Civ 5's map"},
        {L"Shin Megami Tensei V", L"Shin Megami Tensei 5"},        // three words
        {L"Might and Magic X", L"Might and Magic 10"},
        {L"Saturn V.", L"Saturn 5."},
        {L"Civilization VI is out.", L"Civilization 6 is out."},  // VI where the title lists it (1.6b)
        {L"gta VI trailer", L"gta 6 trailer"},
        {L"Final Fantasy VI", L"Final Fantasy 6"},
        {L"Grand Theft Auto VI's map", L"Grand Theft Auto 6's map"},
        {L"Civ  V", nullptr},                                      // exactly one space
    };
    check_table(cases);
}

TEST_CASE("roman numerals: what is no title numeral, and what layer 1 reads") {
    const Case cases[] = {
        {L"Diablo IV is out.", nullptr},                           // R49 (layer 1)
        {L"Final Fantasy XV is long.", nullptr},                   // R50 (layer 1)
        {L"Mortal Kombat X is a fighting game.", nullptr},         // R51
        {L"Mega Man X ran on the SNES.", nullptr},                 // R52
        {L"Malcolm X gave a speech.", nullptr},                    // R53
        {L"American History X is a film.", nullptr},               // R54
        {L"Xbox Series X.", nullptr},                              // R55
        {L"Tesla Model X.", nullptr},                              // R56
        {L"Street Fighter X Tekken.", nullptr},                    // R57: this title takes V only
        {L"Final Fantasy I think is the best one.", nullptr},      // R58: a single I never at a title
        {L"Grand Theft Auto X", nullptr},
        {L"Diablo VI", nullptr},                                   // not listed: eSpeak NG spells a lone VI
        {L"Metal Gear Solid VI", nullptr},                         // listed with V only
        {L"blind and VI users", nullptr},
        {L"Megami Tensei V", nullptr},                             // part of a title
        {L"Kings Quest V", nullptr},
        {L"Saturn-V", nullptr},
    };
    check_table(cases);
}

TEST_CASE("roman numerals: plain text, other scripts, edges") {
    const Case cases[] = {
        {L"Take vitamin D and drink fluids.", nullptr},            // R96
        {L"Section 3 and article 5 are unchanged.", nullptr},      // R97
        {L"The CIA and the FBI.", nullptr},                        // R98
        {L"Mix I and II for chapter 2.", nullptr},                 // R99
        {L"", nullptr},
        {L"I", nullptr},
        {L"IV", nullptr},
        {L"I am here.", nullptr},
        {L"Chapter IV", L"Chapter 4"},                             // a numeral at the very end
        {L"IV fluids", L"I V fluids"},                             // and at the very start
        {L"Ο βασιλιάς Ερρίκος VIII", nullptr},   // Greek
        {L"第IV章", nullptr},                              // Chinese letters touch it
        {L"亨利 VIII 很有名", nullptr},        // Chinese words before it
        {L"stage iv", nullptr},
        {L"stage iv chemotherapy", nullptr},                       // a number (Medical reads "stage four"), not the drip
        {L"grade iv infusion", nullptr},
    };
    check_table(cases);
}

TEST_CASE("roman numerals: the order of the four parts") {
    const Case cases[] = {
        {L"Stage IV fluids", L"Stage 4 fluids"},                   // heading before intravenous
        {L"Henry IV fluids", L"Henry the fourth fluids"},          // ruler before intravenous
        {L"Part IV drip", L"Part 4 drip"},
        {L"the Henry IV drip", L"the Henry the fourth drip"},
    };
    check_table(cases);
}

TEST_CASE("roman numerals: long texts stay linear and whole") {
    const std::wstring ones(100000, L'I');
    CHECK(rewrite_roman_numerals(ones) == ones);
    std::wstring spaced;
    for (int k = 0; k < 50000; ++k) spaced += L"I ";
    CHECK(rewrite_roman_numerals(spaced) == spaced);
    std::wstring chapters, chapters_out;
    for (int k = 0; k < 20000; ++k) {
        chapters += L"Chapter IV ";
        chapters_out += L"Chapter 4 ";
    }
    CHECK(rewrite_roman_numerals(chapters) == chapters_out);
    const std::wstring gap = L"Chapter" + std::wstring(100000, L' ') + L"IV";   // more than one space: no context
    CHECK(rewrite_roman_numerals(gap) == gap);
    const std::wstring word = std::wstring(100000, L'a') + L" IV drip";
    CHECK(rewrite_roman_numerals(word) == std::wstring(100000, L'a') + L" I V drip");
}

TEST_CASE("ordinal_words 1..99") {
    CHECK(ordinal_words(1) == L"first");
    CHECK(ordinal_words(2) == L"second");
    CHECK(ordinal_words(3) == L"third");
    CHECK(ordinal_words(5) == L"fifth");
    CHECK(ordinal_words(8) == L"eighth");
    CHECK(ordinal_words(9) == L"ninth");
    CHECK(ordinal_words(11) == L"eleventh");
    CHECK(ordinal_words(12) == L"twelfth");
    CHECK(ordinal_words(13) == L"thirteenth");
    CHECK(ordinal_words(20) == L"twentieth");
    CHECK(ordinal_words(21) == L"twenty first");
    CHECK(ordinal_words(23) == L"twenty third");
    CHECK(ordinal_words(40) == L"fortieth");
    CHECK(ordinal_words(58) == L"fifty eighth");
    CHECK(ordinal_words(99) == L"ninety ninth");
    CHECK(ordinal_words(0).empty());
    CHECK(ordinal_words(100).empty());
    CHECK(ordinal_words(-1).empty());
}

TEST_CASE("roman numerals through apply_text_rules: before the number rule, English voices, the switch") {
    TextRules rules;
    CHECK(rules.roman_numerals);   // on by default
    CHECK(apply_text_rules(L"Super Bowl LVIII", rules, true) == L"Super Bowl 58");   // the English G2P reads the digits
    CHECK(apply_text_rules(L"Chapter IV has 12 pages", rules, true) == L"Chapter 4 has 12 pages");
    CHECK(apply_text_rules(L"Henry VIII", rules, true) == L"Henry the eighth");
    CHECK(apply_text_rules(L"an IV drip", rules, true) == L"an I V drip");
    CHECK(apply_text_rules(L"Super Bowl LVIII", rules, false) == L"Super Bowl LVIII");   // a voice that is not English
    rules.numbers = false;
    CHECK(apply_text_rules(L"Super Bowl LVIII", rules, true) == L"Super Bowl 58");      // the same without the number rule
    rules.roman_numerals = false;
    CHECK(apply_text_rules(L"Super Bowl LVIII", rules, true) == L"Super Bowl LVIII");
    rules.numbers = true;
    CHECK(apply_text_rules(L"Super Bowl LVIII and -12", rules, true) == L"Super Bowl LVIII and minus 12");
}

// The rule runs right after the user's replacements and before the bias (1.6b): the bias spells acronyms as single
// capital letters ("ID" -> "I D", medical "iv" -> "I V", computers "vi" -> "V I"), which the rule must never see. The
// dictionaries are the shipped ones in data/bias, loaded as the engine loads them from {app}\bias (BiasCache: a field's
// dictionary merged over Common's).
TEST_CASE("roman numerals through apply_text_rules with the shipped bias dictionaries") {
    const std::wstring install = (std::filesystem::path(TEST_REPO_ROOT) / L"data").wstring();
    REQUIRE(std::filesystem::is_regular_file(std::filesystem::path(install) / L"bias" / L"common.json"));
    BiasCache cache;
    std::string problem;
    const TextRules rules;   // the defaults: every rule on, as for this product's user
    const auto said = [&](const wchar_t* text, const wchar_t* bias) {
        const BiasDictionary* d = cache.current(install, bias, problem);
        REQUIRE_MESSAGE(problem.empty(), problem);
        REQUIRE(d != nullptr);
        REQUIRE(d->name == bias);
        return apply_text_rules(text, rules, true, nullptr, d);
    };
    // Common: the bias's spelled letters stay letters.
    CHECK(said(L"ID", L"common") == L"I D");   // the shipped file is the one loaded
    CHECK(said(L"Category ID", L"common") == L"Category I D");
    CHECK(said(L"Scene ID 42", L"common") == L"Scene I D 42");
    CHECK(said(L"Level VIP rewards", L"common") == L"Level V I P rewards");
    CHECK(said(L"Level IQ", L"common") == L"Level I Q");
    CHECK(said(L"Enter the Type ID and the Section ID.", L"common") == L"Enter the Type I D and the Section I D.");
    CHECK(said(L"Chapter IV", L"common") == L"Chapter 4");
    // Medical: "iv" is spelled by the bias, but the rule has read the numeral first.
    CHECK(said(L"an iv", L"medical") == L"an I V");
    CHECK(said(L"Phase IV trial", L"medical") == L"Phase 4 trial");
    CHECK(said(L"King Henry IV", L"medical") == L"King Henry the fourth");
    CHECK(said(L"Schedule IV drugs", L"medical") == L"Schedule 4 drugs");
    // Computers: "vi" is the editor for the bias.
    CHECK(said(L"vi", L"computers") == L"V I");
    CHECK(said(L"Chapter VI", L"computers") == L"Chapter 6");
    CHECK(said(L"Henry VI", L"computers") == L"Henry the sixth");
    CHECK(said(L"Final Fantasy VI", L"computers") == L"Final Fantasy 6");
}

TEST_CASE("roman numerals through apply_text_rules: the rules before it") {
    TextRules rules;
    // The repeated-letters rule runs first and keeps three of a letter: "IIII" reaches the rule as "III".
    CHECK(apply_text_rules(L"Chapter IIII", rules, true) == L"Chapter 3");
    // A replacement of the user's that spells a word: a single capital letter after the numeral keeps it a letter.
    rules.replacements = {{L"ID", L"I D", true}};
    CHECK(apply_text_rules(L"Chapter ID", rules, true) == L"Chapter I D");
    CHECK(apply_text_rules(L"Chapter I", rules, true) == L"Chapter 1");
}

// Markdown emphasis marks (* _ ~ and the backtick) around a word or a numeral are looked through (1.6, Task 26): they are
// no part of a word compared with the lists, they are a boundary before and after a numeral, and they stay. At function
// level the marks come doubled, as written; through apply_text_rules the symbol-repeat rule has left one of each run.
TEST_CASE("roman numerals: emphasis marks around words and numerals are looked through") {
    const Case cases[] = {
        {L"**World War I** began", L"**World War 1** began"},
        {L"__Henry VIII__ ruled", L"__Henry the eighth__ ruled"},
        {L"**Grand Theft Auto V**", L"**Grand Theft Auto 5**"},
        {L"an **IV** drip", L"an **I V** drip"},
        {L"**Category I D**", nullptr},                           // a spelled letter after it, inside the marks
        {L"*World War I*", L"*World War 1*"},
        {L"_Henry VIII_ ruled", L"_Henry the eighth_ ruled"},
        {L"an *IV* drip", L"an *I V* drip"},
        {L"`Chapter IV`", L"`Chapter 4`"},
        {L"~~Henry VIII~~", L"~~Henry the eighth~~"},
        {L"Chapter **IV**", L"Chapter **4**"},                     // marks around the numeral alone
        {L"*Chapter* IV", L"*Chapter* 4"},                         // marks after a word before it
        {L"World **War** I", L"World **War** 1"},                  // marks around a word inside the phrase
        {L"_Henry_ *VIII*", L"_Henry_ *the eighth*"},
        {L"**Louis XIV's** court", L"**Louis the fourteenth's** court"},   // a possessive, then the marks
        {L"Diablo IV *drip*", L"Diablo I V *drip*"},               // marks before the word after
        {L"Diablo **IV's** drip", L"Diablo **I V's** drip"},       // a possessive, then marks, then the word after
        {L"**IV access** obtained", L"**I V access** obtained"},   // marks only before it: the first word of the text
        {L"the *IV* Corps", nullptr},                              // the word after still counts: a capital
        {L"*Chapter*  IV", nullptr},                               // two spaces still end the context
        {L"Chapter*IV", nullptr},                                  // the mark is a boundary, but no space: no word before
        {L"MIX_LEVEL", nullptr},
        {L"**Level I** D", nullptr},                               // a spelled letter after the marks still counts
        {L"*Book I* read", nullptr},                               // as does the pronoun's word after
        {L"*King Charles I* think", L"*King Charles the first* think"},   // no pronoun guard for a ruler (1.6c)
        // A mark inside an identifier is no boundary (1.6d): a letter or digit across the mark run.
        {L"an IV_drip line", nullptr},
        {L"Final Fantasy X_Y", nullptr},
        {L"Chapter IV__2", nullptr},
        {L"a*IV drip", nullptr},
        {L"9**IV drip", nullptr},
        {L"an _IV_ drip", L"an _I V_ drip"},
        {L"Final Fantasy X_ (the remake)", L"Final Fantasy 10_ (the remake)"},
    };
    check_table(cases);
}

TEST_CASE("roman numerals through apply_text_rules: emphasis marks after the symbol-repeat rule") {
    TextRules rules;
    rules.numbers = false;   // the digits as the Roman numeral rule writes them
    CHECK(apply_text_rules(L"**World War I** began", rules, true) == L"*World War 1* began");
    CHECK(apply_text_rules(L"_Henry VIII_ ruled", rules, true) == L"_Henry the eighth_ ruled");
    CHECK(apply_text_rules(L"**Grand Theft Auto V**", rules, true) == L"*Grand Theft Auto 5*");
    CHECK(apply_text_rules(L"an *IV* drip", rules, true) == L"an *I V* drip");
    CHECK(apply_text_rules(L"**Category I D**", rules, true) == L"*Category I D*");
    CHECK(apply_text_rules(L"an IV_drip line", rules, true) == L"an IV_drip line");
    CHECK(apply_text_rules(L"an __IV__ drip", rules, true) == L"an _I V_ drip");
    rules.numbers = true;    // the defaults: the number rule leaves them to the English G2P
    CHECK(apply_text_rules(L"**World War I** began", rules, true) == L"*World War 1* began");
    const std::wstring install = (std::filesystem::path(TEST_REPO_ROOT) / L"data").wstring();
    BiasCache cache;
    std::string problem;
    const BiasDictionary* common = cache.current(install, L"common", problem);
    REQUIRE_MESSAGE(problem.empty(), problem);
    REQUIRE(common != nullptr);
    CHECK(apply_text_rules(L"**Category ID**", rules, true, nullptr, common) == L"*Category I D*");   // spelled by the bias
    CHECK(apply_text_rules(L"**Chapter IV**", rules, true, nullptr, common) == L"*Chapter 4*");
}
