# Native English G2P (misaki port) for the x64 synthesis host. Pure C++ static library; reads misaki's lexicon JSONs.
add_library(kokoro_g2p_en STATIC
  en_lexicon.cpp
  en_tagger.cpp
  en_tokenizer.cpp
  en_unicode.cpp
  g2p_en.cpp
)
target_include_directories(kokoro_g2p_en PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(kokoro_g2p_en PUBLIC cxx_std_20)
# Normaliz: NormalizeString (NFKC, misaki's unicodedata.normalize)
target_link_libraries(kokoro_g2p_en PUBLIC normaliz)
