add_library(KokoroSapi SHARED dllmain.cpp class_factory.cpp engine.cpp speak.cpp engine.rc KokoroSapi.def)
target_link_libraries(KokoroSapi PRIVATE kokoro_common sapi ole32 oleaut32 user32 shell32)
set_target_properties(KokoroSapi PROPERTIES PREFIX "" OUTPUT_NAME "KokoroSapi")
