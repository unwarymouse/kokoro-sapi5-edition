#include "speak_plan.h"
#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <string_view>
#include <utility>
#include "text_split.h"

namespace kokoro_sapi {

namespace {
// <spell>: every character but whitespace, joined with ", " so the voice says each one on its own. A surrogate
// pair stays one character. In parts of at most max_weight (the separators included): nothing cuts them further, and
// the voice synthesizes a part whole before it is heard. offset, length: the stretch of `text` a part covers; the
// parts cover all of it.
struct SpelledPart { std::wstring text; size_t offset, length; };
std::vector<SpelledPart> spelled(const std::wstring& text, size_t max_weight) {
    std::vector<SpelledPart> parts;
    size_t weight = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (std::iswspace(text[i])) continue;
        const bool pair = is_high_surrogate(text[i]) && i + 1 < text.size() && is_low_surrogate(text[i + 1]);
        const std::wstring_view c = std::wstring_view(text).substr(i, pair ? 2 : 1);
        size_t more = text_weight(c) + 2;   // with its ", "
        if (std::iswpunct(text[i])) more = std::max<size_t>(more, 8 + 2);   // said by its name (spelling)
        if (parts.empty()) {
            parts.push_back({std::wstring(c), 0, text.size()});
            weight = more;
        } else if (weight + more > max_weight) {
            parts.back().length = i - parts.back().offset;
            parts.push_back({std::wstring(c), i, text.size() - i});
            weight = more;
        } else {
            parts.back().text.append(L", ").append(c);
            weight += more;
        }
        if (pair) ++i;
    }
    return parts;
}
} // namespace

std::vector<PlanItem> plan_fragments(const SPVTEXTFRAG* frags, size_t max_spell_weight) {
    std::vector<PlanItem> plan;
    for (const SPVTEXTFRAG* f = frags; f; f = f->pNext) {
        PlanItem item;
        if (f->pTextStart && f->ulTextLen) item.text.assign(f->pTextStart, f->ulTextLen);   // not NUL-terminated
        const SPVACTIONS action = f->State.eAction;
        if (action == SPVA_Speak || action == SPVA_Pronounce || action == SPVA_Section || action == SPVA_SpellOut) {
            // Pronounce: its SAPI phoneme ids are ignored, the enclosed text is spoken.
            if (item.text.empty()) continue;
            item.kind = PlanItem::Kind::Text;
            item.src_offset = f->ulTextSrcOffset;
            item.src_length = f->ulTextLen;
            item.rate_adj = static_cast<int>(f->State.RateAdj);
            item.volume = std::min<ULONG>(f->State.Volume, 100);
            if (action == SPVA_SpellOut) {
                item.spell_out = true;
                for (SpelledPart& part : spelled(item.text, max_spell_weight)) {
                    PlanItem piece = item;
                    piece.text = std::move(part.text);
                    piece.src_offset = f->ulTextSrcOffset + static_cast<ULONG>(part.offset);
                    piece.src_length = static_cast<ULONG>(part.length);
                    plan.push_back(std::move(piece));
                }
                continue;
            }
        } else if (action == SPVA_Silence) {
            item.kind = PlanItem::Kind::Silence;
            item.text.clear();
            item.silence_ms = f->State.SilenceMSecs;
        } else if (action == SPVA_Bookmark) {
            item.kind = PlanItem::Kind::Bookmark;   // the fragment text is the bookmark's name
        } else {
            continue;   // SPVA_ParseUnknownTag holds a raw tag: never spoken
        }
        plan.push_back(std::move(item));
    }
    return plan;
}

bool plan_has_speech(const std::vector<PlanItem>& plan) {
    return std::any_of(plan.begin(), plan.end(), [](const PlanItem& item) {
        if (item.kind == PlanItem::Kind::Silence) return true;
        return item.kind == PlanItem::Kind::Text &&
               std::any_of(item.text.begin(), item.text.end(), [](wchar_t c) { return !std::iswspace(c); });
    });
}

namespace {

// SAPI drops the whitespace that follows a tag (measured: "<spell>ab<bookmark mark="1"/>  cd  </spell>" gives the
// fragments "ab" and "cd  "), so two fragments that meet without whitespace may have had some between them: a space
// goes there, unless the second one starts with punctuation that belongs to the word in front of it.
bool needs_space(const std::wstring& run, const std::wstring& next) {
    if (run.empty() || next.empty() || is_text_space(run.back()) || is_text_space(next.front())) return false;
    const wchar_t c = next.front();
    return c == 0 || !std::wcschr(L",.;:!?)]}…、。，！？", c);
}

// Whether a run's last piece, followed by the rest of the run (whitespace only), ends a sentence the way
// split_sentences sees it (a terminator or a line break): with more text after it, the split still ends it there.
// next: the start of the text that follows the run, when it is known; an abbreviation that ends a sentence only
// before a capital ("a.m.", "etc.") is judged by it as the unbroken text would be. Unknown (empty): a lower-case word.
// language: the voice's, as split_sentences takes it ("Sr." is a title in Spanish and Portuguese).
bool ends_sentence(std::wstring_view tail, std::wstring_view next, std::string_view language) {
    while (!next.empty() && is_text_space(next.front())) next.remove_prefix(1);
    std::wstring probe(tail);
    probe += L' ';
    if (next.empty()) probe += L'x';
    else probe += next.substr(0, 8);
    return split_sentences(probe, 0, language).size() > 1;
}

class StepBuilder {
public:
    StepBuilder(size_t max_weight, size_t early_over, size_t early_min_side)
        : max_weight_(max_weight), early_over_(early_over), early_min_side_(early_min_side) {}
    StepBuilder(size_t max_weight, const QuickStartCut& quick)
        : max_weight_(max_weight), early_over_(0), early_min_side_(0), quick_(quick), ramping_(quick.first_over > 0) {}
    void add(const PlanItem& item);
    std::vector<SpeakStep> finish();
private:
    struct Segment { size_t run_offset; size_t length; ULONG src_offset; ULONG src_length; };   // one Text item of the run
    struct Mark { std::wstring name; size_t run_offset; };
    void flush(bool more_follows, std::wstring_view following = {});
    void push(SpeakStep step);
    size_t max_weight_;
    size_t early_over_;       // 0: no early cut
    size_t early_min_side_;
    QuickStartCut quick_;
    bool ramping_ = false;    // QuickStart: the plan's first run is being cut
    void ramp(std::vector<TextSpan>& spans) const;
    std::vector<SpeakStep> steps_;
    std::vector<std::wstring> waiting_;   // bookmarks of runs without pieces: the next step takes them
    // the open run
    bool has_text_ = false;
    int rate_adj_ = 0;
    ULONG volume_ = 100;
    std::wstring text_;
    std::vector<Segment> segments_;
    std::vector<Mark> marks_;
};

void StepBuilder::add(const PlanItem& item) {
    if (item.kind == PlanItem::Kind::Bookmark) {
        marks_.push_back({item.text, text_.size()});
        return;
    }
    if (item.kind == PlanItem::Kind::Silence) {
        flush(true);
        SpeakStep step;
        step.kind = SpeakStep::Kind::Silence;
        step.silence_ms = item.silence_ms;
        push(std::move(step));
        return;
    }
    if (item.spell_out) {
        flush(true, item.text);
        SpeakStep step;
        step.text = item.text;
        step.src_offset = item.src_offset;   // its events cover the whole fragment
        step.src_length = item.src_length;
        step.rate_adj = item.rate_adj;
        step.volume = item.volume;
        step.spell_out = true;
        step.sentence_end = false;   // no pause after it: the text after it carries its own sentence end
        step.sources.push_back({0, item.src_offset, item.src_length});
        push(std::move(step));
        return;
    }
    if (has_text_ && (item.rate_adj != rate_adj_ || item.volume != volume_)) flush(true, item.text);
    if (!has_text_) {
        has_text_ = true;
        rate_adj_ = item.rate_adj;
        volume_ = item.volume;
    }
    if (needs_space(text_, item.text)) text_ += L' ';
    segments_.push_back({text_.size(), item.text.size(), item.src_offset, item.src_length});
    text_ += item.text;
}

// Ends the open run: its pieces, then its bookmarks. more_follows: something may come after it; following: the
// start of the text that comes after it, when known.
void StepBuilder::flush(bool more_follows, std::wstring_view following) {
    std::vector<TextSpan> spans = split_sentences(text_, max_weight_, quick_.language);
    // The early cut (spec 3.4b C): only the Speak's first piece, the one the listener waits for.
    const bool no_piece_yet = std::none_of(steps_.begin(), steps_.end(),
                                           [](const SpeakStep& s) { return s.kind == SpeakStep::Kind::Piece; });
    if (early_over_ > 0 && !spans.empty() && no_piece_yet) {
        const TextSpan first = spans.front();
        const std::wstring_view piece = std::wstring_view(text_).substr(first.offset, first.length);
        if (const size_t cut = early_cut(piece, early_over_, early_min_side_)) {
            size_t next = cut;
            while (next < piece.size() && is_text_space(piece[next])) ++next;
            // After a clause mark: no join at this cut, but the splitter's at either end of the piece stay.
            spans.front() = {first.offset, cut, false, static_cast<uint8_t>(first.join & 2)};
            spans.insert(spans.begin() + 1, {first.offset + next, first.length - next, first.sentence_end, static_cast<uint8_t>(first.join & 1)});
        }
    }
    if (ramping_ && no_piece_yet && !spans.empty()) ramp(spans);
    if (no_piece_yet && !spans.empty()) ramping_ = false;   // only the plan's first run
    if (more_follows && !spans.empty() && !ends_sentence(std::wstring_view(text_).substr(spans.back().offset), following, quick_.language))
        spans.back().sentence_end = false;
    const size_t first = steps_.size();
    size_t seg = 0;   // spans and segments_ both rise: each span starts its search where the last one left off
    for (const TextSpan& span : spans) {
        SpeakStep step;
        step.text = text_.substr(span.offset, span.length);
        step.rate_adj = rate_adj_;
        step.volume = volume_;
        step.sentence_end = span.sentence_end;
        step.synth_flags = span.join;
        const size_t end = span.offset + span.length;
        while (seg < segments_.size() && segments_[seg].run_offset + segments_[seg].length <= span.offset) ++seg;
        for (size_t k = seg; k < segments_.size() && segments_[k].run_offset < end; ++k) {   // the fragments this piece draws on
            const Segment& g = segments_[k];
            if (g.run_offset + g.length <= span.offset) continue;
            const size_t from = std::max(g.run_offset, span.offset);
            const ULONG skipped = static_cast<ULONG>(std::min<size_t>(from - g.run_offset, g.src_length));
            step.sources.push_back({from - span.offset, g.src_offset + skipped, g.src_length - skipped});
        }
        const SourceRange range = source_range(step, 0, step.text.size());
        step.src_offset = range.offset;
        step.src_length = range.length;
        push(std::move(step));
    }
    size_t i = 0;
    size_t last_offset = 0;
    for (Mark& m : marks_) {
        if (spans.empty()) {
            waiting_.push_back(std::move(m.name));
            continue;
        }
        if (m.run_offset < last_offset) i = 0;   // marks come in text order, so the span search goes on from the last one
        last_offset = m.run_offset;
        while (i < spans.size() && m.run_offset > spans[i].offset + spans[i].length) ++i;
        if (i == spans.size()) {
            SpeakStep& last = steps_[first + spans.size() - 1];
            last.bookmarks.push_back({std::move(m.name), last.text.size()});
        } else {
            const size_t at = m.run_offset > spans[i].offset ? m.run_offset - spans[i].offset : 0;
            steps_[first + i].bookmarks.push_back({std::move(m.name), at});
        }
    }
    has_text_ = false;
    text_.clear();
    segments_.clear();
    marks_.clear();
}

// QuickStart's ramp over the spans of the plan's first run (build_steps).
void StepBuilder::ramp(std::vector<TextSpan>& spans) const {
    std::vector<TextSpan> out;
    const std::wstring_view text(text_);
    size_t prev = 0;   // the weight of the part before; 0 before the first
    bool on = true;
    for (const TextSpan& span : spans) {
        if (!on) {
            out.push_back(span);
            continue;
        }
        size_t start = 0;   // within the span
        uint8_t join_prev = span.join & 2;   // the splitter's own joins stay: this one on the first part, 1 on the last
        for (;;) {
            const std::wstring_view rest = text.substr(span.offset + start, span.length - start);
            const size_t weight = text_weight(rest);
            const size_t target = prev == 0 ? quick_.first_target : static_cast<size_t>(static_cast<double>(prev) * quick_.growth);
            const size_t over = prev == 0 ? quick_.first_over : target + target / 2;
            const size_t cut = weight > over ? quick_cut(rest, target, quick_.min_words, quick_.language) : 0;
            if (cut == 0) {
                out.push_back({span.offset + start, rest.size(), span.sentence_end, static_cast<uint8_t>(join_prev | (span.join & 1))});
                prev = weight;
                break;
            }
            const bool clause = is_clause_mark(rest[cut - 1]) || rest[cut - 1] == L'\u060C';
            out.push_back({span.offset + start, cut, false, static_cast<uint8_t>(join_prev | (clause ? 0 : 1))});
            join_prev = clause ? 0 : 2;
            prev = text_weight(rest.substr(0, cut));
            size_t next = cut;
            while (next < rest.size() && is_text_space(rest[next])) ++next;
            start += next;
        }
        if (static_cast<double>(prev) * quick_.growth >= static_cast<double>(max_weight_)) on = false;   // sentence-sized from here on
    }
    spans = std::move(out);
}

// A new step takes the bookmarks waiting for one, at its start.
void StepBuilder::push(SpeakStep step) {
    for (std::wstring& name : waiting_) step.bookmarks.push_back({std::move(name), 0});
    waiting_.clear();
    steps_.push_back(std::move(step));
}

std::vector<SpeakStep> StepBuilder::finish() {
    flush(false);
    if (!steps_.empty()) {   // bookmarks with no step after them: the end of the last step
        SpeakStep& last = steps_.back();
        const size_t end = last.kind == SpeakStep::Kind::Piece ? last.text.size() : last.silence_ms;
        for (std::wstring& name : waiting_) last.bookmarks.push_back({std::move(name), end});
    }
    waiting_.clear();
    for (auto it = steps_.rbegin(); it != steps_.rend(); ++it) {
        if (it->kind != SpeakStep::Kind::Piece) continue;
        it->last_in_plan = true;
        break;
    }
    return std::move(steps_);
}

// Where piece.text[pos] came from, as [begin, end): empty for a character past its fragment's own text (a space
// build_steps put in), which maps to that fragment's end.
void locate(const SpeakStep& piece, size_t pos, ULONG& begin, ULONG& end) {
    const SourceSpan* span = nullptr;
    for (const SourceSpan& s : piece.sources) {
        if (s.char_offset > pos) break;
        span = &s;
    }
    if (!span) {
        begin = end = piece.src_offset;
        return;
    }
    const size_t rel = pos - span->char_offset;
    if (rel < span->src_length) {
        begin = span->src_offset + static_cast<ULONG>(rel);
        end = begin + 1;
    } else {
        begin = end = span->src_offset + span->src_length;
    }
}

} // namespace

std::vector<SpeakStep> build_steps(const std::vector<PlanItem>& plan, size_t max_weight, size_t early_over,
                                   size_t early_min_side) {
    StepBuilder builder(max_weight, early_over, early_min_side);
    for (const PlanItem& item : plan) builder.add(item);
    return builder.finish();
}

std::vector<SpeakStep> build_steps(const std::vector<PlanItem>& plan, size_t max_weight, const QuickStartCut& quick) {
    StepBuilder builder(max_weight, quick);
    for (const PlanItem& item : plan) builder.add(item);
    return builder.finish();
}

SkipPlan plan_sentence_skip(const std::vector<SkipPiece>& pieces, size_t first, bool current, long count) {
    SkipPlan plan;
    size_t i = first;
    // Drops the pieces of one sentence from i on, up to and including its sentence end; true when one was not passed
    // over already (the sentence counts).
    const auto drop_sentence = [&] {
        bool any = false;
        while (i < pieces.size()) {
            const SkipPiece& p = pieces[i];
            if (!p.passed_over) { plan.drop.push_back(i); any = true; }
            ++i;
            if (p.sentence_end) break;
        }
        return any;
    };
    if (current) {
        plan.skipped = 1;
        if (first > 0 && first - 1 < pieces.size() && !pieces[first - 1].sentence_end) drop_sentence();   // the rest of it
    }
    while (i < pieces.size() && plan.skipped < count)
        if (drop_sentence()) ++plan.skipped;
    return plan;
}

namespace {
// `step` starts exactly where `before`, the step before it, ended: both pieces of one run (no spell-out between, the
// same rate and volume) and its first character right after the other's last. True for a hard cut of the splitter
// (no space or clause mark within the budget); false for a cut at whitespace or after a clause mark, which skips the
// whitespace, and between runs, which markup separates.
bool continues(const SpeakStep& before, const SpeakStep& step) {
    // A sentence end is never a hard cut, though the next sentence can start right at it: "「本当？！」「うん」".
    return before.kind == SpeakStep::Kind::Piece && step.kind == SpeakStep::Kind::Piece && !before.spell_out && !step.spell_out &&
           !before.sentence_end &&
           before.rate_adj == step.rate_adj && before.volume == step.volume && before.src_offset + before.src_length == step.src_offset;
}

// What a spelled-out mark or sign is called, for the voices that are silent for it alone: a mark between commas is a
// pause to Kokoro, and most signs its G2P drops. nullptr: the voice says the sign itself. (A currency sign alone is to
// the English G2P only a unit for every number after it: "$, 5, 2" as "five dollars, two dollars".) kokoro_test holds
// the table against every voice's G2P. The names of the other languages are the text-to-speech names of Unicode CLDR 48
// (common/annotations/es.xml and so on, https://github.com/unicode-org/cldr, Unicode License v3), but a keyword of the
// same entry for "-" and "'", whose names are longer ("guion menos"), and those of the curly marks for the straight
// ones; CLDR has none for "(", named after its ")" and "[".
constexpr std::string_view kMarkLanguages[] = {"en", "es", "fr", "it", "pt", "hi"};
struct Mark { wchar_t mark; const wchar_t* names[std::size(kMarkLanguages)]; };
constexpr Mark kMarks[] = {
    {L'.', {L"dot", L"punto", L"point", L"punto", L"ponto final", L"विराम"}},
    {L',', {L"comma", L"coma", L"virgule", L"virgola", L"vírgula", L"कॉमा"}},
    {L';', {L"semicolon", L"punto y coma", L"point-virgule", L"punto e virgola", L"ponto e vírgula", L"सेमीकोलन"}},
    {L':', {L"colon", L"dos puntos", L"deux-points", L"due punti", L"dois pontos", L"कोलन"}},
    {L'?', {L"question mark", L"interrogación de cierre", L"point d'interrogation", L"punto interrogativo", L"ponto de interrogação", L"प्रश्नवाचक चिह्न"}},
    {L'!', {L"exclamation mark", L"exclamación de cierre", L"point d'exclamation", L"punto esclamativo", L"ponto de exclamação", L"विस्मयादिबोधक चिह्न"}},
    {L'(', {L"open parenthesis", L"paréntesis de apertura", L"parenthèse ouvrante", L"parentesi di apertura", L"parêntese de abertura", L"खुला कोष्ठक"}},
    {L')', {L"close parenthesis", L"paréntesis de cierre", L"parenthèse fermante", L"parentesi di chiusura", L"parêntese de fechamento", L"बंद कोष्ठक"}},
    {L'[', {L"open bracket", L"corchete de apertura", L"crochet ouvrant", L"parentesi quadra aperta", L"colchete quadrado de abertura", L"खुला वर्ग कोष्ठक"}},
    {L']', {L"close bracket", L"corchete de cierre", L"crochet fermant", L"parentesi quadra chiusa", L"colchete quadrado de fechamento", L"बंद वर्ग ब्रेकेट"}},
    {L'{', {L"open brace", L"llave de apertura", L"accolade ouvrante", L"parentesi graffa aperta", L"chave de abertura", L"खुला कर्ली ब्रेकेट"}},
    {L'}', {L"close brace", L"llave de cierre", L"accolade fermante", L"parentesi graffa chiusa", L"chave de fechamento", L"बंद कर्ली ब्रेकेट"}},
    {L'-', {L"hyphen", L"guion", L"trait d'union", L"trattino", L"hífen", L"हाइफ़न"}},
    {L'_', {L"underscore", L"guion bajo", L"trait de soulignement", L"trattino basso", L"traço baixo", L"नीचे लाइन"}},
    {L'#', {L"hash", nullptr, L"symbole dièse", nullptr, L"cerquilha", nullptr}},
    {L'"', {L"quote", L"comillas", L"guillemet", L"virgolette", L"aspas", L"कोट"}},
    {L'\'', {L"apostrophe", L"apóstrofo", L"apostrophe", L"apostrofo", L"apóstrofo", L"अपॉस्ट्रॉफ़ी"}},
    {L'/', {nullptr, nullptr, L"slash", nullptr, L"barra", nullptr}},
    {L'\\', {L"backslash", L"barra invertida", L"antislash", nullptr, L"barra inversa", nullptr}},
    {L'=', {nullptr, nullptr, L"égal", nullptr, nullptr, nullptr}},
    {L'<', {L"less than", L"menor que", L"inférieur à", L"minore", L"menor que", L"इससे छोटा"}},
    {L'>', {L"greater than", L"mayor que", L"supérieur à", L"maggiore", L"maior que", L"इस से बड़ा"}},
    {L'~', {L"tilde", nullptr, nullptr, nullptr, L"til", nullptr}},
    {L'^', {L"caret", nullptr, L"accent circonflexe", L"accento circonflesso", L"acento circunflexo", L"स्वरित स्वरोच्चारण"}},
    {L'|', {L"vertical bar", L"línea vertical", L"ligne verticale", L"linea verticale", L"linha vertical", L"ऊर्ध्वाधर रेखा"}},
    {L'`', {L"backtick", L"acento grave", L"accent grave", L"accento grave", L"acento grave", L"मंद स्वरोच्चारण"}},
    {L'$', {L"dollar", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {L'£', {L"pound", nullptr, nullptr, nullptr, nullptr, L"पाउंड"}},
    {L'€', {L"euro", nullptr, nullptr, nullptr, nullptr, L"यूरो"}},
    {L'…', {L"ellipsis", L"puntos suspensivos", L"points de suspension", L"puntini di sospensione", L"reticências", L"एलिप्सिस"}},
    {L'–', {L"en dash", L"guion corto", L"tiret demi-cadratin", L"trattino corto", L"meia-risca", L"एन डैश"}},
    {L'—', {L"em dash", L"raya", L"tiret cadratin", L"trattino lungo", L"travessão", L"एम डैश"}},
    {L'“', {L"open quote", L"comillas dobles izquierdas", L"guillemet droit gauche", L"virgolette a sinistra", L"aspas esquerdas", L"बायां कोट चिह्न"}},
    {L'”', {L"close quote", L"comillas dobles derechas", L"guillemet droit droit", L"virgolette a destra", L"aspas direitas", L"दायां कोट चिह्न"}},
    {L'‘', {L"open single quote", L"apóstrofo izquierdo", L"apostrophe gauche", L"virgoletta a sinistra", L"apóstrofo esquerdo", L"बायां अपॉस्ट्रॉफ़ी"}},
    {L'’', {L"close single quote", L"apóstrofo derecho", L"apostrophe droite", L"virgoletta a destra", L"apóstrofo direito", L"दायां अपॉस्ट्रॉफ़ी"}},
    {L'«', {L"left angle quote", L"comillas latinas de apertura", L"guillemet gauche", L"virgolette basse doppie aperte", L"aspas em linha para a esquerda", L"बायां ग्युमेट"}},
    {L'»', {L"right angle quote", L"comillas latinas de cierre", L"guillemet droit", L"virgolette basse doppie chiuse", L"aspas em linha para a direita", L"दायां ग्युमेट"}},
    {L'¿', {L"inverted question mark", L"interrogación de apertura", L"point d'interrogation inversé", L"punto interrogativo al contrario", L"ponto de interrogação invertido", L"उल्टा प्रश्नवाचक चिह्न"}},
    {L'¡', {L"inverted exclamation mark", L"exclamación de apertura", L"point d'exclamation inversé", L"punto esclamativo al contrario", L"ponto de exclamação invertido", L"उलटा विस्मयबोधक चिह्न"}},
    {L'•', {L"bullet", L"bolo", L"puce", L"punto elenco", L"ponto lista", L"बुलेट"}},
    {L'·', {L"middle dot", nullptr, nullptr, L"punto mediano", nullptr, L"मध्य डॉट"}},
    {L'§', {L"section sign", nullptr, L"section", nullptr, nullptr, L"सेक्शन"}},
    {L'°', {nullptr, nullptr, nullptr, nullptr, nullptr, L"डिग्री"}},
    {L'©', {L"copyright", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {L'®', {L"registered", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {L'™', {L"trademark", nullptr, nullptr, nullptr, nullptr, nullptr}},
    {L'¥', {L"yen", L"yen", nullptr, L"simbolo dello yen", nullptr, L"येन"}},
    {L'¢', {L"cent", L"céntimo", nullptr, L"centesimo", nullptr, L"सेंट"}},
    {L'×', {L"multiplication sign", L"signo de multiplicación", nullptr, L"segno di moltiplicazione", nullptr, L"गुणा का चिह्न"}},
    {L'÷', {L"division sign", L"signo de división", nullptr, L"segno di divisione", nullptr, L"भाग चिह्न"}},
    {L'±', {L"plus minus", nullptr, nullptr, nullptr, nullptr, nullptr}},
};

// A spelled-out text ("c, a, t") as the voice reads it character by character: the marks it is silent for by their
// names, and for an English voice "a" as "a.": alone before a comma or at the end it is the article ("uh").
std::wstring spelling(const std::wstring& text, bool english_voice, std::string_view language) {
    const std::string_view primary = english_voice ? kMarkLanguages[0] : language.substr(0, language.find('-'));
    const size_t column = static_cast<size_t>(std::find_if(std::begin(kMarkLanguages), std::end(kMarkLanguages), [&](std::string_view code) {
        return primary.size() == code.size() && std::equal(primary.begin(), primary.end(), code.begin(), [](char a, char b) { return (a | 0x20) == b; });
    }) - std::begin(kMarkLanguages));
    if (column == std::size(kMarkLanguages)) return text;   // a language without names
    std::wstring out;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find(L", ", at + 1), text.size());   // at + 1: the character may be a comma
        const std::wstring_view c = std::wstring_view(text).substr(at, end - at);
        const auto mark = std::find_if(std::begin(kMarks), std::end(kMarks), [&](const Mark& m) { return c.size() == 1 && c[0] == m.mark; });
        if (english_voice && (c == L"a" || c == L"A")) out.append(c).append(L".");
        else if (mark != std::end(kMarks) && mark->names[column]) out += mark->names[column];
        else out += c;
        if (end == text.size()) break;
        out += L", ";
        at = end + 2;
    }
    return out;
}
} // namespace

std::vector<std::wstring> spoken_texts(const std::vector<SpeakStep>& steps, const TextRules& rules, bool english_voice,
                                       const BiasDictionary* bias, std::string_view language) {
    std::vector<std::wstring> said(steps.size());
    RunState run;   // the repeated symbol, the symbol run, the letter run, the word and the link the piece before ended in
    for (size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].kind != SpeakStep::Kind::Piece) continue;
        if (i == 0 || !continues(steps[i - 1], steps[i])) run = RunState{};
        said[i] = apply_text_rules(steps[i].text, rules, english_voice, &run, bias, language);
        if (steps[i].spell_out) said[i] = spelling(said[i], english_voice, language);
    }
    return said;
}

SourceRange source_range(const SpeakStep& piece, size_t char_offset, size_t length) {
    ULONG first_begin = 0, first_end = 0;
    locate(piece, char_offset, first_begin, first_end);
    if (length == 0) return {first_begin, 0};
    ULONG last_begin = 0, last_end = 0;
    locate(piece, char_offset + length - 1, last_begin, last_end);
    return {first_begin, last_end > first_begin ? last_end - first_begin : 0};
}

} // namespace kokoro_sapi
