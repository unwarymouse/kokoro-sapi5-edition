// ISpTTSEngine::Speak (spec 3.4): the fragment list becomes steps (speak_plan.h): sentence pieces cut from runs of
// fragments that share their rate and volume, with the bookmarks placed inside them, and silences; the first sentences
// are cut short and then longer, so the listener waits only for a short first part and every later one is ready
// before the one before it has played (spec 3.4b C, the QuickStart setting, text_split.h QuickStartCut). What a
// piece says goes through the speech text rules first (spec 3.4a: links, symbol runs, repeated letters, the lexicon's
// replacements, Roman numerals, the normalization bias, the swear filter, long words, numbers); its events keep the
// original text. The voice host synthesizes the pieces, two requests in flight, and the audio goes to SAPI in slices of
// at most 100 ms with GetActions polled before each one. Everything here lives for one Speak call; only the host
// connection (CKokoroEngine::client), the lexicon (CKokoroEngine::lexicon) and the bias dictionary (CKokoroEngine::bias)
// outlive it.
#include "engine.h"
#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include "logger.h"
#include "paths.h"
#include "rate_map.h"
#include "pcm.h"
#include "speak_plan.h"
#include "text_rules.h"
#include "text_split.h"
#include "utf.h"
#include "voice_catalogue.h"

namespace kokoro_sapi::engine {

namespace {

constexpr size_t kMaxPieceWeight = 200;      // no piece weighs more than 200 characters
constexpr size_t kSliceSamples = 2400;       // 100 ms at 24000 Hz: the most one Write carries
constexpr size_t kWindow = 2;                // SYNTH requests in flight
constexpr DWORD kDrainMs = 250;              // at the end: how long cancelled requests may take to answer
constexpr DWORD kPieceTimeoutMs = 90000;     // a host that is alive but has not finished a piece by then counts as lost

// %LOCALAPPDATA%\Kokoro TTS\logs\sapi.log, opened on first use: debug on, or a failure to record.
Logger& engine_log() {
    static std::once_flag once;
    std::call_once(once, [] {
        global_log().open(join_path(log_dir(), L"sapi.log"));
    });
    return global_log();
}

// For Speak's catch blocks: a log line that cannot throw on its way out.
void log_quietly(const char* what) noexcept {
    try {
        engine_log().log("%s", what);
    } catch (...) {
    }
}

uint64_t silence_samples(ULONG ms) { return (static_cast<uint64_t>(ms) * proto::kOutputSampleRate + 500) / 1000; }

class SpeakSession {
public:
    SpeakSession(CKokoroEngine& engine, ISpTTSEngineSite* site) : engine_(engine), site_(site) {}
    HRESULT run(const SPVTEXTFRAG* frags);
private:
    enum class Outcome { Done, Aborted, Failed };   // Failed: hr_ says why
    enum class Flow { Go, Abort, Skip, Fail };       // how a write ended
    enum class PieceResult { Ok, Cancelled, Error, Lost, Aborted };
    // A Piece step on its way. text: what it says (the text rules applied), as sent; silent: nothing but whitespace
    // is left of it, so it is never sent and has no audio, pause or sentence event (its bookmarks still fire).
    struct Piece { size_t step = 0; uint32_t request_id = 0; bool skipped = false; std::string text; bool silent = false; };

    // SAPI side
    DWORD actions();                                  // GetActions; re-reads rate and volume when they changed
    bool aborted() { return (actions() & SPVES_ABORT) != 0; }
    void poll_rate_volume();
    bool wants(SPEVENTENUM e) const { return (interest_ & (1ull << e)) != 0; }
    SPEVENT bookmark_event(const std::wstring& name, ULONGLONG offset) const;
    void add_bookmarks_here(const SpeakStep& s);
    std::vector<SPEVENT> piece_events(size_t step, uint64_t piece_bytes) const;
    Flow write_samples(const int16_t* pcm, size_t count, ULONG step_volume, std::vector<SPEVENT>* events);
    Flow write_silence_ms(ULONG ms);
    Flow speak_silence(const SpeakStep& s);
    bool take_skip();
    void complete_skip(size_t first, long current);
    // host side
    bool choose_voice();
    Outcome prepare();
    void rewrite_pieces();
    HRESULT connect();                                // S_FALSE: aborted while connecting
    void drop_connection();
    bool send_piece(Piece& piece);
    bool top_up();
    PieceResult collect(const Piece& piece, std::vector<int16_t>& pcm);
    void forget_request(uint32_t id);
    Outcome recover(size_t k, bool& left_out);
    void cancel_outstanding();
    // the steps
    Outcome execute();
    Outcome speak_piece(size_t k);
    Outcome fail(HRESULT hr) { hr_ = hr; return Outcome::Failed; }

    CKokoroEngine& engine_; ISpTTSEngineSite* site_;
    UserSettings settings_; TokenPaths paths_; VoiceInfo voice_; std::wstring voice_id_; std::string voice_utf8_;
    ULONGLONG interest_ = 0; long rate_ = 0; USHORT volume_ = 100; ULONGLONG bytes_ = 0;
    std::vector<SpeakStep> steps_;
    std::vector<Piece> pieces_;            // the Piece steps, in plan order
    size_t send_next_ = 0;                 // the next piece to send
    std::vector<uint32_t> in_flight_;      // request ids sent and not yet DONE
    std::vector<uint32_t> cancelled_;      // request ids a skip cancelled whose DONE has not come yet
    int losses_ = 0;                       // hosts lost since a piece last had its DONE (recover)
    bool progress_ = false;                // a piece had its DONE in this Speak
    long skip_count_ = 0;                  // the forward skip take_skip() accepted
    bool skipped_to_end_ = false;          // a skip asked for more sentences than were left: no silence after it either
    bool stream_suspect_ = false;          // an abort cut a read short: the stream may sit mid-frame
    HRESULT hr_ = S_OK;
    std::vector<int16_t> slice_;           // one slice with the gain applied
    size_t pieces_written_ = 0;            // the pieces the host spoke
    size_t pieces_failed_ = 0;             // the pieces it reported an error for
    bool in_sentence_ = false;             // an earlier piece of the current sentence had its sentence event
};

DWORD SpeakSession::actions() {
    const DWORD a = site_->GetActions();
    if (a & (SPVES_RATE | SPVES_VOLUME)) poll_rate_volume();
    return a;
}

void SpeakSession::poll_rate_volume() {
    site_->GetRate(&rate_);
    site_->GetVolume(&volume_);
}

// wParam is the name as a number ("42" -> 42, else 0). SAPI copies the string in AddEvents.
SPEVENT SpeakSession::bookmark_event(const std::wstring& name, ULONGLONG offset) const {
    SPEVENT e{};
    e.eEventId = SPEI_TTS_BOOKMARK;
    e.elParamType = SPET_LPARAM_IS_STRING;
    e.ullAudioStreamOffset = offset;
    e.wParam = static_cast<WPARAM>(_wtol(name.c_str()));
    e.lParam = reinterpret_cast<LPARAM>(name.c_str());
    return e;
}

// A step whose audio is not written (skipped, cancelled, failed by the host): its bookmarks still fire, here.
void SpeakSession::add_bookmarks_here(const SpeakStep& s) {
    if (!wants(SPEI_TTS_BOOKMARK) || s.bookmarks.empty()) return;
    std::vector<SPEVENT> events;
    for (const BookmarkAt& b : s.bookmarks) events.push_back(bookmark_event(b.name, bytes_));
    site_->AddEvents(events.data(), static_cast<ULONG>(events.size()));
}

// The piece's bookmarks, its sentence event and, unless it is spelled out, one word event per word. Words are spread
// over the piece's audio in proportion to their weights; a bookmark goes with the first word at or after it (or at
// the end of the audio). Offsets are absolute (from bytes_) and non-decreasing; at one offset a bookmark comes first.
// For sentences and words wParam/lParam are the length and offset in the application's text. Only the events the
// application asked for. A sentence cut into pieces (QuickStart, the splitter, a change of rate or volume) has one
// sentence event, at its first piece that is heard, whose length reaches to the end of its last piece.
std::vector<SPEVENT> SpeakSession::piece_events(size_t step, uint64_t piece_bytes) const {
    const SpeakStep& p = steps_[step];
    std::vector<SPEVENT> events;
    const std::vector<TextSpan> words = split_words(p.text);
    const std::vector<uint64_t> offsets = place_word_offsets(p.text, words, piece_bytes);
    if (wants(SPEI_TTS_BOOKMARK))
        for (const BookmarkAt& b : p.bookmarks)
            events.push_back(bookmark_event(b.name, bytes_ + place_bookmark_offset(p.text, words, offsets, b.char_offset, piece_bytes)));
    if (!in_sentence_ && wants(SPEI_SENTENCE_BOUNDARY)) {
        ULONG end = p.src_offset + p.src_length;
        for (size_t i = step; i < steps_.size(); ++i) {
            if (steps_[i].kind != SpeakStep::Kind::Piece) continue;
            end = std::max(end, steps_[i].src_offset + steps_[i].src_length);
            if (steps_[i].sentence_end) break;
        }
        SPEVENT e{};
        e.eEventId = SPEI_SENTENCE_BOUNDARY;
        e.elParamType = SPET_LPARAM_IS_UNDEFINED;
        e.ullAudioStreamOffset = bytes_;
        e.wParam = end - p.src_offset;
        e.lParam = static_cast<LPARAM>(p.src_offset);
        events.push_back(e);
    }
    if (!p.spell_out && wants(SPEI_WORD_BOUNDARY)) {
        for (size_t i = 0; i < words.size(); ++i) {
            const SourceRange src = source_range(p, words[i].offset, words[i].length);   // through the fragments
            SPEVENT e{};
            e.eEventId = SPEI_WORD_BOUNDARY;
            e.elParamType = SPET_LPARAM_IS_UNDEFINED;
            e.ullAudioStreamOffset = bytes_ + offsets[i];
            e.wParam = src.length;
            e.lParam = static_cast<LPARAM>(src.offset);
            events.push_back(e);
        }
    }
    std::stable_sort(events.begin(), events.end(),
                     [](const SPEVENT& a, const SPEVENT& b) { return a.ullAudioStreamOffset < b.ullAudioStreamOffset; });
    return events;
}

// Writes `count` samples (pcm nullptr: silence) in slices of at most 100 ms. Before each slice: GetActions (abort,
// skip, rate, volume), then the events that fall inside the slice, so each is queued before the Write that carries
// its audio and none for audio that is never written; after the last slice, the events at its end. A skip drops the
// rest of the audio with its word events, but its bookmarks still fire, where the audio stopped. The volume is the
// one of the moment: the program's times the step's times the user's VolumeBoost, through the soft limiter (spec
// 3.4a). Bytes are counted as asked; pcbWritten is not to be trusted.
SpeakSession::Flow SpeakSession::write_samples(const int16_t* pcm, size_t count, ULONG step_volume,
                                               std::vector<SPEVENT>* events) {
    static const int16_t kZeros[kSliceSamples] = {};
    size_t next_event = 0;
    auto queue_events = [&](ULONGLONG before) {   // the events at offsets below `before`, in one call
        size_t end = next_event;
        while (events && end < events->size() && (*events)[end].ullAudioStreamOffset < before) ++end;
        if (end > next_event) site_->AddEvents(events->data() + next_event, static_cast<ULONG>(end - next_event));
        next_event = end;
    };
    for (size_t pos = 0; pos < count;) {
        const DWORD a = actions();
        if (a & SPVES_ABORT) return Flow::Abort;
        if ((a & SPVES_SKIP) && take_skip()) {
            std::vector<SPEVENT> marks;
            for (size_t i = next_event; events && i < events->size(); ++i) {
                if ((*events)[i].eEventId != SPEI_TTS_BOOKMARK) continue;
                marks.push_back((*events)[i]);
                marks.back().ullAudioStreamOffset = bytes_;
            }
            if (!marks.empty()) site_->AddEvents(marks.data(), static_cast<ULONG>(marks.size()));
            return Flow::Skip;
        }
        const size_t n = std::min(kSliceSamples, count - pos);
        const ULONGLONG end = bytes_ + n * sizeof(int16_t);
        queue_events(end);
        const int16_t* data = kZeros;
        if (pcm) {
            data = pcm + pos;
            const float gain = (static_cast<float>(volume_) / 100.0f) * (static_cast<float>(step_volume) / 100.0f)
                             * (static_cast<float>(settings_.volume_boost) / 100.0f);
            if (gain != 1.0f) {
                slice_.assign(data, data + n);
                apply_gain_limited(slice_, gain);
                data = slice_.data();
            }
        }
        ULONG written = 0;
        const HRESULT hr = site_->Write(data, static_cast<ULONG>(n * sizeof(int16_t)), &written);
        if (FAILED(hr)) {
            engine_log().log("Write failed (0x%08lX)", static_cast<unsigned long>(hr));
            hr_ = hr;
            return Flow::Fail;
        }
        bytes_ = end;
        pos += n;
    }
    queue_events(ULLONG_MAX);   // the events at the end of the audio, or all of them when there is none
    return Flow::Go;
}

// The pause between sentences.
SpeakSession::Flow SpeakSession::write_silence_ms(ULONG ms) {
    return write_samples(nullptr, static_cast<size_t>(std::min<uint64_t>(silence_samples(ms), SIZE_MAX)), 100, nullptr);
}

// A Silence step; its bookmarks go before the silence (char_offset 0) or after it.
SpeakSession::Flow SpeakSession::speak_silence(const SpeakStep& s) {
    const uint64_t samples = silence_samples(s.silence_ms);
    std::vector<SPEVENT> events;
    if (wants(SPEI_TTS_BOOKMARK))
        for (const BookmarkAt& b : s.bookmarks)
            events.push_back(bookmark_event(b.name, b.char_offset == 0 ? bytes_ : bytes_ + samples * sizeof(int16_t)));
    return write_samples(nullptr, static_cast<size_t>(std::min<uint64_t>(samples, SIZE_MAX)), 100, &events);
}

// SPVES_SKIP: a forward skip by sentences is taken (true, the count in skip_count_); a backward skip, a restart of
// the current sentence (0) or another unit is answered at once with "none skipped".
bool SpeakSession::take_skip() {
    SPVSKIPTYPE type = SPVST_SENTENCE;
    long count = 0;
    if (SUCCEEDED(site_->GetSkipInfo(&type, &count)) && type == SPVST_SENTENCE && count > 0) {
        skip_count_ = count;
        return true;
    }
    site_->CompleteSkip(0);
    return false;
}

// Ends the skip take_skip() took. `current` (0 or 1): piece first - 1's audio, pause or following silence was cut
// short. plan_sentence_skip says which pieces from `first` on to drop: the rest of the current piece's sentence when
// it did not end one (an early cut's first part), then whole sentences until skip_count_ are skipped or the plan
// ends. Dropped requests in flight are cancelled and move from the window to cancelled_ (their frames are passed over
// when they come, and the end of the Speak waits for their DONE). Silences and silent pieces are not sentences and
// stay, unless the skip asked for more sentences than were left: SAPI then wants the Speak to end. The bookmarks of
// what is dropped still fire. SAPI hears how many sentences were really skipped.
void SpeakSession::complete_skip(size_t first, long current) {
    std::vector<SkipPiece> view;
    view.reserve(pieces_.size());
    for (const Piece& p : pieces_) view.push_back({steps_[p.step].sentence_end, p.skipped || p.silent});
    const SkipPlan plan = plan_sentence_skip(view, first, current > 0, skip_count_);
    for (const size_t i : plan.drop) {
        Piece& p = pieces_[i];
        p.skipped = true;
        const auto it = std::find(in_flight_.begin(), in_flight_.end(), p.request_id);
        if (p.request_id != 0 && it != in_flight_.end()) {
            engine_.client().send_cancel(p.request_id);   // a host that is gone shows up at the next read
            in_flight_.erase(it);
            cancelled_.push_back(p.request_id);
        }
    }
    if (plan.skipped < skip_count_) skipped_to_end_ = true;
    site_->CompleteSkip(plan.skipped);
    skip_count_ = 0;
}

// The voice: the user's choice when the catalogue has it, else the token's default, else the catalogue's own default.
// Chosen before the text is cut, which goes by its language. False (logged): there is no catalogue.
bool SpeakSession::choose_voice() {
    paths_ = engine_.paths();
    if (paths_.install_dir.empty()) {   // Speak without SetObjectToken: a relative path would name the program's own folder
        engine_log().log("no voice token was set: nothing can speak");
        return false;
    }
    std::string problem;
    const VoiceCatalogue& catalogue = engine_.catalogue().current(catalogue_path(paths_.model_dir), problem);
    if (!problem.empty()) engine_log().log("voice catalogue: %s", problem.c_str());
    if (catalogue.empty()) {
        engine_log().log("no voice catalogue in %ls: nothing can speak", paths_.model_dir.c_str());
        return false;
    }
    const std::wstring wanted = settings_.active_voice.empty() ? paths_.default_voice : settings_.active_voice;
    const VoiceInfo* voice = catalogue.find(wanted);
    if (!voice) {
        voice = catalogue.find(paths_.default_voice);
        if (!voice) voice = catalogue.find(catalogue.default_voice);
        engine_log().log("voice %ls is not in the catalogue: using %ls", wanted.c_str(), voice->id.c_str());
    }
    voice_ = *voice;
    voice_id_ = voice_.id;
    voice_utf8_ = to_utf8(voice_.id);
    return true;
}

// What each piece says, and a connection to the host (none when the text rules left nothing to say).
SpeakSession::Outcome SpeakSession::prepare() {
    rewrite_pieces();
    if (std::all_of(pieces_.begin(), pieces_.end(), [](const Piece& p) { return p.silent; })) return Outcome::Done;
    const HRESULT hr = connect();
    if (hr == S_FALSE) return Outcome::Aborted;
    return FAILED(hr) ? fail(hr) : Outcome::Done;
}

// What each piece says (spec 3.4a), worked out once per Speak with one look at the lexicon file and one at the bias
// dictionary it names: links, symbol runs, repeated letters, the user's replacements, for an English voice Roman
// numerals, the normalization bias, the swear filter (the default English list for an English voice only), long words
// and, for an English voice, the numbers Kokoro's English G2P misreads (spoken_texts: a
// symbol or letter run, or a word, cut into pieces goes on from piece to piece). The bias, for an English voice like
// the numbers, is Common's dictionary with the field's over it (BiasCache); a bias file that is missing adds nothing,
// one that fails keeps what it last gave, each logged once for each state the file is found in. A piece left with
// nothing but whitespace is silent (a skipped long word or link can leave one); the last piece that is heard ends the
// utterance (no sentence pause after it).
void SpeakSession::rewrite_pieces() {
    std::string problem;
    const TextRules& rules = engine_.lexicon().current(problem);
    // engine_log(), not global_log(): a failure is recorded even with debug off (the log opens on first use).
    if (!problem.empty()) engine_log().log("speech text rules: %s; the rules in use stay", problem.c_str());
    problem.clear();
    const bool english = voice_.english();
    const BiasDictionary* bias = engine_.bias().current(paths_.install_dir, rules.bias, problem);
    if (!problem.empty()) engine_log().log("normalization bias %ls: %s", rules.bias.c_str(), problem.c_str());
    const std::vector<std::wstring> said = spoken_texts(steps_, rules, english, bias, voice_.language);
    for (Piece& piece : pieces_) {
        const std::wstring& original = steps_[piece.step].text;
        const std::wstring& text = said[piece.step];
        piece.silent = std::all_of(text.begin(), text.end(), is_text_space);
        piece.text = to_utf8(text);
        if (settings_.debug && text != original) engine_log().log("text: %ls -> %ls", original.c_str(), text.c_str());
    }
    for (auto it = pieces_.rbegin(); it != pieces_.rend(); ++it) {
        if (it->silent) continue;
        steps_[it->step].last_in_plan = true;
        break;
    }
}

// Reuses the engine's connection (one host serves every voice); otherwise finds or starts the host and waits for its
// HELLO_OK (up to 30 s for a first model load), polling for an abort.
HRESULT SpeakSession::connect() {
    HostClient& client = engine_.client();
    if (client.connected()) return S_OK;
    HostLocation where;
    where.host_exe = join_path(join_path(paths_.install_dir, L"bin"), L"KokoroSapiHost.exe");
    where.model_dir = paths_.model_dir;
    where.espeak_data = join_path(paths_.install_dir, L"espeak-ng-data");
    std::wstring error;
    switch (client.connect(where, kHostConnectTimeoutMs, [this] { return aborted(); }, error)) {
    case HostClient::ConnectResult::Ok:
        return S_OK;
    case HostClient::ConnectResult::Aborted:
        return S_FALSE;
    default:
        engine_log().log("cannot reach the voice host: %ls", error.c_str());
        return E_FAIL;
    }
}

// The engine's connection is closed.
void SpeakSession::drop_connection() { engine_.client().close(); }

// The rate is the one of the moment the piece is sent: a rate change reaches the pieces not sent yet.
bool SpeakSession::send_piece(Piece& piece) {
    const SpeakStep& p = steps_[piece.step];
    HostClient& client = engine_.client();
    proto::SynthRequest r;
    r.request_id = client.next_request_id();
    r.voice_id = voice_utf8_;
    // Added in 64 bits: a rate_adj from the text's XML is as large as its writer made it, and the sum must not wrap.
    const long long rate = std::clamp<long long>(static_cast<long long>(rate_) + p.rate_adj, -10, 10);
    r.speed = kokoro_speed(settings_.speed, static_cast<int>(rate));
    r.text = piece.text;   // a copy: recover() may send it again
    r.flags = p.synth_flags;
    if (!client.send_synth(r)) return false;
    piece.request_id = r.request_id;
    in_flight_.push_back(r.request_id);
    return true;
}

// Keeps kWindow requests in flight, so the host synthesizes the next piece while this one plays. Skipped and silent
// pieces are passed over. After a lost host only one, until it has its DONE: another loss is then that piece's doing
// (recover). False: a send failed (the host is gone).
bool SpeakSession::top_up() {
    while (send_next_ < pieces_.size() && in_flight_.size() < (losses_ > 0 ? 1 : kWindow)) {
        Piece& p = pieces_[send_next_];
        if (!p.skipped && !p.silent && !send_piece(p)) return false;
        ++send_next_;
    }
    return true;
}

// Reads frames until the piece's DONE, collecting its audio. Frames of other requests (cancelled by a skip, or left
// from an earlier Speak) are passed over. A host whose pipe closes, or that has not finished the piece within
// kPieceTimeoutMs (alive but stuck, even in the middle of a frame, where read's own timeout no longer runs), is Lost.
SpeakSession::PieceResult SpeakSession::collect(const Piece& piece, std::vector<int16_t>& pcm) {
    HostClient& client = engine_.client();
    const ULONGLONG deadline = GetTickCount64() + kPieceTimeoutMs;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            engine_log().log("the voice host for %ls did not finish a piece in %lu s", voice_id_.c_str(), kPieceTimeoutMs / 1000);
            return PieceResult::Lost;
        }
        proto::Frame f;
        bool stop = false;
        const PipeStream::ReadStatus st = client.read(f, static_cast<DWORD>(deadline - now), [&] {
            stop = aborted();
            return stop || GetTickCount64() >= deadline;
        });
        if (st == PipeStream::ReadStatus::Aborted) {
            if (!stop) continue;   // the deadline, checked above
            stream_suspect_ = true;
            return PieceResult::Aborted;
        }
        if (st == PipeStream::ReadStatus::Timeout) continue;   // the deadline, checked above
        if (st != PipeStream::ReadStatus::Ok) return PieceResult::Lost;   // Closed
        if (f.type == proto::MsgType::Audio) {
            proto::AudioFrame a;
            if (proto::decode_audio(f.payload, a) && a.request_id == piece.request_id) pcm.insert(pcm.end(), a.pcm.begin(), a.pcm.end());
        } else if (f.type == proto::MsgType::Done) {
            proto::DoneMsg d;
            if (!proto::decode_done(f.payload, d)) continue;
            forget_request(d.request_id);
            if (d.request_id != piece.request_id) continue;
            if (d.status == proto::kDoneOk) return PieceResult::Ok;
            return d.status == proto::kDoneCancelled ? PieceResult::Cancelled : PieceResult::Error;
        } else if (f.type == proto::MsgType::Error) {
            proto::ErrorMsg e;
            if (proto::decode_error(f.payload, e) && (e.request_id == piece.request_id || e.request_id == 0))
                engine_log().log("voice host %ls: %s (request %u, code %d)", voice_id_.c_str(), e.message.c_str(), e.request_id, e.code);
        }
    }
}

// A request's DONE came: it is no longer in flight, nor waited for as a cancelled one.
void SpeakSession::forget_request(uint32_t id) {
    std::erase(in_flight_, id);
    std::erase(cancelled_, id);
}

// The host's pipe closed, a send failed, or the host stopped answering, with piece k not collected yet: a new
// connection, and k is sent again, alone. When that host is lost too, k is what hosts die of: it is left out (left_out,
// like a piece the host reports an error for) and the Speak goes on with the next one, so one bad piece does not
// silence the text after it. Fails when that next one loses a host as well, or when there is nothing else to say and
// nothing was said. A long Speak may lose any number of hosts as long as a piece gets its DONE in between.
SpeakSession::Outcome SpeakSession::recover(size_t k, bool& left_out) {
    drop_connection();
    in_flight_.clear();
    cancelled_.clear();
    ++losses_;
    left_out = losses_ == 2;
    const bool more = std::any_of(pieces_.begin() + static_cast<std::ptrdiff_t>(k) + 1, pieces_.end(),
                                  [](const Piece& p) { return !p.skipped && !p.silent; });
    if (losses_ > 2 || (left_out && !more && !progress_)) {
        engine_log().log("lost the voice host for %ls again: giving up on this utterance", voice_id_.c_str());
        return fail(E_FAIL);
    }
    send_next_ = left_out ? k + 1 : k;
    if (left_out) engine_log().log("lost the voice host for %ls twice at the same text: it is left out", voice_id_.c_str());
    if (left_out && !more) return Outcome::Done;
    engine_log().log("lost the voice host for %ls: reconnecting", voice_id_.c_str());
    const HRESULT hr = connect();
    if (hr == S_FALSE) return Outcome::Aborted;
    return FAILED(hr) ? fail(hr) : Outcome::Done;
}

// At the end of a Speak with requests outstanding (an abort, a failure, or requests a skip cancelled): CANCEL what is
// in flight, then read until every outstanding request, the cancelled ones included, has its DONE, so the connection
// is clean for the next Speak. When that takes longer than kDrainMs (a request in the middle of a long sentence), or
// an abort cut a read short (the stream may sit mid-frame), the connection is closed instead: the host drops a closed
// connection's work, and the next Speak reconnects in a few milliseconds.
void SpeakSession::cancel_outstanding() {
    HostClient& client = engine_.client();
    bool clean = client.connected() && !stream_suspect_;
    for (const uint32_t id : in_flight_) clean = clean && client.send_cancel(id);
    const ULONGLONG deadline = GetTickCount64() + kDrainMs;
    while (clean && !(in_flight_.empty() && cancelled_.empty())) {
        const ULONGLONG now = GetTickCount64();
        proto::Frame f;
        // The deadline again as the abort: the timeout ends no read that a host left in the middle of a frame.
        if (now >= deadline || client.read(f, static_cast<DWORD>(deadline - now), [&] { return GetTickCount64() >= deadline; }) !=
                                   PipeStream::ReadStatus::Ok) {
            clean = false;
            break;
        }
        proto::DoneMsg d;
        if (f.type == proto::MsgType::Done && proto::decode_done(f.payload, d)) forget_request(d.request_id);
    }
    if (!clean) drop_connection();
    in_flight_.clear();
    cancelled_.clear();
}

SpeakSession::Outcome SpeakSession::execute() {
    top_up();   // the first pieces synthesize during any silence before them; a failed send shows up again below
    size_t next_piece = 0;   // the first piece not reached yet
    for (const SpeakStep& step : steps_) {
        if (aborted()) return Outcome::Aborted;
        if (step.kind == SpeakStep::Kind::Silence) {
            if (skipped_to_end_) {
                add_bookmarks_here(step);
                continue;
            }
            const Flow flow = speak_silence(step);
            if (flow == Flow::Abort) return Outcome::Aborted;
            if (flow == Flow::Fail) return Outcome::Failed;
            // Once a piece has been reached, a silence after it counts with it, as its pause does: one sentence
            // skipped there goes on with the next piece.
            if (flow == Flow::Skip) complete_skip(next_piece, next_piece > 0 ? 1 : 0);
            continue;
        }
        const size_t k = next_piece++;
        if (pieces_[k].skipped || pieces_[k].silent) {   // nothing to say: its bookmarks fire here
            add_bookmarks_here(step);
            if (step.sentence_end) in_sentence_ = false;
            continue;
        }
        const Outcome o = speak_piece(k);
        if (o != Outcome::Done) return o;
    }
    return Outcome::Done;
}

// Piece k: on its way (with the next one), its audio collected, then its events, its audio and the pause after it.
SpeakSession::Outcome SpeakSession::speak_piece(size_t k) {
    Piece& piece = pieces_[k];
    const SpeakStep& p = steps_[piece.step];
    std::vector<int16_t> pcm;
    PieceResult r = PieceResult::Lost;
    bool left_out = false;   // no host got through it (recover)
    while (r == PieceResult::Lost && !left_out) {
        pcm.clear();
        r = top_up() ? collect(piece, pcm) : PieceResult::Lost;
        if (r == PieceResult::Lost) {
            const Outcome o = recover(k, left_out);
            if (o != Outcome::Done) return o;
        }
    }
    if (r == PieceResult::Aborted || aborted()) return Outcome::Aborted;
    if (r != PieceResult::Lost) {
        losses_ = 0;
        progress_ = true;
    }
    // Keeps the window full. A send that fails here (the host left after this DONE) waits: this piece is in hand and
    // is written first; the next piece's top_up fails again and reconnects from there.
    top_up();
    if (r != PieceResult::Ok) {   // cancelled, a host error (logged) or left out: nothing to say, but its bookmarks fire
        if (r == PieceResult::Error) ++pieces_failed_;
        add_bookmarks_here(p);
        if (p.sentence_end) in_sentence_ = false;
        return Outcome::Done;
    }
    std::vector<SPEVENT> events = piece_events(piece.step, pcm.size() * sizeof(int16_t));
    in_sentence_ = !p.sentence_end;
    Flow flow = write_samples(pcm.data(), pcm.size(), p.volume, &events);
    // The pause after a sentence that more speech follows, unless a silence comes next (it is the pause then).
    const bool silence_next = piece.step + 1 < steps_.size() && steps_[piece.step + 1].kind == SpeakStep::Kind::Silence;
    if (flow == Flow::Go && p.sentence_end && !p.last_in_plan && !silence_next && settings_.sentence_pause_ms > 0)
        flow = write_silence_ms(static_cast<ULONG>(settings_.sentence_pause_ms));
    ++pieces_written_;
    switch (flow) {
    case Flow::Abort: return Outcome::Aborted;
    case Flow::Fail: return Outcome::Failed;
    case Flow::Skip: complete_skip(k + 1, 1); return Outcome::Done;
    default: return Outcome::Done;
    }
}

HRESULT SpeakSession::run(const SPVTEXTFRAG* frags) {
    const ULONGLONG t0 = GetTickCount64();
    const std::vector<PlanItem> plan = plan_fragments(frags);
    if (FAILED(site_->GetEventInterest(&interest_))) interest_ = 0;
    site_->GetRate(&rate_);
    site_->GetVolume(&volume_);
    bytes_ = 0;   // offsets restart in every engine Speak
    settings_ = load_user_settings();   // registry reads only: a plan without speech still never touches the host
    if (!plan_has_speech(plan)) {   // NVDA's cancel (one empty fragment), bookmark-only requests: no host, no wait
        std::vector<SPEVENT> marks;
        for (const PlanItem& item : plan)
            if (item.kind == PlanItem::Kind::Bookmark && wants(SPEI_TTS_BOOKMARK)) marks.push_back(bookmark_event(item.text, 0));
        if (!marks.empty()) site_->AddEvents(marks.data(), static_cast<ULONG>(marks.size()));
        if (settings_.debug)
            engine_log().log("speak: no speech, %zu fragments, %zu bookmarks queued, %llu ms", plan.size(), marks.size(), GetTickCount64() - t0);
        return S_OK;
    }
    const bool has_text = std::any_of(plan.begin(), plan.end(), [](const PlanItem& item) { return item.kind == PlanItem::Kind::Text; });
    const bool voice_found = has_text && choose_voice();
    steps_ = build_steps(plan, kMaxPieceWeight, quick_start_cut(settings_.quick_start, voice_.language));
    for (size_t s = 0; s < steps_.size(); ++s)
        if (steps_[s].kind == SpeakStep::Kind::Piece) pieces_.push_back({s});
    Outcome outcome = pieces_.empty() ? Outcome::Done : voice_found ? prepare() : fail(E_FAIL);   // silences alone need no host
    if (outcome == Outcome::Done) outcome = execute();
    if (outcome == Outcome::Done && (site_->GetActions() & SPVES_SKIP) && take_skip()) complete_skip(pieces_.size(), 0);
    if (!in_flight_.empty() || !cancelled_.empty() || stream_suspect_) cancel_outstanding();
    // Nothing was heard, and not because the listener or the text wanted it so: the host reported an error for what it was
    // asked (one spoken piece is enough for a success). The program is told, as when the host cannot be reached.
    if (outcome == Outcome::Done && pieces_failed_ > 0 && pieces_written_ == 0 &&
        std::none_of(pieces_.begin(), pieces_.end(), [](const Piece& p) { return p.skipped; }))
        outcome = fail(E_FAIL);
    if (settings_.debug)
        engine_log().log("speak: %zu pieces (%zu written), %llu bytes, %s, %llu ms", pieces_.size(), pieces_written_, bytes_,
                         outcome == Outcome::Done ? "done" : outcome == Outcome::Aborted ? "aborted" : "failed", GetTickCount64() - t0);
    return outcome == Outcome::Failed ? hr_ : S_OK;
}

} // namespace

STDMETHODIMP CKokoroEngine::Speak(DWORD, REFGUID, const WAVEFORMATEX*, const SPVTEXTFRAG* frags, ISpTTSEngineSite* site) {
    // An exception leaves the connection in an unknown state (a frame header read without its payload, requests still
    // in flight): it is closed, so the next Speak connects afresh instead of reading the rest as frames.
    const auto drop = [this] {
        try {
            client_.close();
        } catch (...) {
        }
    };
    try {
        if (!site) return E_INVALIDARG;
        SpeakSession session(*this, site);
        return session.run(frags);
    } catch (const std::bad_alloc&) {
        drop();
        log_quietly("speak: out of memory");
        return E_OUTOFMEMORY;
    } catch (...) {
        drop();
        log_quietly("speak: unexpected exception");
        return E_FAIL;
    }
}

} // namespace kokoro_sapi::engine
