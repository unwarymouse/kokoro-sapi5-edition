#!/bin/bash
# usage: download.sh <destroot>
set -u
D="$1"
UA="dl-script/1.0"
ONNXC=1939ad2a8e416c0acfeecc08a694d14ef25f2231
HFK=f3ff3571791e39611d31c381e3a41a3af07b4987
MIS=fba1236595f2d2bf21d414ba6e57d25256afada3
get() { # url dest
  if [ -s "$2" ]; then echo "skip $2"; return; fi
  curl -fL --retry 3 -A "$UA" -o "$2.part" "$1" && mv "$2.part" "$2" || echo "FAILED $1"
}
get https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.1/kokoro-v1.0.onnx "$D/kokoro-v1.0.onnx"
for v in af_heart af_alloy af_aoede af_bella af_jessica af_kore af_nicole af_nova af_river af_sarah af_sky am_adam am_echo am_eric am_fenrir am_liam am_michael am_onyx am_puck am_santa bf_alice bf_emma bf_isabella bf_lily bm_daniel bm_fable bm_george bm_lewis ef_dora em_alex em_santa ff_siwis if_sara im_nicola pf_dora pm_alex pm_santa hf_alpha hf_beta hm_omega hm_psi; do
  get "https://huggingface.co/onnx-community/Kokoro-82M-v1.0-ONNX/resolve/$ONNXC/voices/$v.bin" "$D/voices/$v.bin"
done
get "https://huggingface.co/hexgrad/Kokoro-82M/resolve/$HFK/config.json" "$D/config.json"
for f in us_gold.json us_silver.json gb_gold.json gb_silver.json; do get "https://raw.githubusercontent.com/hexgrad/misaki/$MIS/misaki/data/$f" "$D/misaki/$f"; done
get "https://raw.githubusercontent.com/hexgrad/misaki/$MIS/LICENSE" "$D/misaki/LICENSE"
get "https://raw.githubusercontent.com/hexgrad/misaki/$MIS/misaki/en.py" "$D/misaki/en.py"
get "https://raw.githubusercontent.com/hexgrad/misaki/$MIS/misaki/espeak.py" "$D/misaki/espeak.py"
get "https://raw.githubusercontent.com/hexgrad/misaki/$MIS/misaki/token.py" "$D/misaki/token.py"
get "https://raw.githubusercontent.com/hexgrad/misaki/$MIS/pyproject.toml" "$D/misaki/pyproject.toml"
get "https://huggingface.co/hexgrad/Kokoro-82M/resolve/$HFK/README.md" "$D/licenses/Kokoro-82M-README.md"
get "https://huggingface.co/onnx-community/Kokoro-82M-v1.0-ONNX/resolve/$ONNXC/README.md" "$D/licenses/Kokoro-82M-v1.0-ONNX-README.md"
get "https://raw.githubusercontent.com/hexgrad/misaki/$MIS/LICENSE" "$D/licenses/misaki-LICENSE-Apache-2.0.txt"
