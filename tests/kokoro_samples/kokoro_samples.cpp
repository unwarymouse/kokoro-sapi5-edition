// Renders one WAV per language (and three English voices) through a real KokoroSapiHost.exe and its pipe, the way
// the engine asks for speech: the text cut into sentences (text_split.h), every sentence a SYNTH, 200 ms of silence
// between them (the Sentence pause setting's default). Prints, per file: the seconds of audio, the seconds from the
// first SYNTH to the last DONE, their ratio (the real-time factor) and the time to the first AUDIO frame. Usage:
//   kokoro_samples --host <KokoroSapiHost.exe> --model-dir <dir> --espeak-data <dir> --out <dir> [--voice <id>]
// --voice: the first text alone, with that voice (one added to the voices folder beside --model-dir, say).
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "host_client.h"
#include "paths.h"
#include "text_split.h"
#include "utf.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::proto;

namespace {
struct Sample { const char* file; const char* voice; const char* text; };
const Sample kSamples[] = {
    {"en-us_af_heart", "af_heart",
     "The old lighthouse keeper climbed the stairs every evening at dusk. From the top, he could watch the fishing boats "
     "coming home to the harbor. It was, he often said, the finest view in the whole world."},
    {"en-us_am_michael", "am_michael",
     "The old lighthouse keeper climbed the stairs every evening at dusk. From the top, he could watch the fishing boats "
     "coming home to the harbor. It was, he often said, the finest view in the whole world."},
    {"en-gb_bf_emma", "bf_emma",
     "The old lighthouse keeper climbed the stairs every evening at dusk. From the top, he could watch the fishing boats "
     "coming home to the harbour. It was, he often said, the finest view in the whole world."},
    {"es_ef_dora", "ef_dora",
     "El viejo farero subía las escaleras cada tarde al anochecer. Desde lo alto podía ver los barcos de pesca volviendo "
     "al puerto. Decía a menudo que era la mejor vista del mundo."},
    {"fr-fr_ff_siwis", "ff_siwis",
     "Le vieux gardien du phare montait l'escalier chaque soir au crépuscule. Du sommet, il voyait les bateaux de pêche "
     "rentrer au port. C'était, disait-il souvent, la plus belle vue du monde."},
    {"it_if_sara", "if_sara",
     "Il vecchio guardiano del faro saliva le scale ogni sera al tramonto. Dalla cima poteva vedere le barche dei "
     "pescatori tornare in porto. Diceva spesso che era la vista più bella del mondo."},
    {"pt-br_pf_dora", "pf_dora",
     "O velho faroleiro subia as escadas todas as tardes ao anoitecer. Lá de cima, ele via os barcos de pesca voltando "
     "para o porto. Dizia sempre que era a vista mais bonita do mundo."},
    {"hi_hf_alpha", "hf_alpha",
     "बूढ़ा प्रकाशस्तंभ रक्षक हर शाम सीढ़ियाँ चढ़ता था। ऊपर से वह मछुआरों की नावों को बंदरगाह लौटते देख सकता था। "
     "वह अक्सर कहता था कि यह दुनिया का सबसे सुंदर दृश्य है।"},
};
constexpr size_t kPauseSamples = kOutputSampleRate / 5;   // 200 ms

std::wstring arg(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i + 1 < argc; ++i) if (!wcscmp(argv[i], name)) return argv[i + 1];
    return L"";
}

void put32(std::ofstream& f, uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }

bool write_wav(const std::wstring& path, const std::vector<int16_t>& pcm) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const uint32_t data = static_cast<uint32_t>(pcm.size() * 2);
    f.write("RIFF", 4); put32(f, 36 + data); f.write("WAVEfmt ", 8);
    put32(f, 16); put16(f, 1); put16(f, 1); put32(f, kOutputSampleRate); put32(f, kOutputSampleRate * 2); put16(f, 2); put16(f, 16);
    f.write("data", 4); put32(f, data);
    f.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(data));
    return f.good();
}

struct Result { std::vector<int16_t> pcm; double first_ms = -1, total_ms = 0; size_t pieces = 0; bool ok = true; };

// Every sentence of `text` as a SYNTH at once (the host queues them), the audio collected in order.
Result speak(HostClient& c, const char* voice, const std::string& text) {
    Result r;
    const std::wstring wide = to_utf16(text);
    std::vector<uint32_t> ids;
    std::map<uint32_t, std::vector<int16_t>> audio;
    LARGE_INTEGER freq{}, t0{}, t{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    const auto ms = [&] { QueryPerformanceCounter(&t); return (t.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart; };
    for (const TextSpan& s : split_sentences(wide)) {
        SynthRequest req;
        req.request_id = c.next_request_id();
        req.voice_id = voice;
        req.text = to_utf8(wide.substr(s.offset, s.length));
        if (!c.send_synth(req)) { r.ok = false; return r; }
        ids.push_back(req.request_id);
    }
    r.pieces = ids.size();
    size_t done = 0;
    while (done < ids.size()) {
        Frame f;
        const auto st = c.read(f, 60000);
        if (st != PipeStream::ReadStatus::Ok) { r.ok = false; return r; }
        if (f.type == MsgType::Audio) {
            AudioFrame a;
            if (decode_audio(f.payload, a)) {
                if (r.first_ms < 0) r.first_ms = ms();
                auto& v = audio[a.request_id];
                v.insert(v.end(), a.pcm.begin(), a.pcm.end());
            }
        } else if (f.type == MsgType::Done) {
            DoneMsg d;
            if (decode_done(f.payload, d)) { ++done; r.ok = r.ok && d.status == kDoneOk; }
        } else if (f.type == MsgType::Error) {
            ErrorMsg e;
            decode_error(f.payload, e);
            std::printf("  host error %d: %s\n", e.code, e.message.c_str());
        }
    }
    r.total_ms = ms();
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i) r.pcm.insert(r.pcm.end(), kPauseSamples, 0);
        const auto& v = audio[ids[i]];
        r.pcm.insert(r.pcm.end(), v.begin(), v.end());
    }
    return r;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    HostLocation loc;
    loc.host_exe = arg(argc, argv, L"--host");
    loc.model_dir = arg(argc, argv, L"--model-dir");
    loc.espeak_data = arg(argc, argv, L"--espeak-data");
    const std::wstring out = arg(argc, argv, L"--out");
    if (loc.host_exe.empty() || loc.model_dir.empty() || loc.espeak_data.empty() || out.empty()) {
        std::printf("usage: see the file header\n");
        return 3;
    }
    loc.pipe_override = L"\\\\.\\pipe\\KokoroTTS.samples." + std::to_wstring(GetCurrentProcessId());
    loc.idle_seconds = 30;
    ensure_directory(out);
    HostClient c;
    std::wstring err;
    const ULONGLONG t0 = GetTickCount64();
    if (c.connect(loc, 60000, [] { return false; }, err) != HostClient::ConnectResult::Ok) {
        std::printf("connect failed: %ls\n", err.c_str());
        return 1;
    }
    std::printf("host up in %llu ms (backend %s)\n", GetTickCount64() - t0, c.info().backend.c_str());
    const Result cold = speak(c, "af_heart", "Hello there.");
    std::printf("first request after the load (\"Hello there.\"): first audio %.0f ms, done %.0f ms\n\n", cold.first_ms, cold.total_ms);
    std::printf("%-18s %-11s %6s %9s %9s %6s %11s\n", "file", "voice", "pieces", "audio s", "synth s", "RTF", "1st audio");
    int failures = cold.ok ? 0 : 1;
    const std::string only = to_utf8(arg(argc, argv, L"--voice"));
    const std::vector<Sample> samples = only.empty() ? std::vector<Sample>(std::begin(kSamples), std::end(kSamples))
                                                     : std::vector<Sample>{{only.c_str(), only.c_str(), kSamples[0].text}};
    for (const Sample& s : samples) {
        const Result r = speak(c, s.voice, s.text);
        const double audio_s = static_cast<double>(r.pcm.size()) / kOutputSampleRate;
        const std::wstring path = join_path(out, to_utf16(s.file) + L".wav");
        const bool written = r.ok && write_wav(path, r.pcm);
        std::printf("%-18s %-11s %6zu %9.2f %9.2f %6.3f %8.0f ms%s\n", s.file, s.voice, r.pieces, audio_s, r.total_ms / 1000.0,
                    audio_s > 0 ? r.total_ms / 1000.0 / audio_s : 0.0, r.first_ms, written ? "" : "  FAILED");
        failures += written ? 0 : 1;
    }
    c.send_shutdown();
    c.close();
    std::printf("\nWAV files in %ls (24 kHz, 16-bit mono; the audio s column includes the 200 ms pauses)\n", out.c_str());
    return failures ? 1 : 0;
}
