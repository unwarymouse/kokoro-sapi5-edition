#pragma once
#include <string>
#include <utility>
#include <vector>

namespace kokoro_sapi {

// How the host sets up ONNX Runtime (spec 3.4b A): the thread count and the session options the benchmark of
// 2026-11-08 led to (docs/research/latency). One place, so the next benchmark changes one file.
constexpr int kAutoThreadCap = 4;       // automatic: the performance cores, at most this many
constexpr int kMaxSynthThreads = 64;    // the most --threads and the Threads setting may ask for
constexpr bool kHostAboveNormalPriority = true;   // 38.5 % less time when the machine is busy, nothing lost when idle

struct SynthThreads {
    int count = 1;
    const char* source = "automatic";   // "automatic", "Threads setting" or "--threads"
};

// The first that applies: command_line (--threads N; 0 = not given), setting (HKCU Threads; 0 = automatic), then
// automatic. A value outside 1..kMaxSynthThreads counts as not given; an explicit count is taken as given. Automatic is
// performance_cores, at most kAutoThreadCap and at most one less than logical_processors, at least 1: the host never
// takes every logical processor on its own, since the screen reader and the speaking program need one while it
// synthesizes (on 4 cores without two threads each, 4 threads would leave them none). A logical_processors below 1
// (unknown) counts as performance_cores.
SynthThreads choose_synth_threads(int command_line, int setting, int performance_cores, int logical_processors);

// The system's logical processors, counted over every processor group (GetActiveProcessorCount with
// ALL_PROCESSOR_GROUPS), not only those this process may run on. At least 1.
int logical_processor_count();

// Whether the host raises its priority to above normal: kHostAboveNormalPriority, and only when `threads` leave at
// least one of the logical processors free. Threads that fill every logical processor at a priority above the screen
// reader's would let nothing else run for the length of an inference, the thread that polls for an abort included.
bool host_runs_above_normal(int threads, int logical_processors);

// What became of the host's priority, for its log line.
enum class HostPriority {
    above_normal,             // raised
    normal_every_processor,   // left normal: the synthesis threads use every logical processor
    normal_not_raised,        // left normal: SetPriorityClass failed
    normal_by_choice,         // left normal: kHostAboveNormalPriority is false, so no reason beyond the build applies
};

// How many of the cores (one efficiency class per core) belong to the highest class: all of them on a CPU whose
// cores are alike, the performance cores on a hybrid one. At least 1.
int count_performance_cores(const std::vector<int>& efficiency_classes);
// The same for this machine (GetLogicalProcessorInformationEx, RelationProcessorCore); 1 when Windows will not say.
int performance_core_count();

// What the host's backend (synth_backend.h ISynthBackend::load) sets up ONNX Runtime with, besides the paths. These
// values were measured with Piper's VITS models; Kokoro's are to be measured again in phase 2.
struct SynthTuning {
    int threads = 1;
    int graph_optimization_level = 0;                               // 0 = the backend's own choice (basic)
    bool cpu_mem_arena = false;
    std::vector<std::pair<std::string, std::string>> session_config;   // ONNX Runtime session configuration entries
    std::vector<std::pair<std::string, std::string>> run_config;       // run configuration entries, for every inference
};
// The adopted options with `threads` threads: the CPU memory arena on (about 1.8 times faster: ONNX Runtime keeps
// and reuses the memory of an inference's intermediate tensors), its shrinkage after each run (the host rests at
// about 175 MB instead of the arena's peak) and thread spinning off (the same speed for less CPU time).
SynthTuning synth_tuning(int threads);

// The host's log line on what it set up, read from `tuning` and the priority it got, never fixed text:
// "session: memory arena on|off, shrinks after each run|keeps its memory, thread spinning off|on; priority " then
// "above normal", "normal (the synthesis threads use every logical processor)", "normal (it could not be raised:
// error <raise_error>)" or, when this build never raises it, "normal". The host test reads it: the working set
// alone cannot tell an arena that is off.
std::string describe_session(const SynthTuning& tuning, HostPriority priority, unsigned long raise_error = 0);

} // namespace kokoro_sapi
