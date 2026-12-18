import sys, os, json, hashlib
root = sys.argv[1]
ONNXC="1939ad2a8e416c0acfeecc08a694d14ef25f2231"; HFK="f3ff3571791e39611d31c381e3a41a3af07b4987"; MIS="fba1236595f2d2bf21d414ba6e57d25256afada3"
files = {}
files["kokoro-v1.0.onnx"]=("https://github.com/thewh1teagle/kokoro-onnx/releases/download/model-files-v1.1/kokoro-v1.0.onnx",325505369)
voices="af_heart af_alloy af_aoede af_bella af_jessica af_kore af_nicole af_nova af_river af_sarah af_sky am_adam am_echo am_eric am_fenrir am_liam am_michael am_onyx am_puck am_santa bf_alice bf_emma bf_isabella bf_lily bm_daniel bm_fable bm_george bm_lewis ef_dora em_alex em_santa ff_siwis if_sara im_nicola pf_dora pm_alex pm_santa hf_alpha hf_beta hm_omega hm_psi".split()
for v in voices:
    files[f"voices/{v}.bin"]=(f"https://huggingface.co/onnx-community/Kokoro-82M-v1.0-ONNX/resolve/{ONNXC}/voices/{v}.bin",522240)
files["config.json"]=(f"https://huggingface.co/hexgrad/Kokoro-82M/resolve/{HFK}/config.json",2351)
for f in ["us_gold.json","us_silver.json","gb_gold.json","gb_silver.json","en.py","espeak.py","token.py"]:
    files[f"misaki/{f}"]=(f"https://raw.githubusercontent.com/hexgrad/misaki/{MIS}/misaki/data/{f}" if f.endswith(".json") else f"https://raw.githubusercontent.com/hexgrad/misaki/{MIS}/misaki/{f}",None)
files["misaki/LICENSE"]=(f"https://raw.githubusercontent.com/hexgrad/misaki/{MIS}/LICENSE",11357)
files["misaki/pyproject.toml"]=(f"https://raw.githubusercontent.com/hexgrad/misaki/{MIS}/pyproject.toml",1063)
files["licenses/Kokoro-82M-README.md"]=(f"https://huggingface.co/hexgrad/Kokoro-82M/resolve/{HFK}/README.md",6348)
files["licenses/Kokoro-82M-v1.0-ONNX-README.md"]=(f"https://huggingface.co/onnx-community/Kokoro-82M-v1.0-ONNX/resolve/{ONNXC}/README.md",None)
files["licenses/misaki-LICENSE-Apache-2.0.txt"]=(f"https://raw.githubusercontent.com/hexgrad/misaki/{MIS}/LICENSE",11357)
# known-from-API sizes for misaki files
known={"misaki/gb_gold.json":2838552,"misaki/gb_silver.json":3663898,"misaki/us_gold.json":3000469,"misaki/us_silver.json":3099517,"misaki/en.py":32505,"misaki/espeak.py":3799,"misaki/token.py":433}
out=[];bad=[]
for rel,(url,exp) in files.items():
    exp = exp if exp is not None else known.get(rel)
    p=os.path.join(root,rel)
    if not os.path.exists(p): bad.append(f"MISSING {rel}"); continue
    d=open(p,"rb").read(); sz=len(d)
    if exp is not None and sz!=exp: bad.append(f"SIZE MISMATCH {rel}: {sz} != {exp}")
    out.append({"path":rel,"url":url,"bytes":sz,"expected_bytes":exp,"size_ok":(exp is None or sz==exp),"sha256":hashlib.sha256(d).hexdigest()})
man={"description":"Pinned downloads for Kokoro TTS SAPI5 Edition","pins":{"kokoro_onnx_release_tag":"model-files-v1.1","hf_onnx_community_Kokoro-82M-v1.0-ONNX":ONNXC,"hf_hexgrad_Kokoro-82M":HFK,"github_hexgrad_misaki":MIS,"misaki_version_in_pyproject":"0.9.4"},"files":out}
json.dump(man,open(os.path.join(root,"MANIFEST.json"),"w",encoding="utf-8",newline="\n"),indent=2)
print(len(out),"files;","problems:",bad)
