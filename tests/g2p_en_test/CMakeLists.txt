# g2p_en_test: unit tests of the English G2P rules plus parity against the misaki reference fixtures.
# Usable inside the full project (tests/CMakeLists.txt) or standalone:
#   cmake -S tests/g2p_en_test -B build/g2p_en -G Ninja -DCMAKE_BUILD_TYPE=Release -DKOKORO_MISAKI_DIR=<dir with us_gold.json ...>
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.26)
  cmake_policy(SET CMP0091 NEW)
  project(KokoroG2PEnTest LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  add_compile_options(/W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus /Zc:preprocessor)
  get_filename_component(KOKORO_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
  add_subdirectory("${KOKORO_REPO_ROOT}/src/g2p_en" g2p_en)
  enable_testing()
endif()

set(KOKORO_MISAKI_DIR "${KOKORO_REPO_ROOT}/downloads/kokoro/misaki" CACHE PATH "misaki lexicon JSON directory for g2p_en_test")

add_executable(g2p_en_test main.cpp parity_data.cpp test_rules.cpp test_parity.cpp)
target_link_libraries(g2p_en_test PRIVATE kokoro_g2p_en)
target_include_directories(g2p_en_test PRIVATE "${KOKORO_REPO_ROOT}/vendor" "${KOKORO_REPO_ROOT}/src/g2p_en")
target_compile_definitions(g2p_en_test PRIVATE DOCTEST_CONFIG_USE_STD_HEADERS
  "G2P_FIXTURE_DIR=L\"${KOKORO_REPO_ROOT}/tests/fixtures/g2p\""
  "G2P_MISAKI_DIR=L\"${KOKORO_MISAKI_DIR}\"")
add_test(NAME g2p_en_test COMMAND g2p_en_test)
