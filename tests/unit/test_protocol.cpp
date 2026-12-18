#include <doctest.h>
#include "protocol.h"

using namespace kokoro_sapi::proto;

TEST_CASE("header round trip") {
    uint8_t h[kHeaderSize];
    put_header(h, MsgType::Audio, 1234);
    CHECK(h[0] == 0xD2); CHECK(h[1] == 0x04); CHECK(h[2] == 0); CHECK(h[3] == 0);   // 1234 little-endian
    CHECK(h[4] == 5);
    MsgType t; uint32_t n;
    REQUIRE(parse_header(h, t, n));
    CHECK(t == MsgType::Audio); CHECK(n == 1234);
    put_header(h, static_cast<MsgType>(99), 1);
    CHECK_FALSE(parse_header(h, t, n));
    put_header(h, MsgType::Ping, kMaxPayload + 1);
    CHECK_FALSE(parse_header(h, t, n));
}

TEST_CASE("version 2 at 24 kHz") {
    CHECK(kProtocolVersion == 2);
    CHECK(kOutputSampleRate == 24000);
}

TEST_CASE("synth request round trip: speed, flags, the voice and the text") {
    SynthRequest in; in.request_id = 7; in.speed = 1.25f; in.flags = 1; in.voice_id = "bf_emma"; in.text = "Hello, w\xC3\xB6rld.";
    SynthRequest out;
    REQUIRE(decode_synth(encode_synth(in), out));
    CHECK(out.request_id == 7); CHECK(out.speed == doctest::Approx(1.25f)); CHECK(out.flags == 1);
    CHECK(out.voice_id == "bf_emma"); CHECK(out.text == in.text);
    // u32 id, f32 speed, u32 flags, then the two strings
    const std::vector<uint8_t> bytes = encode_synth(in);
    CHECK(bytes.size() == 12 + 4 + in.voice_id.size() + 4 + in.text.size());
    CHECK(bytes[12] == 7); CHECK(bytes[16] == 'b');
}

TEST_CASE("audio frame round trip") {
    AudioFrame in; in.request_id = 1; in.chunk_index = 2; in.pcm = {0, 1, -1, 32767, -32768};
    AudioFrame out;
    REQUIRE(decode_audio(encode_audio(in), out));
    CHECK(out.request_id == 1); CHECK(out.chunk_index == 2); CHECK(out.sample_rate == kOutputSampleRate);
    CHECK(out.pcm == in.pcm);
}

TEST_CASE("hello, hello_ok, error, done, cancel round trips") {
    uint32_t v = 0;
    REQUIRE(decode_hello(encode_hello(), v)); CHECK(v == kProtocolVersion);
    HelloOk hi; hi.backend = "stub";
    HelloOk ho; REQUIRE(decode_hello_ok(encode_hello_ok(hi), ho));
    CHECK(ho.protocol_version == kProtocolVersion); CHECK(ho.sample_rate == 24000); CHECK(ho.backend == "stub");
    ErrorMsg ei; ei.request_id = 5; ei.code = kErrUnknownVoice; ei.message = "no such voice";
    ErrorMsg eo; REQUIRE(decode_error(encode_error(ei), eo)); CHECK(eo.request_id == 5); CHECK(eo.code == kErrUnknownVoice); CHECK(eo.message == ei.message);
    DoneMsg di; di.request_id = 9; di.status = kDoneCancelled;
    DoneMsg dout; REQUIRE(decode_done(encode_done(di), dout)); CHECK(dout.request_id == 9); CHECK(dout.status == kDoneCancelled);
    uint32_t id = 0; REQUIRE(decode_cancel(encode_cancel(42), id)); CHECK(id == 42);
}

TEST_CASE("malformed payloads are rejected") {
    SynthRequest r;
    CHECK_FALSE(decode_synth({}, r));
    std::vector<uint8_t> truncated = encode_synth(SynthRequest{}); truncated.pop_back();
    CHECK_FALSE(decode_synth(truncated, r));
    std::vector<uint8_t> trailing = encode_cancel(1); trailing.push_back(0);
    uint32_t id; CHECK_FALSE(decode_cancel(trailing, id));
    HelloOk h; std::vector<uint8_t> short_hello = encode_hello_ok(HelloOk{}); short_hello.resize(6);
    CHECK_FALSE(decode_hello_ok(short_hello, h));
}
