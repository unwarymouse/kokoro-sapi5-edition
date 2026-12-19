Kokoro TTS, SAPI 5 edition - third-party components

This product is distributed under the GNU General Public License v3 (GPL-3.0.txt) because it links eSpeak NG
(espeak-ng-COPYING.txt; the Unicode data tables built into eSpeak NG come under espeak-ng-COPYING.UCD.txt,
and its licence files for other parts of its source are espeak-ng-COPYING.APACHE.txt and
espeak-ng-COPYING.BSD2.txt). It ships Microsoft's ONNX Runtime (onnxruntime-LICENSE.txt, MIT; the
third-party components built into onnxruntime.dll are listed in onnxruntime-ThirdPartyNotices.txt) and
uses nlohmann/json (nlohmann-json-LICENSE.txt, MIT). English text is turned into phonemes with the
pronunciation lexicons of misaki (https://github.com/hexgrad/misaki, commit fba1236, version 0.9.4;
model\lexicon\us_gold.json, us_silver.json, gb_gold.json, gb_silver.json, unmodified) and a C++ port of
its rules, both under misaki-LICENSE-Apache-2.0.txt (Apache-2.0, Copyright hexgrad).

The voice model is Kokoro-82M by hexgrad (https://github.com/hexgrad/kokoro), version 1.0 in its ONNX
export (model\kokoro-v1.0.onnx, fp32) with its voices (model\voices\*.bin) and its phoneme vocabulary,
unmodified, under the Apache License 2.0 (the same licence text as misaki-LICENSE-Apache-2.0.txt).

Source code
-----------

The complete source code of this version of Kokoro TTS (the SAPI engine, the voice host, the settings
window, the installer script and the build script) is distributed with every binary release as
KokoroTTS-Source-<version>.zip, a separate download beside the installer (KokoroTTS-Setup-<version>.exe,
which does not hold it). Its build script (build.py) fetches the exact sources of the components below:

- eSpeak NG: commit 212928b394a96e8fd2096616bfd54e17845c48f6 (2025-03-22),
  https://github.com/espeak-ng/espeak-ng; its English dictionary (espeak-ng-data/en_dict) is to be compiled
  from eSpeak NG's dictionary sources (dictsource/en_*) at that commit with the changes in patches/espeak-ng
  of this source applied (the dictionary no longer says "roman" before a Roman numeral, November 2026)
- ONNX Runtime 1.32.0 (onnxruntime.dll, onnxruntime_providers_shared.dll), the official Windows x64 release:
  https://github.com/microsoft/onnxruntime/releases/tag/v1.32.0
- nlohmann/json 3.11.2 (a single header, json.hpp, compiled into the programs): https://github.com/nlohmann/json
