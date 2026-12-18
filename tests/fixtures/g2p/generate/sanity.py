import sys, json, os, struct
root = sys.argv[1]
m = open(os.path.join(root,'kokoro-v1.0.onnx'),'rb').read(64)
print('onnx first bytes:', m[:24].hex(), '(0x08 = field1 varint ir_version; protobuf-like)' )
import onnxruntime as ort
s = ort.InferenceSession(os.path.join(root,'kokoro-v1.0.onnx'), providers=['CPUExecutionProvider'])
print('ort', ort.__version__)
for i in s.get_inputs(): print('IN ', i.name, i.type, i.shape)
for o in s.get_outputs(): print('OUT', o.name, o.type, o.shape)
cfg = json.load(open(os.path.join(root,'config.json'),encoding='utf-8'))
print('vocab entries:', len(cfg['vocab']), 'n_token:', cfg.get('n_token'), 'max id:', max(cfg['vocab'].values()), 'keys:', list(cfg.keys()))
bad=[]
for f in sorted(os.listdir(os.path.join(root,'voices'))):
    n=os.path.getsize(os.path.join(root,'voices',f))
    if n!=522240: bad.append((f,n))
print('voices:', len(os.listdir(os.path.join(root,'voices'))), 'bad sizes:', bad)
import numpy as np
v=np.fromfile(os.path.join(root,'voices','af_heart.bin'),dtype=np.float32)
print('af_heart', v.size, v.reshape(510,1,256).shape, 'min/max/nan', v.min(), v.max(), np.isnan(v).any())
# smoke inference
ids=[0]+[cfg['vocab'][c] for c in "həlˈO wˈɜɹld" if c in cfg['vocab']]+[0]
st=v.reshape(510,1,256)[len(ids)-3]
inp={s.get_inputs()[0].name: np.array([ids],dtype=np.int64)}
for i in s.get_inputs()[1:]:
    print(i.name,i.type,i.shape)
for i in s.get_inputs():
    if i.name=='style': inp['style']=st.astype(np.float32)
    if i.name=='speed': inp['speed']=np.array([1.0],dtype=np.float32)
out=s.run(None,inp)
print('smoke out shape', out[0].shape, 'peak', float(np.abs(out[0]).max()))
