#include <doctest.h>
#include <string>
#include "synth_tuning.h"

using namespace kokoro_sapi;

TEST_CASE("choose_synth_threads: automatic is the performance cores, at most the cap and one less than the logical processors") {
    // (performance cores, logical processors) -> threads
    CHECK(choose_synth_threads(0, 0, 16, 32).count == 4);
    CHECK(choose_synth_threads(0, 0, 4, 8).count == 4);
    CHECK(choose_synth_threads(0, 0, 4, 4).count == 3);   // no two threads per core: one is left for everything else
    CHECK(choose_synth_threads(0, 0, 2, 4).count == 2);
    CHECK(choose_synth_threads(0, 0, 2, 2).count == 1);
    CHECK(choose_synth_threads(0, 0, 1, 2).count == 1);
    CHECK(choose_synth_threads(0, 0, 1, 1).count == 1);   // never below 1
    CHECK(choose_synth_threads(0, 0, 6, 20).count == 4);
    CHECK(choose_synth_threads(0, 0, 8, 0).count == 4);   // logical processors unknown: they count as the cores
    CHECK(choose_synth_threads(0, 0, 2, 0).count == 1);
    CHECK(choose_synth_threads(0, 0, 0, 8).count == 1);   // Windows would not say
    CHECK(choose_synth_threads(0, 0, -3, 8).count == 1);
    CHECK(choose_synth_threads(0, 0, kAutoThreadCap, 2 * kAutoThreadCap).count == kAutoThreadCap);
    CHECK(std::string(choose_synth_threads(0, 0, 16, 32).source) == "automatic");
    CHECK(logical_processor_count() >= 1);
}

TEST_CASE("choose_synth_threads: the command line, then the setting, then automatic") {
    const SynthThreads cl = choose_synth_threads(8, 2, 16, 32);
    CHECK(cl.count == 8); CHECK(std::string(cl.source) == "--threads");
    const SynthThreads st = choose_synth_threads(0, 2, 16, 32);
    CHECK(st.count == 2); CHECK(std::string(st.source) == "Threads setting");
    CHECK(choose_synth_threads(0, 1, 16, 32).count == 1);                      // 1 is a choice, not "not given"
    CHECK(choose_synth_threads(8, 0, 4, 4).count == 8);                        // an explicit count is taken as given
    CHECK(choose_synth_threads(0, 8, 4, 4).count == 8);
    CHECK(choose_synth_threads(kMaxSynthThreads, 0, 4, 8).count == kMaxSynthThreads);
    CHECK(choose_synth_threads(kMaxSynthThreads + 1, 3, 16, 32).count == 3);   // out of range: the next source
    CHECK(choose_synth_threads(-1, kMaxSynthThreads + 1, 16, 32).count == kAutoThreadCap);
}

TEST_CASE("host_runs_above_normal: only when the synthesis threads leave a logical processor free") {
    CHECK(host_runs_above_normal(4, 8) == kHostAboveNormalPriority);
    CHECK(host_runs_above_normal(3, 4) == kHostAboveNormalPriority);
    CHECK_FALSE(host_runs_above_normal(4, 4));
    CHECK_FALSE(host_runs_above_normal(1, 1));
    CHECK(host_runs_above_normal(1, 2) == kHostAboveNormalPriority);
    CHECK_FALSE(host_runs_above_normal(8, 4));
}

TEST_CASE("count_performance_cores: the cores of the highest efficiency class") {
    CHECK(count_performance_cores({}) == 1);
    CHECK(count_performance_cores({0}) == 1);
    CHECK(count_performance_cores({0, 0, 0, 0}) == 4);                     // cores that are alike
    CHECK(count_performance_cores({1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0}) == 6);   // 6 P cores, 8 E cores
    CHECK(count_performance_cores({0, 0, 1, 1}) == 2);
    CHECK(performance_core_count() >= 1);
}

TEST_CASE("synth_tuning carries the thread count and the adopted options") {
    const SynthTuning t = synth_tuning(3);
    CHECK(t.threads == 3);
    CHECK(synth_tuning(0).threads == 1);
    CHECK(t.cpu_mem_arena);
    CHECK(t.graph_optimization_level == 0);
    REQUIRE(t.session_config.size() == 1);
    CHECK(t.session_config[0].first == "session.intra_op.allow_spinning"); CHECK(t.session_config[0].second == "0");
    REQUIRE(t.run_config.size() == 1);   // shrinkage only works with the arena on
    CHECK(t.run_config[0].first == "memory.enable_memory_arena_shrinkage"); CHECK(t.run_config[0].second == "cpu:0");
}

TEST_CASE("describe_session reads the tuning and the priority") {
    CHECK(describe_session(synth_tuning(4), HostPriority::above_normal) ==
          "session: memory arena on, shrinks after each run, thread spinning off; priority above normal");
    CHECK(describe_session(synth_tuning(4), HostPriority::normal_every_processor) ==
          "session: memory arena on, shrinks after each run, thread spinning off; priority normal (the synthesis threads "
          "use every logical processor)");
    CHECK(describe_session(synth_tuning(4), HostPriority::normal_not_raised, 5) ==
          "session: memory arena on, shrinks after each run, thread spinning off; priority normal (it could not be "
          "raised: error 5)");
    CHECK(describe_session(synth_tuning(4), HostPriority::normal_by_choice) ==   // kHostAboveNormalPriority false
          "session: memory arena on, shrinks after each run, thread spinning off; priority normal");
    CHECK(describe_session(SynthTuning{}, HostPriority::normal_every_processor) ==
          "session: memory arena off, keeps its memory, thread spinning on; priority normal (the synthesis threads use "
          "every logical processor)");
    SynthTuning t = synth_tuning(4);
    t.run_config[0].second = "gpu:0";             // shrinks another device's arena, not the CPU's
    t.session_config[0].second = "1";
    CHECK(describe_session(t, HostPriority::above_normal) ==
          "session: memory arena on, keeps its memory, thread spinning on; priority above normal");
}
