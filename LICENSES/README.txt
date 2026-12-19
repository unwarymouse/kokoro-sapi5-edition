Kokoro TTS, SAPI 5 edition - licences and third-party components

Kokoro TTS for Windows (the SAPI 5 engine KokoroSapi.dll, the voice host KokoroSapiHost.exe and the
settings window KokoroVoiceSettings.exe) is free software under the GNU General Public License v3
(GPL-3.0.txt). It is under the GPL because the voice host links eSpeak NG, which is GPL v3.

Licence files in this folder
----------------------------

GPL-3.0.txt                      this product, and eSpeak NG
espeak-ng-COPYING.txt            eSpeak NG (GPL v3)
espeak-ng-COPYING.UCD.txt        the Unicode data tables built into eSpeak NG (ucd-tools)
espeak-ng-COPYING.APACHE.txt     eSpeak NG's licence files for other parts of its source
espeak-ng-COPYING.BSD2.txt
onnxruntime-LICENSE.txt          ONNX Runtime (MIT)
onnxruntime-ThirdPartyNotices.txt  the components built into onnxruntime.dll
misaki-LICENSE-Apache-2.0.txt    misaki's lexicons and rules (Apache-2.0); the same licence text covers the
                                 Kokoro-82M model and voices
nlohmann-json-LICENSE.txt        nlohmann/json (MIT)
miniz-LICENSE.txt                miniz (MIT)

Bundled components, exactly
---------------------------

Kokoro-82M v1.0, by hexgrad (https://huggingface.co/hexgrad/Kokoro-82M), Apache License 2.0. Unmodified.
  - model\kokoro-v1.0.onnx: the fp32 ONNX export of Kokoro-82M v1.0 published by kokoro-onnx,
    https://github.com/thewh1teagle/kokoro-onnx/releases/tag/model-files-v1.1
    325,505,369 bytes, SHA-256 beb0d1848dee9a49da392cc3df26958d46cfa35d321edf434f52949153f0df3a
  - model\voices\<id>.bin: the 41 voice style files of
    https://huggingface.co/onnx-community/Kokoro-82M-v1.0-ONNX at revision
    1939ad2a8e416c0acfeecc08a694d14ef25f2231 (folder voices/), 522,240 bytes each, SHA-256:
      af_heart    d583ccff3cdca2f7fae535cb998ac07e9fcb90f09737b9a41fa2734ec44a8f0b
      af_alloy    c4a6b876047fd7fb472edf4ebd63cfac7c3b958a7cae7c106e8f038ca6308c45
      af_aoede    4a004c33430762e2461eedb2013fad808ef4ab3121f5300f554476caf58d8361
      af_bella    f69d836209b78eb8c66e75e3cda491e26ea838a3674257e9d4e5703cbaf55c8b
      af_jessica  a240a5e3c15b43563d6e923bdca8ef5613a23471d9b77653694012435df23bd8
      af_kore     9be5221b6a941c04b561959b8ff0b06e809444dcc4ab7e75a7b23606f691819e
      af_nicole   cd2191ab31b914ed7b318416b0e4440fdf392ddad9106a060819aa600a64f59a
      af_nova     18778272caa0d0eebaea251c35fd635f038434f9eee5e691d02a174bd328414f
      af_river    00a2bcf82b1d86e8f19902ede58c65ccf6c0e43b44b7d74fad54e5d8933c9c30
      af_sarah    4409fbc125afabacc615d94db5398d847006a737b0247d6892b7a9a0007a2f0a
      af_sky      4435255c9744f3f31659e0d714ab7689bf65d9e77ec1cce060f083912614f0b9
      am_adam     162b035ed91cfc48b6046982184c645f72edcdd1b82843347f605d7bf7b15716
      am_echo     3968b92c3c4cd1c4416dbded36c13eaa388a90d5788d02a13e4d781f5f8cf3c3
      am_eric     e8b5be17edd1e3636901ce7598baafe2dc8dd8ff707a0c23bf9e461add7e2832
      am_fenrir   c27989f741f7ee34d273a39d8a595cc0837d35f5ced9a29b7cc162614616df43
      am_liam     52403be32fd047c6a44517cb0bcd6b134f2a18baa73e70ef41651e0eab921ade
      am_michael  1d1f21dd8da39c30705cd4c75d039d265e9bc4a2a93ed09bc9e1b1225eb95ba1
      am_onyx     da5d135b424164916d75a68ffb4c2abce3d7d5ccc82dd1ee6cf447ce286145e6
      am_puck     fcf73c989033e9233e0b98713eca600c8c74dcc1614b37009d5450ff4a2274a0
      am_santa    61150cf726ab6c5ed7a99f90a304f91f5a72c00c592e89ec94e5df11c319227a
      bf_alice    08afa6ba24da61ea5e8efa139e5aadc938d83f0a6da5a900adaf763ac1da5573
      bf_emma     669fe0647f9dd04fcab92f1439a40eeb4c8b4ab1f82e4996fe3d918ce4a63b73
      bf_isabella 3754352c4aaa46d17f27654ab7518d65b62ad6163a0f55a5f4330c2da2c4e94f
      bf_lily     5e0ee32ebe64a467124976b14e69590746f1c4ce41a12b587a50c862edfea335
      bm_daniel   6b3194bbceffb746733cbc22c8f593dd44e401a71d53895a2dca891bc595a1e8
      bm_fable    f889083196807b4adb15e9204252165f503b8d33d3982e681c52443c49d798f1
      bm_george   c4b235a4c1f2cd3b939fed08b899ce9385638b763f7b73a59616c4fc9bd6c9bc
      bm_lewis    b8f671cef828c30e66fdf0b0756a76bba58f6bb3398cbbf27058642acbcedb97
      ef_dora     f66ec66bd295acb18372e37008533a9a3228483ccd294e7538d5d9294ac9a532
      em_alex     27809e9eafdcbcfff90a3016c697568676531de2a2c39cee29c96c7bd6b83e95
      em_santa    ad43b774e1ca24d05c6161297d8aeb770ac3d29bb95daf516727af5f7d543683
      ff_siwis    a35f5675ad08948e326ae75fd0ea16ba5d0042e4f76b5f3d1df77d0a48c54861
      if_sara     409b69248798fcdc2542330c76953d230710f19b057e59cb82fdc3c4cf71265c
      im_nicola   bc578e510d52a96d6940d46f12e96d7b3df00905dbea075113226d100e6e1ab0
      pf_dora     3da7b5b2d91847ebf5646f57631af6ececae3c29a89cd300f06edf9aa6cfe9ee
      pm_alex     0175c753f59c54e7fd5a995bedef0c5ff2fb67e0043dd3dcb2ae74ec2acbeb2a
      pm_santa    8b012db3185778afe2e45a62cbad69db73021774fe68dda634bcc748a982eede
      hf_alpha    040be6a4425411cc01fda5fd06693c76bfa78572632852bc8cda9c99232ffb56
      hf_beta     cd83ae0bb9b2e4e4fb92b4973bd8d1822ca0036d3c498bf4fc89aa8e33917cc7
      hm_omega    b02d9222d9ed00ce26b302173a862c2c93f96cc40b5c422b8d14910b9ff34137
      hm_psi      644daf88ba8aeb7bd08950bbdcd4453bb280864e49dc4df93fabc6be32e03f37
  - the phoneme vocabulary, compiled into KokoroSapiHost.exe, from config.json of
    https://huggingface.co/hexgrad/Kokoro-82M at revision f3ff3571791e39611d31c381e3a41a3af07b4987
    (2,351 bytes, SHA-256 5abb01e2403b072bf03d04fde160443e209d7a0dad49a423be15196b9b43c17f)
  Training data. The model card (the README.md of that revision) says Kokoro was trained on permissive and
  non-copyrighted audio (public domain audio, audio under Apache, MIT and similar licences, and synthetic
  audio from closed TTS models), and that the following Creative Commons Attribution audio was part of the
  dataset used to train Kokoro v1.0:
    - Koniwa (https://github.com/koniwa/koniwa), "tnc", less than 1 hour, CC BY 3.0
      (https://creativecommons.org/licenses/by/3.0/)
    - SIWIS (https://datashare.ed.ac.uk/handle/10283/2353), less than 11 hours, CC BY 4.0
      (https://creativecommons.org/licenses/by/4.0/)

misaki 0.9.4, by hexgrad (https://github.com/hexgrad/misaki, commit fba1236595f2d2bf21d414ba6e57d25256afada3),
Apache License 2.0 (misaki-LICENSE-Apache-2.0.txt). The English pronunciation lexicons, unmodified, from
misaki/data/ at that commit, and a C++ port of misaki's English rules (compiled into KokoroSapiHost.exe):
    model\lexicon\us_gold.json    3,000,469 bytes  dc414872a49a28ae6c141463d502fd945f3b2fde040484fdc47d00cc4612686f
    model\lexicon\us_silver.json  3,099,517 bytes  de8f67be911bb6c659187b4a65fd966b6a30e56350e0f790d763210b053ac475
    model\lexicon\gb_gold.json    2,838,552 bytes  29e62f4b60261c88f7f3c2c7811ca3825978948090b72d2b27d565b729282f71
    model\lexicon\gb_silver.json  3,663,898 bytes  48131e2d92ccc41655f4543e87e0f938e71463eb5a54be7f0693bb712ebb6bce

eSpeak NG (https://github.com/espeak-ng/espeak-ng), GPL v3, at commit 212928b394a96e8fd2096616bfd54e17845c48f6
(2025-03-22); GitHub's source archive of that commit, espeak-ng-212928b394a96e8fd2096616bfd54e17845c48f6.zip,
19,523,850 bytes, SHA-256 abe04978a2ed21623153d713a5151342673ced9f67773b72a129b39396ea9b74. Linked statically
into KokoroSapiHost.exe (phonemization only: no audio output, MBROLA, Klatt, speech player or libsonic), with
the source patches patches/espeak-ng/0002-ipa-output-prevph-conditions.patch of this product's source applied
(SHA-256 fcb88199470119c14788de7fee5a3b8b00109da883de5545880dfe852e06e4b2; a backport of upstream eSpeak NG
commit a631c22477fdcc7818eb18dc5bc79d79a5664165, which restores the prevPh conditions in its phoneme output),
patches/espeak-ng/0003-switch-without-table.patch (SHA-256
cc5b98f399a9228e601b596233c243c09b0d2dd9de9cc98c524ad8c1423dba89: some emoji no longer crash it or garble
the words after them in Hindi and French)
and patches/espeak-ng/0004-queued-voice-change.patch (SHA-256
861099f5228693158de7bc2a2da27c86713614bb5a6d811bbeb1c6f74cf3501d: a change of voice no longer
leaks memory).
espeak-ng-data\ is the data that build compiles; its English dictionary, espeak-ng-data\en_dict (168,192 bytes, SHA-256
19e26811b692f37bd264a566e9b78e9a7bcb3945c053ded570862d750b0b5816), is compiled from eSpeak NG's dictsource/en_*
at that commit with patches/espeak-ng/0001-english-roman-numerals.patch applied (SHA-256
9a4a6584946d3c0faa54b041ad05ea72be26b60d02552799724b353cccda69ae: the dictionary no longer says "roman" before a
Roman numeral). Upstream's own en_dict at that commit is 168,204 bytes, SHA-256
1053f74a34af38abb6fbd64b7838dacbc655a687c48ce1bb663d364a127b05de.

ONNX Runtime 1.32.0 by Microsoft (https://github.com/microsoft/onnxruntime/releases/tag/v1.32.0), MIT
(onnxruntime-LICENSE.txt, onnxruntime-ThirdPartyNotices.txt). bin\onnxruntime.dll, unmodified, from the official
onnxruntime-win-x64-1.32.0.zip (SHA-256 aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127);
the DLL's SHA-256 is 348c3d29d6995eee37e3451825eaddb7ea7400be3afda6ca2286b12bc775f042.

nlohmann/json 3.11.2 (https://github.com/nlohmann/json), MIT (nlohmann-json-LICENSE.txt): a single header,
compiled into the programs.

miniz 3.0.2 (https://github.com/richgel999/miniz), MIT (miniz-LICENSE.txt): compiled into
KokoroVoiceSettings.exe, which reads the zips of added voices with it.

Microsoft Visual C++ runtime 14.52.37029 (bin\vcruntime140.dll, vcruntime140_1.dll, msvcp140.dll,
msvcp140_1.dll), from Visual Studio's redistributable folder, distributed under Visual Studio's licence terms
for redistributable code. Only onnxruntime.dll uses them; this product's own programs are built with the
static runtime.

Source code
-----------

The complete source code of this version of Kokoro TTS (the SAPI engine, the voice host, the English G2P, the
settings window, the installer script, the build script, the eSpeak NG patches and the pinned list of the model
files with their hashes, data/kokoro_downloads.json) is distributed with every binary release as
KokoroTTS-Source-<version>.zip, a separate download beside the installer (KokoroTTS-Setup-<version>.exe, which
does not hold it). Its README.md says how to build it; its build script (build.py) fetches the exact
components listed above from the addresses given and checks them against these hashes.
