#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace kokoro_sapi::proto {

// 2: one host serves every voice. HELLO_OK names no voice; each SYNTH names its own and carries Kokoro's speed.
constexpr uint32_t kProtocolVersion = 2;
constexpr uint32_t kOutputSampleRate = 24000;   // Kokoro's own rate, and what the engine gives SAPI
constexpr uint32_t kMaxPayload = 64u * 1024u * 1024u;
// SynthRequest flags. A piece cut from a sentence away from a clause mark, by QuickStart or because the sentence is too
// long for one (speak_plan.h): its audio goes on into the next piece's (JoinNext) or on from the one before (JoinPrev),
// so the host keeps only a short stretch of silence at that end, as within a phrase.
constexpr uint32_t kSynthJoinNext = 1;
constexpr uint32_t kSynthJoinPrev = 2;
constexpr size_t kHeaderSize = 8;   // u32 payload_length, u32 type, little-endian

enum class MsgType : uint32_t { Hello = 1, HelloOk = 2, Error = 3, Synth = 4, Audio = 5, Done = 6,
                                Cancel = 7, Ping = 8, Pong = 9, Shutdown = 10 };
enum DoneStatus : uint32_t { kDoneOk = 0, kDoneCancelled = 1, kDoneError = 2 };
// kErrVoiceLoad: the model (or the voice catalogue) did not load, a connection-level error. kErrUnknownVoice: a SYNTH
// named a voice the host does not have; that request ends with DONE 2, the connection stays.
enum ErrorCode : int32_t { kErrVoiceLoad = 1, kErrBadRequest = 2, kErrSynthesis = 3, kErrShuttingDown = 4, kErrUnknownVoice = 5 };

struct Frame { MsgType type{}; std::vector<uint8_t> payload; };

struct HelloOk {
    uint32_t protocol_version = kProtocolVersion;
    uint32_t sample_rate = kOutputSampleRate;   // of every AUDIO frame
    std::string backend;                        // what synthesizes: "stub", later the model and runtime
};
struct ErrorMsg { uint32_t request_id = 0; int32_t code = 0; std::string message; };
struct SynthRequest {
    uint32_t request_id = 0;
    float speed = 1.0f;     // Kokoro's speed: 2.0 twice as fast (rate_map.h kokoro_speed), clamped by the host
    uint32_t flags = 0;
    std::string voice_id;   // UTF-8, a catalogue id ("af_heart")
    std::string text;       // UTF-8, one piece (normally one sentence)
};
struct AudioFrame { uint32_t request_id = 0; uint32_t chunk_index = 0; uint32_t sample_rate = kOutputSampleRate; std::vector<int16_t> pcm; };
struct DoneMsg { uint32_t request_id = 0; uint32_t status = kDoneOk; };

void put_header(uint8_t out[kHeaderSize], MsgType type, uint32_t payload_length);
bool parse_header(const uint8_t in[kHeaderSize], MsgType& type, uint32_t& payload_length);   // false: unknown type or length > kMaxPayload

std::vector<uint8_t> encode_hello();                        // u32 protocol_version
std::vector<uint8_t> encode_hello_ok(const HelloOk&);       // u32 ver, u32 sample_rate, str backend
std::vector<uint8_t> encode_error(const ErrorMsg&);         // u32 request_id, i32 code, str message
std::vector<uint8_t> encode_synth(const SynthRequest&);     // u32 id, f32 speed, u32 flags, str voice_id, str text
std::vector<uint8_t> encode_audio(const AudioFrame&);       // u32 id, u32 chunk, u32 rate, u32 count, i16[count]
std::vector<uint8_t> encode_done(const DoneMsg&);           // u32 id, u32 status
std::vector<uint8_t> encode_cancel(uint32_t request_id);    // u32 id
// Ping, Pong and Shutdown carry an empty payload. A str is u32 byte count + UTF-8 bytes.

bool decode_hello(const std::vector<uint8_t>&, uint32_t& protocol_version);
bool decode_hello_ok(const std::vector<uint8_t>&, HelloOk&);
bool decode_error(const std::vector<uint8_t>&, ErrorMsg&);
bool decode_synth(const std::vector<uint8_t>&, SynthRequest&);
bool decode_audio(const std::vector<uint8_t>&, AudioFrame&);
bool decode_done(const std::vector<uint8_t>&, DoneMsg&);
bool decode_cancel(const std::vector<uint8_t>&, uint32_t& request_id);

} // namespace kokoro_sapi::proto
