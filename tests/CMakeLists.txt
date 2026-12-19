add_executable(unit_tests
  unit/main.cpp
  unit/test_bias.cpp
  unit/test_foreign_scripts.cpp
  unit/test_lexicon.cpp
  unit/test_logger.cpp
  unit/test_paths.cpp
  unit/test_pcm.cpp
  unit/test_pipe_io.cpp
  unit/test_protocol.cpp
  unit/test_rate_map.cpp
  unit/test_roman_numerals.cpp
  unit/test_settings.cpp
  unit/test_speak_plan.cpp
  unit/test_synth_tuning.cpp
  unit/test_text_rules.cpp
  unit/test_text_split.cpp
  unit/test_utf.cpp
  unit/test_voice_catalogue.cpp
)
target_link_libraries(unit_tests PRIVATE kokoro_common)
target_compile_definitions(unit_tests PRIVATE "TEST_REPO_ROOT=L\"${KOKORO_REPO_ROOT}\"")
# doctest 2.4.11 forward-declares std::tuple, which MSVC 19.51 flags (C5285); let it include the std headers
target_compile_definitions(unit_tests PRIVATE DOCTEST_CONFIG_USE_STD_HEADERS)
add_test(NAME unit_tests COMMAND unit_tests)
if(KOKORO_X64)
  # The settings window's voices model and theme are x64 only, like the window: their sources are linked into the x64
  # tests directly (uxtheme, dwmapi, comctl32: the theme's control painting and title bar).
  target_sources(unit_tests PRIVATE unit/test_added_voices.cpp "${KOKORO_REPO_ROOT}/src/settings/added_voices.cpp"
                 unit/test_voices_model.cpp "${KOKORO_REPO_ROOT}/src/settings/voices_model.cpp"
                 unit/test_theme.cpp "${KOKORO_REPO_ROOT}/src/settings/theme.cpp")
  target_include_directories(unit_tests PRIVATE "${KOKORO_REPO_ROOT}/src/settings")
  target_link_libraries(unit_tests PRIVATE miniz bcrypt uxtheme dwmapi comctl32)
  add_executable(host_test host_test/host_test.cpp)
  target_link_libraries(host_test PRIVATE kokoro_common)
  # The Kokoro backend's parts against tests/fixtures/g2p, then the backend on the real model (src/host).
  add_executable(kokoro_test kokoro_test/kokoro_test.cpp)
  target_link_libraries(kokoro_test PRIVATE kokoro_backend)
  target_compile_definitions(kokoro_test PRIVATE "TEST_REPO_ROOT=L\"${KOKORO_REPO_ROOT}\"" DOCTEST_CONFIG_USE_STD_HEADERS)
  add_custom_command(TARGET kokoro_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KOKORO_ORT_DLLS} "$<TARGET_FILE_DIR:kokoro_test>")
  # build/samples: a WAV per language through the host's pipe (python build.py samples)
  add_executable(kokoro_samples kokoro_samples/kokoro_samples.cpp)
  target_link_libraries(kokoro_samples PRIVATE kokoro_common)
  add_subdirectory(g2p_en_test)
endif()
# The engine's Speak (src/engine/speak.cpp itself) against a SAPI site and a voice host that are both fakes of the test.
add_executable(speak_test speak_test/speak_test.cpp "${KOKORO_REPO_ROOT}/src/engine/speak.cpp")
target_include_directories(speak_test PRIVATE "${KOKORO_REPO_ROOT}/src/engine")
target_link_libraries(speak_test PRIVATE kokoro_common sapi ole32)
target_compile_definitions(speak_test PRIVATE "TEST_REPO_ROOT=L\"${KOKORO_REPO_ROOT}\"" DOCTEST_CONFIG_USE_STD_HEADERS
                           load_user_settings=fake_user_settings log_dir=fake_log_dir)
# End-to-end through SAPI for both bitnesses; needs `python build.py register-dev` first, so it is not an add_test.
add_executable(sapi_smoke sapi_smoke/sapi_smoke.cpp)
target_link_libraries(sapi_smoke PRIVATE kokoro_common sapi ole32 oleaut32)
