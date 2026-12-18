#include "protocol.h"
#include <cstring>
#include <utility>

namespace kokoro_sapi::proto {

namespace {
struct Writer {
    std::vector<uint8_t> out;
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
    void f32(float v) { uint32_t bits; std::memcpy(&bits, &v, 4); u32(bits); }
    void str(const std::string& s) { u32(static_cast<uint32_t>(s.size())); out.insert(out.end(), s.begin(), s.end()); }
    void i16s(const std::vector<int16_t>& v) { u32(static_cast<uint32_t>(v.size())); for (int16_t x : v) { out.push_back(static_cast<uint8_t>(x & 0xFF)); out.push_back(static_cast<uint8_t>((x >> 8) & 0xFF)); } }
};
struct Reader {
    const std::vector<uint8_t>& in; size_t pos = 0; bool ok = true;
    explicit Reader(const std::vector<uint8_t>& v) : in(v) {}
    // Compared against what is left rather than as pos + n > size: that sum can wrap where size_t is 32 bits (x86).
    bool need(size_t n) { if (!ok || n > in.size() - pos) ok = false; return ok; }
    uint32_t u32() { if (!need(4)) return 0; uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(in[pos + i]) << (8 * i); pos += 4; return v; }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    float f32() { uint32_t b = u32(); float f = 0; std::memcpy(&f, &b, 4); return f; }
    std::string str() { uint32_t n = u32(); if (!need(n)) return {}; std::string s(reinterpret_cast<const char*>(in.data() + pos), n); pos += n; return s; }
    std::vector<int16_t> i16s() { uint32_t n = u32(); if (!ok || n > (in.size() - pos) / 2) { ok = false; return {}; } std::vector<int16_t> v(n); for (uint32_t i = 0; i < n; ++i) { v[i] = static_cast<int16_t>(in[pos] | (in[pos + 1] << 8)); pos += 2; } return v; }
    bool done() const { return ok && pos == in.size(); }
};
} // namespace

void put_header(uint8_t out[kHeaderSize], MsgType type, uint32_t payload_length) {
    const uint32_t t = static_cast<uint32_t>(type);
    for (int i = 0; i < 4; ++i) {
        out[i] = static_cast<uint8_t>(payload_length >> (8 * i));
        out[4 + i] = static_cast<uint8_t>(t >> (8 * i));
    }
}

bool parse_header(const uint8_t in[kHeaderSize], MsgType& type, uint32_t& payload_length) {
    uint32_t length = 0, t = 0;
    for (int i = 0; i < 4; ++i) {
        length |= static_cast<uint32_t>(in[i]) << (8 * i);
        t |= static_cast<uint32_t>(in[4 + i]) << (8 * i);
    }
    if (t < static_cast<uint32_t>(MsgType::Hello) || t > static_cast<uint32_t>(MsgType::Shutdown)) return false;
    if (length > kMaxPayload) return false;
    type = static_cast<MsgType>(t);
    payload_length = length;
    return true;
}

std::vector<uint8_t> encode_hello() {
    Writer w;
    w.u32(kProtocolVersion);
    return std::move(w.out);
}

std::vector<uint8_t> encode_hello_ok(const HelloOk& m) {
    Writer w;
    w.u32(m.protocol_version); w.u32(m.sample_rate); w.str(m.backend);
    return std::move(w.out);
}

std::vector<uint8_t> encode_error(const ErrorMsg& m) {
    Writer w;
    w.u32(m.request_id); w.i32(m.code); w.str(m.message);
    return std::move(w.out);
}

std::vector<uint8_t> encode_synth(const SynthRequest& m) {
    Writer w;
    w.u32(m.request_id); w.f32(m.speed); w.u32(m.flags);
    w.str(m.voice_id); w.str(m.text);
    return std::move(w.out);
}

std::vector<uint8_t> encode_audio(const AudioFrame& m) {
    Writer w;
    w.out.reserve(16 + 2 * m.pcm.size());
    w.u32(m.request_id); w.u32(m.chunk_index); w.u32(m.sample_rate); w.i16s(m.pcm);
    return std::move(w.out);
}

std::vector<uint8_t> encode_done(const DoneMsg& m) {
    Writer w;
    w.u32(m.request_id); w.u32(m.status);
    return std::move(w.out);
}

std::vector<uint8_t> encode_cancel(uint32_t request_id) {
    Writer w;
    w.u32(request_id);
    return std::move(w.out);
}

// Each decoder reads into a local and copies it out only when the payload was exactly that message.

bool decode_hello(const std::vector<uint8_t>& p, uint32_t& protocol_version) {
    Reader r(p);
    const uint32_t v = r.u32();
    if (!r.done()) return false;
    protocol_version = v;
    return true;
}

bool decode_hello_ok(const std::vector<uint8_t>& p, HelloOk& out) {
    Reader r(p);
    HelloOk m;
    m.protocol_version = r.u32(); m.sample_rate = r.u32(); m.backend = r.str();
    if (!r.done()) return false;
    out = std::move(m);
    return true;
}

bool decode_error(const std::vector<uint8_t>& p, ErrorMsg& out) {
    Reader r(p);
    ErrorMsg m;
    m.request_id = r.u32(); m.code = r.i32(); m.message = r.str();
    if (!r.done()) return false;
    out = std::move(m);
    return true;
}

bool decode_synth(const std::vector<uint8_t>& p, SynthRequest& out) {
    Reader r(p);
    SynthRequest m;
    m.request_id = r.u32(); m.speed = r.f32(); m.flags = r.u32();
    m.voice_id = r.str(); m.text = r.str();
    if (!r.done()) return false;
    out = std::move(m);
    return true;
}

bool decode_audio(const std::vector<uint8_t>& p, AudioFrame& out) {
    Reader r(p);
    AudioFrame m;
    m.request_id = r.u32(); m.chunk_index = r.u32(); m.sample_rate = r.u32(); m.pcm = r.i16s();
    if (!r.done()) return false;
    out = std::move(m);
    return true;
}

bool decode_done(const std::vector<uint8_t>& p, DoneMsg& out) {
    Reader r(p);
    DoneMsg m;
    m.request_id = r.u32(); m.status = r.u32();
    if (!r.done()) return false;
    out = m;
    return true;
}

bool decode_cancel(const std::vector<uint8_t>& p, uint32_t& request_id) {
    Reader r(p);
    const uint32_t id = r.u32();
    if (!r.done()) return false;
    request_id = id;
    return true;
}

} // namespace kokoro_sapi::proto
