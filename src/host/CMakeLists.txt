# Phase 1: the stub backend (synth_backend.h) needs no runtime DLL; the ONNX Runtime backend comes in phase 2.
add_executable(KokoroSapiHost main.cpp server.cpp stub_backend.cpp)
target_link_libraries(KokoroSapiHost PRIVATE kokoro_common)
target_link_options(KokoroSapiHost PRIVATE /SUBSYSTEM:CONSOLE)
