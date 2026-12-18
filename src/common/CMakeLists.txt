add_library(kokoro_common STATIC
  bias.cpp
  foreign_scripts.cpp
  host_client.cpp
  lexicon.cpp
  logger.cpp
  paths.cpp
  pcm.cpp
  pipe_io.cpp
  protocol.cpp
  roman_numerals.cpp
  settings.cpp
  speak_plan.cpp
  synth_tuning.cpp
  text_rules.cpp
  text_split.cpp
  utf.cpp
  voice_catalogue.cpp
)
target_include_directories(kokoro_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${KOKORO_REPO_ROOT}/vendor")
# shell32: SHGetKnownFolderPath, SHCreateDirectoryExW; ole32: CoTaskMemFree for the known-folder path;
# user32: CharUpperBuffW / CharLowerBuffW for the speech text rules
target_link_libraries(kokoro_common PUBLIC kokoro_version advapi32 shlwapi shell32 ole32 user32)
