cmake_minimum_required(VERSION 3.26)
cmake_policy(SET CMP0091 NEW)   # CMAKE_MSVC_RUNTIME_LIBRARY controls /MT vs /MD
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" KOKORO_SAPI_VERSION LIMIT_COUNT 1)
project(KokoroSapi VERSION ${KOKORO_SAPI_VERSION} LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # static CRT everywhere
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
add_compile_options(/W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus /Zc:preprocessor)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(KOKORO_X64 ON)
  set(KOKORO_ARCH "x64")
else()
  set(KOKORO_X64 OFF)
  set(KOKORO_ARCH "x86")
endif()
message(STATUS "Kokoro TTS SAPI ${KOKORO_SAPI_VERSION}, ${KOKORO_ARCH}")

set(KOKORO_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(KOKORO_ENGINE_CLSID "{CBC5DA50-4E49-489D-B376-E9887EDE667A}")

configure_file(src/version.h.in "${CMAKE_BINARY_DIR}/generated/version.h" @ONLY)
add_library(kokoro_version INTERFACE)
target_include_directories(kokoro_version INTERFACE "${CMAKE_BINARY_DIR}/generated")

add_subdirectory(src/common)
add_subdirectory(src/engine)
if(KOKORO_X64)
  # The English lexicon G2P (src/host/g2p.h), when its library is in the tree; src/host links it if so.
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/g2p_en/CMakeLists.txt")
    add_subdirectory(src/g2p_en)
  endif()
  add_subdirectory(src/host)
  add_subdirectory(src/settings)
  add_subdirectory(src/g2p_en)
endif()
enable_testing()
add_subdirectory(tests)
