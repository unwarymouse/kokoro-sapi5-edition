# The host and its synthesis backends (x64 only; the top-level CMakeLists adds this folder for x64 alone).
#
# The Kokoro backend's third-party inputs: eSpeak NG as `python build.py espeak` builds it (a static library with the
# static CRT, like everything here), ONNX Runtime's headers from the pinned release zip (the DLL is loaded at run time
# by its full path, kokoro_model.h: nothing links onnxruntime.lib) and the model's config.json, whose phoneme
# vocabulary tools/gen_kokoro_vocab.py turns into vocab.inc.
set(KOKORO_ESPEAK_DIR "${KOKORO_REPO_ROOT}/third_party/espeak-ng" CACHE PATH "eSpeak NG built by `python build.py espeak`")
# build.py passes the folder of its pinned release (ORT_VER) on every configure; this default is for a bare cmake.
set(KOKORO_ORT_DIR "${KOKORO_REPO_ROOT}/build/onnxruntime-win-x64-1.32.0" CACHE PATH "the unpacked ONNX Runtime release")
set(KOKORO_CONFIG_JSON "${KOKORO_REPO_ROOT}/downloads/kokoro/config.json" CACHE FILEPATH "Kokoro's config.json (its vocab)")
foreach(need "${KOKORO_ESPEAK_DIR}/lib/espeak-ng.lib" "${KOKORO_ESPEAK_DIR}/lib/ucd.lib"
             "${KOKORO_ESPEAK_DIR}/include/espeak-ng/speak_lib.h")
  if(NOT EXISTS "${need}")
    message(FATAL_ERROR "${need} is missing: run `python build.py espeak`")
  endif()
endforeach()
if(NOT EXISTS "${KOKORO_ORT_DIR}/include/onnxruntime_cxx_api.h" OR NOT EXISTS "${KOKORO_ORT_DIR}/lib/onnxruntime.dll")
  message(FATAL_ERROR "ONNX Runtime is missing in ${KOKORO_ORT_DIR}: run `python build.py build` (it unpacks the zip)")
endif()
if(NOT EXISTS "${KOKORO_CONFIG_JSON}")
  message(FATAL_ERROR "${KOKORO_CONFIG_JSON} is missing: run `python build.py fetch`")
endif()
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_library(espeak_ng STATIC IMPORTED GLOBAL)
set_target_properties(espeak_ng PROPERTIES
  IMPORTED_LOCATION "${KOKORO_ESPEAK_DIR}/lib/espeak-ng.lib"
  INTERFACE_INCLUDE_DIRECTORIES "${KOKORO_ESPEAK_DIR}/include"
  # speak_lib.h marks its functions dllimport unless this is defined: with the static library they are local
  INTERFACE_COMPILE_DEFINITIONS "LIBESPEAK_NG_EXPORT=1"
  INTERFACE_LINK_LIBRARIES "${KOKORO_ESPEAK_DIR}/lib/ucd.lib")

set(KOKORO_VOCAB_INC "${CMAKE_CURRENT_BINARY_DIR}/generated/vocab.inc")
add_custom_command(
  OUTPUT "${KOKORO_VOCAB_INC}"
  COMMAND Python3::Interpreter "${KOKORO_REPO_ROOT}/tools/gen_kokoro_vocab.py" "${KOKORO_CONFIG_JSON}" "${KOKORO_VOCAB_INC}"
  DEPENDS "${KOKORO_REPO_ROOT}/tools/gen_kokoro_vocab.py" "${KOKORO_CONFIG_JSON}"
  COMMENT "Generating the Kokoro phoneme vocabulary from config.json"
  VERBATIM)

# The data files the host accepts, by hash (espeak_files.cpp). The manifest is written anew with every eSpeak NG build.
set(KOKORO_ESPEAK_HASHES "${CMAKE_CURRENT_BINARY_DIR}/generated/espeak_hashes.inc")
add_custom_command(
  OUTPUT "${KOKORO_ESPEAK_HASHES}"
  COMMAND Python3::Interpreter "${KOKORO_REPO_ROOT}/tools/gen_espeak_hashes.py" "${KOKORO_ESPEAK_DIR}/espeak-ng-data"
          "${KOKORO_REPO_ROOT}/data/voices.json" "${KOKORO_ESPEAK_HASHES}"
  DEPENDS "${KOKORO_REPO_ROOT}/tools/gen_espeak_hashes.py" "${KOKORO_REPO_ROOT}/data/voices.json"
          "${KOKORO_ESPEAK_DIR}/espeak-ng-patches.json" "${KOKORO_ESPEAK_DIR}/espeak-ng-data/en_dict"
  COMMENT "Hashing eSpeak NG's data files"
  VERBATIM)

# Everything of the host but its main and pipe server, for the host and for tests/kokoro_test.
add_library(kokoro_backend STATIC
  audio_trim.cpp
  espeak_files.cpp
  espeak_g2p.cpp
  g2p.cpp
  kokoro_backend.cpp
  kokoro_model.cpp
  phonemizer.cpp
  stub_backend.cpp
  tokenizer.cpp
  voice_store.cpp
  "${KOKORO_VOCAB_INC}"
  "${KOKORO_ESPEAK_HASHES}")
target_include_directories(kokoro_backend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
                           PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated" "${KOKORO_ORT_DIR}/include")
# kokoro_g2p_en: the English lexicon G2P (src/g2p_en); public because g2p.h holds its EnglishG2P.
target_link_libraries(kokoro_backend PUBLIC kokoro_common kokoro_g2p_en PRIVATE espeak_ng bcrypt)

add_executable(KokoroSapiHost main.cpp server.cpp host.manifest)
target_link_libraries(KokoroSapiHost PRIVATE kokoro_backend wtsapi32)
target_link_options(KokoroSapiHost PRIVATE /SUBSYSTEM:CONSOLE)

# ONNX Runtime's DLLs beside every exe that loads the model (kokoro_model.cpp loads onnxruntime.dll from the exe's
# folder): the host here, tests/kokoro_test there.
set(KOKORO_ORT_DLLS "${KOKORO_ORT_DIR}/lib/onnxruntime.dll" "${KOKORO_ORT_DIR}/lib/onnxruntime_providers_shared.dll"
    CACHE INTERNAL "")
add_custom_command(TARGET KokoroSapiHost POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KOKORO_ORT_DLLS} "$<TARGET_FILE_DIR:KokoroSapiHost>")
