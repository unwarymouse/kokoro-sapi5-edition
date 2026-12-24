#pragma once
#include <windows.h>
#include <sapiddk.h>
#include <cstdint>
#include <string>
#include <vector>
#include "text_rules.h"
#include "text_split.h"

namespace kokoro_sapi {

struct PlanItem {
    enum class Kind { Text, Silence, Bookmark } kind = Kind::Text;
    std::wstring text;        // Text: what to synthesize (SpellOut: characters separated by ", " ); Bookmark: the name
    ULONG src_offset = 0;     // Text: ulTextSrcOffset of the fragment (of its part, for a long SpellOut)
    ULONG src_length = 0;     // Text: ulTextLen of the fragment (likewise)
    int rate_adj = 0;         // Text: State.RateAdj
    ULONG volume = 100;       // Text: State.Volume (0..100)
    bool spell_out = false;   // Text: no word events, a piece of its own
    ULONG silence_ms = 0;     // Silence
};

// Flattens the fragment list: Speak/Pronounce/Section -> Text (empty text dropped), SpellOut -> Text with
// spell_out, Silence -> Silence(SilenceMSecs), Bookmark -> Bookmark, ParseUnknownTag -> dropped. A SpellOut heavier
// than max_spell_weight as spelled becomes several items, each with its own stretch of the fragment.
std::vector<PlanItem> plan_fragments(const SPVTEXTFRAG* frags, size_t max_spell_weight = 200);
bool plan_has_speech(const std::vector<PlanItem>& plan);   // any Text with a non-whitespace character, or any Silence

// A bookmark inside a step. Piece: char_offset is a position in text (0..length), and the event goes at the matching
// point of the piece's audio. Silence: 0 puts it before the silence, silence_ms after it.
struct BookmarkAt { std::wstring name; size_t char_offset; };

// Where a stretch of a piece's text comes from: text[char_offset...] is the application's text from src_offset on, for
// at most src_length characters. A piece has one per fragment it draws on, in text order.
struct SourceSpan { size_t char_offset = 0; ULONG src_offset = 0; ULONG src_length = 0; };

struct SpeakStep {
    enum class Kind { Piece, Silence } kind = Kind::Piece;
    std::wstring text;            // Piece: the text to synthesize
    ULONG src_offset = 0;         // Piece: original-text offset of text[0] (for events)
    ULONG src_length = 0;         // Piece: original-text length covered by this piece
    int rate_adj = 0; ULONG volume = 100; bool spell_out = false;
    bool sentence_end = true;     // Piece: ended at a sentence terminator / line break / end of text (pause allowed after it); false for spell_out
    bool last_in_plan = false;    // Piece: nothing speakable follows in this Speak (no later Piece)
    std::vector<BookmarkAt> bookmarks;   // Piece: bookmarks that fall inside or at the end of this piece; Silence: before or after it
    ULONG silence_ms = 0;         // Silence
    uint32_t synth_flags = 0;     // Piece: protocol.h kSynthJoinNext / kSynthJoinPrev, for a cut away from a clause mark
    std::vector<SourceSpan> sources;     // Piece: where its characters come from (source_range reads them)
};

// The plan as steps. Consecutive Text items that are not spell_out and share rate_adj and volume form one run, cut
// with split_sentences(run, max_weight) into Pieces (sentence_end and synth_flags from the split). Their texts are
// joined as they are, except that a space goes between two that meet without whitespace (SAPI drops the whitespace
// after a tag, so "<emph>very</emph> big" arrives as "very", "big"), unless the second starts with , . ; : ! ? ) ] }
// or an ellipsis or a CJK comma, full stop, exclamation or question mark. A Bookmark does not break a run; a Silence
// (a Silence step), a spell_out Text (a Piece of its own, sentence_end false: the next run's own sentence end
// carries the pause) and a change of rate_adj or volume do. The last piece of a run that is broken that way keeps
// sentence_end only when the run ended a sentence there (a terminator or a line break). last_in_plan: no Piece
// follows. Offsets: a piece's src_offset is where its first character came from, and src_length reaches to the end
// of its last one (markup between two fragments included).
// Bookmarks keep their order. One in a run goes to the piece whose [offset, offset + length] holds it (char_offset
// relative to the piece), one in the whitespace before a piece to that piece at 0, one after the run's last piece to
// that piece at its length. One in a run without pieces goes to the start of the next step (a piece at 0, a silence
// before it), or with no step after it to the end of the last step (a piece at its length, a silence after it); a
// plan without steps drops them (Speak queues the bookmarks of a plan without speech itself).
// With `early_over` > 0 the plan's first piece (no Piece step before it, spell-out pieces included) is cut at
// `early_cut(text, early_over, early_min_side)` when that is not 0: the first part has `sentence_end` false, the rest
// follows as the next piece with the sentence end the whole piece had (spec 3.4b C). A join of split_sentences at
// either end of that piece stays there.
std::vector<SpeakStep> build_steps(const std::vector<PlanItem>& plan, size_t max_weight = 200, size_t early_over = 0,
                                   size_t early_min_side = 20);
// The same with QuickStart's ramp (text_split.h QuickStartCut; first_over 0: no cut at all): the plan's first piece
// heavier than first_over is cut by quick_cut at about first_target, and from then on each piece heavier than 1.5
// times its target (growth times the weight of the piece before it) is cut too, until the piece before weighs
// max_weight / growth or more. Every part but the last of a sentence has sentence_end false; a cut not after a clause
// mark sets kSynthJoinNext on the part before it and kSynthJoinPrev on the part after it, as split_sentences' own cuts
// do, whose joins stay on the first and the last part of what is cut again. Only the plan's first run
// (the text before any silence, spell-out, or change of rate or volume) is cut this way. quick.language (the voice's)
// also goes to split_sentences for every run, whatever the level ("Sr. Ruiz" is one sentence for a Spanish voice).
std::vector<SpeakStep> build_steps(const std::vector<PlanItem>& plan, size_t max_weight, const QuickStartCut& quick);

// A forward skip by sentences (SAPI's SPVES_SKIP), over a Speak's Piece steps in plan order. A sentence is the pieces
// up to and including one whose step has sentence_end: an early cut's first part, a run broken mid-sentence and a
// spell-out piece (never a sentence end) go with the sentence they are part of or that follows them.
struct SkipPiece {
    bool sentence_end = true;   // its step's sentence_end
    bool passed_over = false;   // already skipped, or silent: never sent, never counted on its own
};
struct SkipPlan {
    std::vector<size_t> drop;   // the pieces to mark skipped (and cancel when in flight), in order
    long skipped = 0;           // the sentences skipped, for CompleteSkip
};
// `current`: piece first - 1 was cut short (its audio, its pause or the silence after it), and counts as one sentence;
// when it did not end its sentence, the pieces after it up to and including the next sentence end go with it without
// being counted again. Then whole sentences from `first` on are dropped until `count` are skipped or the plan ends. A
// sentence of passed-over pieces alone is not counted, but a silent piece with sentence_end closes the sentence it
// ends. A skip that is never asked for never calls this: a Speak without one is not changed.
SkipPlan plan_sentence_skip(const std::vector<SkipPiece>& pieces, size_t first, bool current, long count);

// The stretch of the application's text that piece.text[char_offset, char_offset + length) came from: from where its
// first character came from to the end of its last one's, so a stretch across two fragments covers the markup between
// them. A space build_steps put between fragments maps to the end of the fragment before it.
struct SourceRange { ULONG offset = 0; ULONG length = 0; };
SourceRange source_range(const SpeakStep& piece, size_t char_offset, size_t length);

// What each step says (spec 3.4a), one string per step (empty for a Silence): a Piece's text through apply_text_rules,
// with `bias` (the normalization bias dictionary the engine loaded for rules.bias, or none) for every piece.
// A piece that starts exactly where the piece before it ended (the same run, its first character right after the
// other's last: a hard cut of the splitter, as in a run of 50 or more symbols or 200 letters) goes on with the RunState
// that piece left: its repeated symbol, its symbol run, its letter run and its word, so a repeat cut into pieces is
// said once in all, a run cut into pieces keeps three symbols or letters in all, and a word cut in two that is too
// long by the end of its first piece is skipped in both pieces. Any other
// piece, and every Speak, starts with a fresh RunState.
// `language`: the voice's (BCP-47), for apply_text_rules.
// A spelled-out piece names each punctuation mark and sign the voice is silent for when it stands alone, in the voice's
// language ("dot", "punto"; a language without names keeps its marks); for an English voice "a" becomes "a." (else the
// article "uh").
std::vector<std::wstring> spoken_texts(const std::vector<SpeakStep>& steps, const TextRules& rules, bool english_voice,
                                       const BiasDictionary* bias = nullptr, std::string_view language = {});

} // namespace kokoro_sapi
