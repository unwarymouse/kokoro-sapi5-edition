#include "synth_tuning.h"
#include <windows.h>
#include <algorithm>

namespace kokoro_sapi {

SynthThreads choose_synth_threads(int command_line, int setting, int performance_cores, int logical_processors) {
    const auto given = [](int n) { return n >= 1 && n <= kMaxSynthThreads; };
    if (given(command_line)) return {command_line, "--threads"};
    if (given(setting)) return {setting, "Threads setting"};
    const int logical = logical_processors >= 1 ? logical_processors : performance_cores;
    return {std::max(1, std::min({performance_cores, kAutoThreadCap, logical - 1})), "automatic"};
}

int logical_processor_count() {
    return std::max(1, static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
}

bool host_runs_above_normal(int threads, int logical_processors) {
    return kHostAboveNormalPriority && threads < logical_processors;
}

int count_performance_cores(const std::vector<int>& efficiency_classes) {
    if (efficiency_classes.empty()) return 1;
    const int best = *std::max_element(efficiency_classes.begin(), efficiency_classes.end());
    return static_cast<int>(std::count(efficiency_classes.begin(), efficiency_classes.end(), best));
}

int performance_core_count() {
    DWORD bytes = 0;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes) || GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return 1;
    std::vector<BYTE> buffer(bytes);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
                                          reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()), &bytes))
        return 1;
    std::vector<int> classes;
    for (DWORD offset = 0; offset < bytes;) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        if (info->Relationship == RelationProcessorCore) classes.push_back(info->Processor.EfficiencyClass);
        if (info->Size == 0) break;
        offset += info->Size;
    }
    return count_performance_cores(classes);
}

SynthTuning synth_tuning(int threads) {
    SynthTuning t;
    t.threads = std::max(threads, 1);
    t.cpu_mem_arena = true;
    t.session_config = {{"session.intra_op.allow_spinning", "0"}};
    t.run_config = {{"memory.enable_memory_arena_shrinkage", "cpu:0"}};   // needs the arena on
    return t;
}

std::string describe_session(const SynthTuning& tuning, HostPriority priority, unsigned long raise_error) {
    const auto holds = [](const std::vector<std::pair<std::string, std::string>>& entries, const char* key, const char* value) {
        return std::find(entries.begin(), entries.end(), std::pair<std::string, std::string>(key, value)) != entries.end();
    };
    const bool shrinks = holds(tuning.run_config, "memory.enable_memory_arena_shrinkage", "cpu:0");
    const bool spinning_off = holds(tuning.session_config, "session.intra_op.allow_spinning", "0");
    return std::string("session: memory arena ") + (tuning.cpu_mem_arena ? "on" : "off") + ", " +
           (shrinks ? "shrinks after each run" : "keeps its memory") + ", thread spinning " + (spinning_off ? "off" : "on") +
           "; priority " +
           (priority == HostPriority::above_normal              ? std::string("above normal")
            : priority == HostPriority::normal_every_processor ? std::string("normal (the synthesis threads use every logical processor)")
            : priority == HostPriority::normal_by_choice       ? std::string("normal")
                                                                : "normal (it could not be raised: error " + std::to_string(raise_error) + ")");
}

} // namespace kokoro_sapi
