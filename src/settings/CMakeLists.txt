add_executable(KokoroVoiceSettings WIN32 main.cpp voices_model.cpp main_dialog.cpp voice_page.cpp text_page.cpp speak_test.cpp voice_test.cpp
               theme.cpp settings.rc app.manifest)
target_include_directories(KokoroVoiceSettings PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
# uxtheme: EnableThemeDialogTexture for the tab pages and the dark theme's SetWindowTheme; dwmapi: the dark title bar;
# oleacc: Dynamic Annotation (accessible name, live status line); winmm: Test voice's waveOut playback
target_link_libraries(KokoroVoiceSettings PRIVATE kokoro_common sapi ole32 oleaut32 comctl32 shell32 shlwapi user32 gdi32 comdlg32 uxtheme dwmapi
                      oleacc winmm)
target_link_options(KokoroVoiceSettings PRIVATE /ENTRY:wWinMainCRTStartup)
